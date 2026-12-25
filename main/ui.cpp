// ======================================================
// M7 - LCD / LED / BUZZER
// ======================================================

#include "ui.h"
#include "rtc.h"
#include "admin.h"
#include "fingerprint.h"
#include "storage.h"
#include "sync.h"
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>


// ======================================================
// STATE
// ======================================================

static LiquidCrystal_I2C lcd(LCD_I2C_ADDRESS, UI_COLS, UI_ROWS);

static SystemHealth* health     = nullptr;
static bool          lcdPresent = false;
static bool          testMute   = false;      // self-test: no beeps

// What we WANT on screen, and what the LCD SHOWS now.
// Column UI_COLS is a '\0' guard (the self-test checks it).
static char     want[UI_ROWS][UI_COLS + 1];
static char     shown[UI_ROWS][UI_COLS + 1];
static uint8_t  curRow = 255, curCol = 255;   // LCD cursor (255 = unknown)
static uint32_t writeCount = 0;               // characters sent to the LCD

static UIScreen screen      = UIScreen::BOOT;
static bool     holdActive  = false;          // a timed screen is showing
static uint32_t holdUntil   = 0;
static uint32_t lastPaint   = 0;
static bool     storageFull = false;          // STORAGE screen variant

// Enrollment tracking
static bool         wasEnrolling    = false;
static FpEnrollStep lastEnrollStep  = FpEnrollStep::NONE;
static uint16_t      enrollSlot      = 0;
static uint16_t      lastEnrollSlot  = 0;

// LEDs
static bool ledGreen = false, ledRed = false;


// ======================================================
// SMALL HELPERS
// ======================================================

static bool reached(uint32_t t)
{
    return (int32_t)(millis() - t) >= 0;
}


// Copy at most maxLen printable ASCII characters.
// The LCD has no UTF-8: continuation bytes are dropped,
// every other unprintable byte becomes '?'.
static size_t cleanText(const char* in, char* out, size_t maxLen)
{
    size_t n = 0;

    if (in != nullptr)
    {
        for (const unsigned char* p = (const unsigned char*)in; *p && n < maxLen; p++)
        {
            if (*p >= 0x80 && *p < 0xC0) continue;
            out[n++] = (*p >= 0x20 && *p < 0x7F) ? (char)*p : '?';
        }
    }

    out[n] = '\0';
    return n;
}


static void clearWant()
{
    for (uint8_t r = 0; r < UI_ROWS; r++)
    {
        memset(want[r], ' ', UI_COLS);
        want[r][UI_COLS] = '\0';
    }
}


// Left-aligned text; never goes past the last column
static void putText(uint8_t row, uint8_t col, const char* text, uint8_t maxLen = UI_COLS)
{
    if (row >= UI_ROWS || col >= UI_COLS) return;

    uint8_t room = UI_COLS - col;
    if (maxLen < room) room = maxLen;

    char t[UI_COLS + 1];
    size_t n = cleanText(text, t, room);

    memcpy(&want[row][col], t, n);
}


static void putCenter(uint8_t row, const char* text)
{
    if (row >= UI_ROWS) return;

    char t[UI_COLS + 1];
    size_t n = cleanText(text, t, UI_COLS);

    memcpy(&want[row][(UI_COLS - n) / 2], t, n);
}


static void putCenterf(uint8_t row, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void putCenterf(uint8_t row, const char* fmt, ...)
{
    char tmp[48];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    putCenter(row, tmp);
}


static void putTextf(uint8_t row, uint8_t col, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
static void putTextf(uint8_t row, uint8_t col, const char* fmt, ...)
{
    char tmp[48];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    putText(row, col, tmp);
}


// ======================================================
// LCD DRIVER  (diff + budgeted flush)
// ======================================================

static void hwPut(uint8_t r, uint8_t c, char ch)
{
    if (lcdPresent)
    {
        // Consecutive characters in one row need no setCursor()
        if (curRow != r || curCol != c) lcd.setCursor(c, r);
        lcd.write((uint8_t)ch);
    }

    curRow = r;
    curCol = c + 1;

    if (curCol >= UI_COLS) curRow = 255;   // past the last column: re-position next time

    writeCount++;
}


// Write at most `budget` changed characters. Returns how many.
static uint8_t flush(uint8_t budget)
{
    uint8_t done = 0;

    for (uint8_t r = 0; r < UI_ROWS && done < budget; r++)
    {
        for (uint8_t c = 0; c < UI_COLS && done < budget; c++)
        {
            if (want[r][c] != shown[r][c])
            {
                hwPut(r, c, want[r][c]);
                shown[r][c] = want[r][c];
                done++;
            }
        }
    }

    return done;
}


static void flushAll()
{
    while (flush(UI_ROWS * UI_COLS) > 0) {}
}


// Make every character count as "changed" (test / recovery)
static void invalidateShown()
{
    for (uint8_t r = 0; r < UI_ROWS; r++)
    {
        memset(shown[r], 1, UI_COLS);
        shown[r][UI_COLS] = '\0';
    }

    curRow = curCol = 255;
}


// ======================================================
// LEDs
// ======================================================

static void ledSet(bool green, bool red)
{
    ledGreen = green;
    ledRed   = red;

    digitalWrite(GREEN_LED_PIN, green ? HIGH : LOW);
    digitalWrite(RED_LED_PIN,   red   ? HIGH : LOW);
}


// ======================================================
// BUZZER  (non-blocking patterns)
// ======================================================

struct Seg { uint16_t ms; bool on; };

static const Seg PAT_IN[]  = { { UI_BEEP_SHORT_MS, true } };
static const Seg PAT_OUT[] = { { UI_BEEP_SHORT_MS, true },
                               { UI_BEEP_GAP_MS,   false },
                               { UI_BEEP_SHORT_MS, true } };
static const Seg PAT_ERR[] = { { UI_BEEP_LONG_MS,  true } };

#define PAT_LEN(p) ((uint8_t)(sizeof(p) / sizeof((p)[0])))

static const Seg* soundPat      = nullptr;
static uint8_t    soundLen      = 0;
static uint8_t    soundIdx      = 0;
static uint32_t   soundSegStart = 0;
static bool       soundActive   = false;

// Edge log (self-test measures real beep lengths)
static uint32_t sndLogT[8];
static uint8_t  sndLogN = 0;


#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  #define UI_LEDC_V3 1
#else
  #define UI_LEDC_V3 0
  static const uint8_t UI_LEDC_CHANNEL = 4;
#endif


static void buzzerInit()
{
#if !UI_BUZZER_ENABLED
    return;                       // no buzzer fitted: leave the pin alone
#endif
#if UI_BUZZER_PASSIVE
  #if UI_LEDC_V3
    ledcAttach(BUZZER_PIN, UI_BUZZER_FREQ_HZ, 8);
  #else
    ledcSetup(UI_LEDC_CHANNEL, UI_BUZZER_FREQ_HZ, 8);
    ledcAttachPin(BUZZER_PIN, UI_LEDC_CHANNEL);
  #endif
#else
    pinMode(BUZZER_PIN, OUTPUT);
    digitalWrite(BUZZER_PIN, LOW);
#endif
}


static void buzzerSet(bool on)
{
    if (sndLogN < sizeof(sndLogT) / sizeof(sndLogT[0])) sndLogT[sndLogN++] = millis();

    if (testMute) return;
#if !UI_BUZZER_ENABLED
    (void)on;
    return;                       // no buzzer fitted: silent
#endif

#if UI_BUZZER_PASSIVE
  #if UI_LEDC_V3
    ledcWriteTone(BUZZER_PIN, on ? UI_BUZZER_FREQ_HZ : 0);
  #else
    ledcWriteTone(UI_LEDC_CHANNEL, on ? UI_BUZZER_FREQ_HZ : 0);
  #endif
#else
    digitalWrite(BUZZER_PIN, on ? HIGH : LOW);
#endif
}


static void soundStart(const Seg* pat, uint8_t len)
{
    if (soundActive) buzzerSet(false);       // cut the previous sound

    sndLogN       = 0;
    soundPat      = pat;
    soundLen      = len;
    soundIdx      = 0;
    soundSegStart = millis();
    soundActive   = true;

    buzzerSet(pat[0].on);
}


static void soundStop()
{
    if (soundActive) buzzerSet(false);
    soundActive = false;
}


static void soundTick()
{
    if (!soundActive) return;

    if ((uint32_t)(millis() - soundSegStart) < soundPat[soundIdx].ms) return;

    soundIdx++;

    if (soundIdx >= soundLen)
    {
        buzzerSet(false);
        soundActive = false;
        return;
    }

    soundSegStart = millis();
    buzzerSet(soundPat[soundIdx].on);
}


// ======================================================
// SCREEN RENDERERS  (fill `want`, nothing else)
// ======================================================

// ---- LCD 16x2: every screen is 2 rows x 16 characters ----

// 1 - BOOT   row 1: title (or "Modules OK: 6/6"), row 2: status
static void renderBoot(const char* line2, const char* line3)
{
    clearWant();
    putCenter(0, (line2 != nullptr && line2[0] != '\0') ? line2 : "FP ATTENDANCE");
    putCenter(1, line3);
}


// 2 - IDLE CLOCK   row 1: "12-07  10:20:05"   row 2: "Place finger" / "WiFi:ON  Q:3" (taking turns)
static void renderIdle(const char* date, const char* time, bool timeOk,
                       bool wifi, uint16_t pending, bool info)
{
    clearWant();

    if (timeOk)
    {
        const char* md = (date != nullptr && strlen(date) >= 10) ? date + 5 : (date ? date : "");   // "MM-DD"
        putCenterf(0, "%.5s  %s", md, time);
    }
    else
    {
        putCenter(0, "CLOCK NOT SET!");
    }

    if (info) putTextf(1, 0, "WiFi:%-3s Q:%u", wifi ? "ON" : "OFF", (unsigned)pending);
    else      putCenter(1, timeOk ? "Place finger" : "Use SETTIME/SYNC");
}


// 3 / 4 - CHECK IN / CHECK OUT
static void renderCheck(bool in, const char* name, uint32_t uid,
                        const char* group, uint32_t epoch)
{
    // row 1: "CHECK IN   09:00"   row 2: the name (16). ID and group do not fit a 16x2.
    (void)uid;
    (void)group;
    clearWant();

    char t[RTC_TIME_LEN];
    rtcFormatTime(epoch, t, sizeof(t));

    putText(0, 0, in ? "CHECK IN" : "CHECK OUT");
    putText(0, UI_COLS - 5, t, 5);                 // HH:MM
    putText(1, 0, name, UI_NAME_MAX);
}


// 5 - DUPLICATE
static void renderDuplicate(const char* name)
{
    clearWant();
    putCenter(0, "Already scanned");
    putText(1, 0, name, UI_NAME_MAX);
}


// 6 - UNKNOWN FINGER
static void renderUnknown()
{
    clearWant();
    putCenter(0, "UNKNOWN FINGER");
    putCenter(1, "Not enrolled");
}


// 7 - STORAGE / SYNC STATUS
static void formatAge(bool never, uint32_t sec, char* out, size_t n)
{
    if (never)          snprintf(out, n, "never");
    else if (sec < 100) snprintf(out, n, "%us", (unsigned)sec);
    else if (sec < 6000) snprintf(out, n, "%um", (unsigned)(sec / 60));
    else
    {
        uint32_t h = sec / 3600;
        if (h > 999) h = 999;
        snprintf(out, n, "%uh", (unsigned)h);
    }
}


static void renderStorage(bool full, bool storageOk, uint16_t pending,
                          bool wifi, bool never, uint32_t ageSec)
{
    // row 1: "Mem:OK Q:37" (or "MEM FULL Q:500")   row 2: "WiFi:ON  S:25s"
    clearWant();

    if (full) putTextf(0, 0, "MEM FULL Q:%u", (unsigned)pending);
    else      putTextf(0, 0, "Mem:%s Q:%u", storageOk ? "OK" : "FAIL", (unsigned)pending);

    char age[8];
    formatAge(never, ageSec, age, sizeof(age));
    putTextf(1, 0, "WiFi:%-3s S:%s", wifi ? "ON" : "OFF", age);
}


// 8 - ERROR
static void renderError(const char* line1, const char* line2)
{
    // red LED + long beep say "error"; the 2 rows carry the message
    clearWant();
    putCenter(0, line1);
    putCenter(1, line2);
}


// 9 - ENROLLMENT
static void renderEnroll(FpEnrollStep step, uint16_t slot, bool showName = false)
{
    // row 1: "ENROLL slot 5"   row 2: "Place finger 1/2", "Remove finger", "Place again 2/2", ...
    // live enrollment: row 1 shows the slot and the student's name, so the student knows it is their turn
    clearWant();

    const StudentRecord* who = showName ? adminGetStudent(slot) : nullptr;

    if (who != nullptr) putCenterf(0, "%u %s", (unsigned)slot, who->name.c_str());
    else                putCenterf(0, "ENROLL slot %u", (unsigned)slot);

    const char* text = fpStepText(step);
    const char* part = "";

    switch (step)
    {
        case FpEnrollStep::PLACE_FIRST:  part = " 1/2";       break;
        case FpEnrollStep::PLACE_SECOND: part = " 2/2";       break;
        case FpEnrollStep::NONE:         text = "Cancelled";  break;
        default:                                              break;
    }

    putCenterf(1, "%s%s", text, part);
}


// Live versions (read the real system)
static void renderIdleLive()
{
    uint32_t now = rtcNow();

    char d[RTC_DATE_LEN], t[RTC_TIME_LEN];
    rtcFormatDate(now, d, sizeof(d));
    rtcFormatTime(now, t, sizeof(t));

    bool info = ((millis() / UI_IDLE_ALT_MS) % 2) == 1;    // row 2 takes turns

    renderIdle(d, t, rtcTimeValid(), syncWifiConnected(), storePendingCount(), info);
}


static void renderStorageLive(bool full)
{
    uint32_t last  = health ? health->lastSyncTime : 0;
    bool     never = (last == 0);
    uint32_t age   = never ? 0 : (uint32_t)(millis() - last) / 1000;

    renderStorage(full, storeReady(), storePendingCount(),
                  syncWifiConnected(), never, age);
}


// ======================================================
// SCREEN + FEEDBACK CONTROL
// ======================================================

static void holdFor(uint32_t ms)
{
    holdActive = true;
    holdUntil  = millis() + ms;
}


static void goIdle()
{
    holdActive = false;
    ledSet(false, false);
    screen    = UIScreen::IDLE_CLOCK;
    lastPaint = millis() - UI_REPAINT_MS;      // repaint on the next update
}


// Green/red LED + sound + timed screen
static void feedback(bool ok, const Seg* pat, uint8_t len, uint32_t holdMs)
{
    ledSet(ok, !ok);

    if (pat != nullptr) soundStart(pat, len);
    else                soundStop();

    holdFor(holdMs);
}


static void showCheck(bool in, const char* name, uint32_t uid,
                      const char* group, uint32_t epoch)
{
    renderCheck(in, name, uid, group, epoch);
    screen = in ? UIScreen::CHECK_IN : UIScreen::CHECK_OUT;

    if (in) feedback(true, PAT_IN,  PAT_LEN(PAT_IN),  FEEDBACK_DURATION_MS);
    else    feedback(true, PAT_OUT, PAT_LEN(PAT_OUT), FEEDBACK_DURATION_MS);
}


static void enrollCallback(FpEnrollStep step, uint16_t slot)
{
    enrollSlot = slot;

    // Same text as M2's default callback (this one replaces it)
    Serial.print("[M2] Enroll slot ");
    Serial.print((int)slot);
    Serial.print(": ");
    Serial.println(fpStepText(step));
}


// ======================================================
// CORE API
// ======================================================

bool uiInit(SystemHealth* h)
{
    health = h;

    pinMode(GREEN_LED_PIN, OUTPUT);
    pinMode(RED_LED_PIN,   OUTPUT);
    ledSet(false, false);

    buzzerInit();
    buzzerSet(false);

    Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);

    Wire.beginTransmission(LCD_I2C_ADDRESS);
    lcdPresent = (Wire.endTransmission() == 0);

    if (lcdPresent)
    {
        lcd.init();
        lcd.backlight();
        lcd.clear();
    }
    else
    {
        Serial.println("[M7] LCD not found on I2C - running without display");
    }

    // After clear() the LCD is blank
    for (uint8_t r = 0; r < UI_ROWS; r++)
    {
        memset(shown[r], ' ', UI_COLS);
        shown[r][UI_COLS] = '\0';
    }

    curRow = curCol = 255;

    renderBoot("", "Starting...");
    flushAll();
    screen = UIScreen::BOOT;

    fpSetEnrollCallback(enrollCallback);

    Serial.println(lcdPresent ? "[M7] LCD ready (16x2)" : "[M7] UI ready (no LCD)");

    return lcdPresent;
}


void uiBootDone()
{
    uint8_t ok = 0;

    if (health != nullptr)
    {
        const ModuleStatus& m = health->modules;

        ok += (m.fingerprint == ModuleState::OK);
        ok += (m.rtc         == ModuleState::OK);
        ok += (m.storage     == ModuleState::OK);
        ok += (m.wifi        == ModuleState::OK);
        ok += (m.ui          == ModuleState::OK);
        ok += (m.admin       == ModuleState::OK);
    }

    char l2[UI_COLS + 1];
    snprintf(l2, sizeof(l2), "Modules OK: %u/6", (unsigned)ok);

    renderBoot(l2, ok == 6 ? "System ready" : "Check Serial log");
    screen = UIScreen::BOOT;

    holdFor(UI_BOOT_HOLD_MS);
}


void uiShowResult(const AttendanceEvent& ev)
{
    const StudentRecord* st = ev.slot ? adminGetStudent(ev.slot) : nullptr;

    char fallback[16];
    snprintf(fallback, sizeof(fallback), "Slot %u", (unsigned)ev.slot);

    const char* name  = st ? st->name.c_str()  : fallback;
    const char* group = st ? st->group.c_str() : "";
    uint32_t    uid   = st ? st->uid           : 0;

    switch (ev.status)
    {
        case AttendanceStatus::ATT_IN:
            showCheck(true,  name, uid, group, ev.epoch);
            break;

        case AttendanceStatus::ATT_OUT:
            showCheck(false, name, uid, group, ev.epoch);
            break;

        case AttendanceStatus::ATT_DUPLICATE:
            renderDuplicate(name);
            screen = UIScreen::DUPLICATE;
            feedback(false, nullptr, 0, FEEDBACK_DURATION_MS);   // red, silent
            break;

        case AttendanceStatus::ATT_UNKNOWN:
            renderUnknown();
            screen = UIScreen::UNKNOWN_FINGER;
            feedback(false, PAT_ERR, PAT_LEN(PAT_ERR), FEEDBACK_DURATION_MS);
            break;

        case AttendanceStatus::ATT_STORAGE_FULL:
            storageFull = true;
            renderStorageLive(true);
            screen = UIScreen::STORAGE_SYNC_STATUS;
            feedback(false, PAT_ERR, PAT_LEN(PAT_ERR), FEEDBACK_DURATION_MS);
            break;

        case AttendanceStatus::ATT_ERROR:
        default:
            uiShowError("Scan failed", "Check sensor/RTC");
            break;
    }
}


void uiShowError(const char* line1, const char* line2)
{
    renderError(line1, line2);
    screen = UIScreen::ERROR_SCREEN;
    feedback(false, PAT_ERR, PAT_LEN(PAT_ERR), FEEDBACK_DURATION_MS);
}


UIScreen uiCurrentScreen()
{
    return screen;
}


void uiUpdate()
{
    soundTick();

    if (fpEnrollActive())
    {
        // ---- enrollment has the display ----
        FpEnrollStep step = fpEnrollStep();

        if (!wasEnrolling || screen != UIScreen::ENROLLMENT ||
            step != lastEnrollStep || enrollSlot != lastEnrollSlot)
        {
            wasEnrolling   = true;
            holdActive     = false;
            lastEnrollStep = step;
            lastEnrollSlot = enrollSlot;

            ledSet(false, false);
            renderEnroll(step, enrollSlot, true);
            screen = UIScreen::ENROLLMENT;
        }
    }
    else
    {
        if (wasEnrolling)
        {
            // Enrollment just ended: show the result for 1.5 s
            wasEnrolling = false;

            FpEnrollStep step = fpEnrollStep();
            bool ok = (step == FpEnrollStep::DONE);

            renderEnroll(step, enrollSlot, true);
            screen = UIScreen::ENROLLMENT;

            feedback(ok, ok ? PAT_IN : PAT_ERR,
                     ok ? PAT_LEN(PAT_IN) : PAT_LEN(PAT_ERR),
                     FEEDBACK_DURATION_MS);
        }
        else if (holdActive && reached(holdUntil))
        {
            storageFull = false;
            goIdle();
        }

        // M3's self-test resets the callback to M2's default:
        // take it back so the slot number keeps showing.
        fpSetEnrollCallback(enrollCallback);

        // Live screens repaint a few times per second
        if (reached(lastPaint + UI_REPAINT_MS))
        {
            lastPaint = millis();

            if (screen == UIScreen::IDLE_CLOCK)
            {
                renderIdleLive();
            }
            else if (screen == UIScreen::STORAGE_SYNC_STATUS)
            {
                renderStorageLive(storageFull);
            }
        }
    }

    flush(UI_FLUSH_CHARS_PER_CALL);
}


// ======================================================
// DEMO SCREENS  (UI SHOW <n>, self-test)
// ======================================================

// worst = longest possible content (self-test: no overflow)
static void renderDemo(UIScreen s, bool worst)
{
    const char* name  = worst ? "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW" : "Sample Student";
    const char* group = worst ? "WWWWWWWWWWWWWWW" : "G1";
    uint32_t    uid   = worst ? 999999999UL : 202600001UL;
    uint32_t    epoch = worst ? 4102444799UL : 1796292000UL;

    switch (s)
    {
        case UIScreen::BOOT:
            renderBoot("Modules OK: 6/6", "System ready");
            break;

        case UIScreen::IDLE_CLOCK:
            renderIdle("2026-12-05", "12:00:00", true, !worst,
                       worst ? 65535 : 12, worst);       // worst: the longer "WiFi:OFF Q:65535" row
            break;

        case UIScreen::CHECK_IN:
            renderCheck(true, name, uid, group, epoch);
            break;

        case UIScreen::CHECK_OUT:
            renderCheck(false, name, uid, group, epoch);
            break;

        case UIScreen::DUPLICATE:
            renderDuplicate(name);
            break;

        case UIScreen::UNKNOWN_FINGER:
            renderUnknown();
            break;

        case UIScreen::STORAGE_SYNC_STATUS:
            renderStorage(worst, !worst, worst ? 65535 : 37, !worst,
                          worst, worst ? 4000000000UL : 25);
            break;

        case UIScreen::ERROR_SCREEN:
            renderError(worst ? "WWWWWWWWWWWWWWWWWWWWWWWW" : "Scan failed",
                        worst ? "WWWWWWWWWWWWWWWWWWWWWWWW" : "Check sensor/RTC");
            break;

        case UIScreen::ENROLLMENT:
            renderEnroll(FpEnrollStep::PLACE_FIRST, worst ? 255 : 5);
            break;
    }
}


void uiShowNotice(const char* line1, const char* line2, uint32_t holdMs)
{
    if (fpEnrollActive()) return;          // enrollment owns the display

    wasEnrolling = false;
    storageFull  = false;

    clearWant();
    putCenter(0, line1 ? line1 : "");
    putCenter(1, line2 ? line2 : "");
    ledSet(false, false);
    screen = UIScreen::ENROLLMENT;
    holdFor(holdMs);
}


void uiShowScreen(UIScreen s)
{
    if (fpEnrollActive()) return;          // enrollment owns the display

    wasEnrolling = false;
    storageFull  = false;

    if (s == UIScreen::IDLE_CLOCK)
    {
        goIdle();
        return;
    }

    renderDemo(s, false);
    screen = s;

    switch (s)
    {
        case UIScreen::CHECK_IN:
            feedback(true,  PAT_IN,  PAT_LEN(PAT_IN),  UI_DEMO_HOLD_MS);
            break;

        case UIScreen::CHECK_OUT:
            feedback(true,  PAT_OUT, PAT_LEN(PAT_OUT), UI_DEMO_HOLD_MS);
            break;

        case UIScreen::DUPLICATE:
            feedback(false, nullptr, 0,                UI_DEMO_HOLD_MS);
            break;

        case UIScreen::UNKNOWN_FINGER:
        case UIScreen::ERROR_SCREEN:
            feedback(false, PAT_ERR, PAT_LEN(PAT_ERR), UI_DEMO_HOLD_MS);
            break;

        case UIScreen::STORAGE_SYNC_STATUS:
            renderStorageLive(false);              // real numbers
            ledSet(false, false);
            holdFor(UI_DEMO_HOLD_MS);
            break;

        default:                                   // BOOT, ENROLLMENT
            ledSet(false, false);
            holdFor(UI_DEMO_HOLD_MS);
            break;
    }
}


// ======================================================
// SERIAL COMMANDS
// ======================================================

static const char* const SCREEN_NAMES[9] =
{
    "BOOT", "IDLE_CLOCK", "CHECK_IN", "CHECK_OUT", "DUPLICATE",
    "UNKNOWN_FINGER", "STORAGE_SYNC_STATUS", "ERROR_SCREEN", "ENROLLMENT"
};


bool uiHandleCommand(const char* line)
{
    if (line == nullptr) return false;

    // Upper-case, trimmed copy
    char buf[24];
    size_t n = 0;

    while (*line == ' ') line++;

    while (*line && n < sizeof(buf) - 1)
    {
        char c = *line++;
        buf[n++] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
    }

    while (n > 0 && buf[n - 1] == ' ') n--;
    buf[n] = '\0';

    if (strncmp(buf, "UI", 2) != 0 || (buf[2] != '\0' && buf[2] != ' ')) return false;

    const char* arg = buf + 2;
    while (*arg == ' ') arg++;

    if (strcmp(arg, "TEST") == 0)
    {
        uiSelfTest();
    }
    else if (strncmp(arg, "SHOW", 4) == 0 && (arg[4] == ' ' || arg[4] == '\0'))
    {
        const char* p = arg + 4;
        while (*p == ' ') p++;

        if (*p < '1' || *p > '9' || p[1] != '\0')
        {
            Serial.println("[M7] UI SHOW <1-9>: 1 BOOT 2 IDLE 3 IN 4 OUT 5 DUPLICATE "
                           "6 UNKNOWN 7 STORAGE 8 ERROR 9 ENROLL");
        }
        else if (fpEnrollActive())
        {
            Serial.println("[M7] Enrollment busy");
        }
        else
        {
            uint8_t idx = (uint8_t)(*p - '1');

            uiShowScreen((UIScreen)idx);

            Serial.print("[M7] Screen ");
            Serial.print(idx + 1);
            Serial.print(": ");
            Serial.println(SCREEN_NAMES[idx]);
        }
    }
    else if (strcmp(arg, "STATUS") == 0)
    {
        Serial.print("[M7] LCD ");
        Serial.print(lcdPresent ? "present" : "NOT found");
        Serial.print(" | screen ");
        Serial.print(SCREEN_NAMES[(uint8_t)screen]);
        Serial.print(" | LED ");
        Serial.print(ledGreen ? "green" : (ledRed ? "red" : "off"));
        Serial.print(" | chars written ");
        Serial.println((unsigned long)writeCount);
    }
    else
    {
        Serial.println("[M7] Commands: UI TEST | UI SHOW <1-9> | UI STATUS");
    }

    return true;
}


// ======================================================
// SELF-TEST: 6 CASES
// ======================================================

static int stPassed = 0, stFailed = 0;


static void stCheck(bool ok, const char* name)
{
    if (ok) stPassed++; else stFailed++;

    Serial.print(ok ? "  PASS  " : "  FAIL  ");
    Serial.println(name);
}


// Pure-printable ASCII and a '\0' guard after every row?
static bool bufferClean()
{
    for (uint8_t r = 0; r < UI_ROWS; r++)
    {
        if (want[r][UI_COLS] != '\0') return false;

        for (uint8_t c = 0; c < UI_COLS; c++)
        {
            if (want[r][c] < 0x20 || want[r][c] > 0x7E) return false;
        }
    }

    return true;
}


// Segment i of the last sound, in ms (edge[i+1] - edge[i])
static uint32_t soundSeg(uint8_t i)
{
    return sndLogT[i + 1] - sndLogT[i];
}


// Run one pattern to the end, return true if it finished
static bool runSound(const Seg* pat, uint8_t len)
{
    soundStart(pat, len);

    uint32_t t0 = millis();

    while (soundActive && (uint32_t)(millis() - t0) < 2000) soundTick();

    return !soundActive;
}


static bool near(uint32_t value, uint32_t target)
{
    return value + 100 >= target && value <= target + 100;
}


bool uiSelfTest()
{
    if (fpEnrollActive())
    {
        Serial.println("[M7] Enrollment busy");
        return false;
    }

    stPassed = stFailed = 0;
    testMute = true;

    Serial.println("[M7] ===== UI SELF-TEST =====");

    // ---- 1: 40-character names are cut to 16 ----
    {
        const char* longName = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abcd";   // 40

        renderCheck(true, longName, 202600001UL, "G1", 1796292000UL);

        bool ok = (memcmp(want[1], "ABCDEFGHIJKLMNOP", 16) == 0) &&
                  (want[1][UI_COLS] == '\0') &&
                  (strchr(want[0], 'Q') == nullptr) &&      // title row untouched
                  (memcmp(want[0], "CHECK IN", 8) == 0);

        renderDuplicate(longName);
        ok = ok && (memcmp(want[1], "ABCDEFGHIJKLMNOP", 16) == 0) &&
                   (strchr(want[0], 'Q') == nullptr);

        // UTF-8 (Arabic) must not put garbage on the LCD
        renderCheck(true, "\xD9\x85\xD8\xAD\xD9\x85\xD8\xAF", 1, "G1", 1796292000UL);
        ok = ok && bufferClean();

        stCheck(ok, "1: 40-character names truncate to 16");
    }

    // ---- 2: no overflow on any of the 4 lines ----
    {
        bool ok = true;

        for (uint16_t s = 0; s < 9 && ok; s++)
        {
            renderDemo((UIScreen)s, true);     // worst-case content
            ok = bufferClean();
        }

        for (uint8_t st = 0; st <= (uint8_t)FpEnrollStep::FAILED && ok; st++)
        {
            renderEnroll((FpEnrollStep)st, 255);
            ok = bufferClean();
        }

        stCheck(ok, "2: no overflow on 2 lines (9 screens, worst case)");
    }

    // ---- 3: no call longer than 20 ms (no delay()) ----
    {
        uint32_t worst = 0;

        for (uint16_t s = 0; s < 9; s++)
        {
            renderDemo((UIScreen)s, true);
            invalidateShown();                  // force a full redraw

            for (;;)
            {
                uint32_t t0 = micros();
                uint8_t  n  = flush(UI_FLUSH_CHARS_PER_CALL);
                uint32_t d  = micros() - t0;

                if (d > worst) worst = d;
                if (n == 0) break;
            }
        }

        goIdle();

        for (uint8_t i = 0; i < 100; i++)
        {
            uint32_t t0 = micros();
            uiUpdate();
            uint32_t d  = micros() - t0;

            if (d > worst) worst = d;
        }

        Serial.print("        slowest call: ");
        Serial.print(worst / 1000.0f, 1);
        Serial.println(" ms");

        stCheck(worst <= 20000UL, "3: no call over 20 ms (non-blocking)");
    }

    // ---- 4: back to idle 1.5 s after a result ----
    {
        showCheck(true, "Test", 202600001UL, "G1", 1796292000UL);

        uint32_t t0       = millis();
        uint32_t tIdle    = 0;
        bool     early    = false;

        while ((uint32_t)(millis() - t0) < 2000)
        {
            uiUpdate();

            uint32_t el = millis() - t0;

            if (el >= 1000 && el < 1300 && screen == UIScreen::CHECK_IN && ledGreen) early = true;

            if (tIdle == 0 && screen == UIScreen::IDLE_CLOCK)
            {
                tIdle = el;
                break;
            }
        }

        bool ok = early && tIdle >= FEEDBACK_DURATION_MS - 100 &&
                  tIdle <= FEEDBACK_DURATION_MS + 100 && !ledGreen && !ledRed;

        Serial.print("        idle after ");
        Serial.print((unsigned long)tIdle);
        Serial.println(" ms");

        stCheck(ok, "4: returns to idle after 1.5 s");
    }

    // ---- 5: clock repaint writes only the changed characters ----
    {
        renderIdle("2026-12-05", "10:20:05", true, true, 3, false);
        flushAll();

        uint32_t w0 = writeCount;
        renderIdle("2026-12-05", "10:20:05", true, true, 3, false);
        flushAll();
        uint32_t same = writeCount - w0;                 // 0

        w0 = writeCount;
        renderIdle("2026-12-05", "10:20:06", true, true, 3, false);
        flushAll();
        uint32_t oneSec = writeCount - w0;               // 1

        renderIdle("2026-12-05", "10:20:59", true, true, 3, false);
        flushAll();

        w0 = writeCount;
        renderIdle("2026-12-05", "10:21:00", true, true, 3, false);
        flushAll();
        uint32_t rollover = writeCount - w0;             // 3

        Serial.print("        writes: same ");
        Serial.print((unsigned long)same);
        Serial.print(", +1 s ");
        Serial.print((unsigned long)oneSec);
        Serial.print(", rollover ");
        Serial.println((unsigned long)rollover);

        stCheck(same == 0 && oneSec == 1 && rollover <= 3, "5: clock redraws only changed characters");
    }

    // ---- 6: sound timing within +-100 ms ----
    {
        bool ok = runSound(PAT_IN, PAT_LEN(PAT_IN)) && sndLogN == 2 &&
                  near(soundSeg(0), UI_BEEP_SHORT_MS);

        ok = ok && runSound(PAT_OUT, PAT_LEN(PAT_OUT)) && sndLogN == 4 &&
             near(soundSeg(0), UI_BEEP_SHORT_MS) &&
             near(soundSeg(1), UI_BEEP_GAP_MS) &&
             near(soundSeg(2), UI_BEEP_SHORT_MS);

        ok = ok && runSound(PAT_ERR, PAT_LEN(PAT_ERR)) && sndLogN == 2 &&
             near(soundSeg(0), UI_BEEP_LONG_MS);

        stCheck(ok, "6: sound timing within 100 ms (IN, OUT, error)");
    }

    // ---- restore ----
    testMute = false;
    soundStop();
    storageFull = false;
    goIdle();

    Serial.print("[M7] ");
    Serial.print(stPassed);
    Serial.print(" passed, ");
    Serial.print(stFailed);
    Serial.println(" failed");

    return stFailed == 0;
}
