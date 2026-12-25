// ======================================================
// M2 - FINGERPRINT (real + mock)
// ======================================================
//
// One shared logic layer (enrollment state machine, API)
// on top of two small drivers:
//
//   SIMULATION == 0 : real sensor, Adafruit_Fingerprint
//   SIMULATION == 1 : mock sensor driven by "SCAN <n>"
//
// Both drivers expose the same drv* functions, so the
// logic tested in the mock is the logic that runs on
// the real sensor.
// ======================================================

#include "fingerprint.h"
#include <stdlib.h>
#include <string.h>

#if !SIMULATION
#include <Adafruit_Fingerprint.h>
#endif


// ======================================================
// SHARED STATE
// ======================================================

enum DrvResult : uint8_t
{
    DRV_OK,
    DRV_NOFINGER,
    DRV_RETRY,      // finger there but image unusable
    DRV_MISMATCH,   // 2 captures are different fingers
    DRV_ERROR       // communication / sensor error
};

static bool             fpReady        = false;
static uint16_t         lastConfidence = 0;

static FpEnrollStep     enrollStep     = FpEnrollStep::NONE;
static uint16_t          enrollSlot     = 0;
static uint32_t         enrollStartMs  = 0;
static FpEnrollCallback enrollCb       = nullptr;


static bool validSlot(long slot)
{
    return slot >= 1 && slot <= MAX_STUDENTS;
}


// ======================================================
// REAL DRIVER  (SIMULATION == 0)
// ======================================================
#if !SIMULATION

static Adafruit_Fingerprint finger(&Serial2);

// true when fpFingerDetected() already captured an image
// that fpIdentify() can use without a second capture
static bool     imagePending = false;
static uint32_t lastPollMs   = 0;

// After a scan, the same touch must end (finger lifted)
// before a new scan is accepted. Stops one long press
// from being read again when FEEDBACK returns to IDLE.
static bool     needLift     = false;


// ---- v5: which slots hold a template (999 slots) ----
// Asking the sensor slot by slot (loadModel) takes ~20 ms each = 20 s for 999.
// The R307 can send its whole index table (command 0x1F, 256 slots per page)
// in 4 short replies, so the board keeps a copy and updates it on enroll/delete.
static uint8_t  idxHas[(MAX_STUDENTS + 8) / 8];     // bit set = template stored
static uint8_t  idxKnown[(MAX_STUDENTS + 8) / 8];   // bit set = idxHas is up to date for that slot
static bool bitGet(const uint8_t* m, uint16_t s) { return (m[s >> 3] >> (s & 7)) & 1; }
static void bitPut(uint8_t* m, uint16_t s, bool v) { if (v) m[s >> 3] |= (uint8_t)(1 << (s & 7)); else m[s >> 3] &= (uint8_t)~(1 << (s & 7)); }

// v6.6: search ALL slots. The library's fingerFastSearch() only searches
// templates 0..163 (a fixed 0x00A3 in Adafruit_Fingerprint.cpp), so a student
// in slot 474 was always "Unknown finger". This sends the sensor's Search
// command (0x04) for buffer 1, from slot 0 over the whole capacity.
static uint8_t searchAllSlots()
{
    uint16_t n = (finger.capacity > 0 && finger.capacity <= 1000) ? finger.capacity : 1000;
    uint8_t cmd[6] = { 0x04, 0x01, 0x00, 0x00, (uint8_t)(n >> 8), (uint8_t)(n & 0xFF) };
    Adafruit_Fingerprint_Packet out(FINGERPRINT_COMMANDPACKET, sizeof(cmd), cmd);
    finger.writeStructuredPacket(out);
    Adafruit_Fingerprint_Packet in(FINGERPRINT_ACKPACKET, 0, cmd);
    if (finger.getStructuredPacket(&in, 3000) != FINGERPRINT_OK) return FINGERPRINT_PACKETRECIEVEERR;
    if (in.type != FINGERPRINT_ACKPACKET) return FINGERPRINT_PACKETRECIEVEERR;
    if (in.data[0] == FINGERPRINT_OK)
    {
        finger.fingerID   = ((uint16_t)in.data[1] << 8) | in.data[2];
        finger.confidence = ((uint16_t)in.data[3] << 8) | in.data[4];
    }
    return in.data[0];
}

static bool readIndexPage(uint8_t page, uint8_t* bits32)
{
    uint8_t cmd[2] = { 0x1F, page };                          // ReadIndexTable
    Adafruit_Fingerprint_Packet out(FINGERPRINT_COMMANDPACKET, sizeof(cmd), cmd);
    finger.writeStructuredPacket(out);
    Adafruit_Fingerprint_Packet in(FINGERPRINT_ACKPACKET, 0, cmd);
    if (finger.getStructuredPacket(&in) != FINGERPRINT_OK) return false;
    if (in.type != FINGERPRINT_ACKPACKET || in.data[0] != FINGERPRINT_OK) return false;
    memcpy(bits32, &in.data[1], 32);
    return true;
}

static void drvAfterConnect()
{
    memset(idxKnown, 0, sizeof(idxKnown));
    if (finger.getParameters() == FINGERPRINT_OK && finger.capacity > 0 && finger.capacity <= MAX_STUDENTS)
    {
        Serial.print("[M2] Note: this sensor holds ");
        Serial.print(finger.capacity);
        Serial.print(" fingerprints, so slots above ");
        Serial.print(finger.capacity - 1);
        Serial.println(" cannot be enrolled.");
    }
    uint8_t bits[32];
    bool all = true;
    for (uint8_t page = 0; page * 256 <= MAX_STUDENTS; page++)
    {
        if (!readIndexPage(page, bits)) { all = false; break; }
        for (uint16_t i = 0; i < 256; i++)
        {
            uint16_t s = page * 256 + i;
            if (s < 1 || s > MAX_STUDENTS) continue;
            bitPut(idxHas, s, (bits[i >> 3] >> (i & 7)) & 1);
            bitPut(idxKnown, s, true);
        }
    }
    if (!all) Serial.println("[M2] Index table not available - slots are checked one by one");
}


static bool drvInit()
{
    Serial2.begin(FINGERPRINT_BAUD, SERIAL_8N1,
                  FINGERPRINT_RX_PIN, FINGERPRINT_TX_PIN);

    delay(FP_SENSOR_BOOT_MS);

    // On a cold power-on the R307 can still be starting when the ESP32
    // gets here, so ask a few times before giving up (sensor present:
    // answers at once; sensor missing: about 4 s, then the background
    // retry in fpTryReconnect() keeps looking).
    for (uint8_t attempt = 0; attempt < FP_INIT_ATTEMPTS; attempt++)
    {
        if (finger.verifyPassword()) { drvAfterConnect(); return true; }
        delay(FP_INIT_RETRY_GAP_MS);
    }
    return false;
}


static bool drvReconnect()
{
    if (!finger.verifyPassword()) return false;
    drvAfterConnect();
    return true;
}


static DrvResult drvGetImage()
{
    uint8_t p = finger.getImage();

    if (p == FINGERPRINT_OK)        return DRV_OK;
    if (p == FINGERPRINT_NOFINGER)  return DRV_NOFINGER;
    if (p == FINGERPRINT_IMAGEFAIL) return DRV_RETRY;

    return DRV_ERROR;
}


static DrvResult drvToTemplate(uint8_t buffer)
{
    uint8_t p = finger.image2Tz(buffer);

    if (p == FINGERPRINT_OK)          return DRV_OK;
    if (p == FINGERPRINT_IMAGEMESS ||
        p == FINGERPRINT_FEATUREFAIL) return DRV_RETRY;

    return DRV_ERROR;
}


static bool drvFingerPresent()
{
    if (imagePending) return true;

    DrvResult r = drvGetImage();

    if (needLift)
    {
        if (r == DRV_NOFINGER) needLift = false;
        return false;
    }

    if (r == DRV_OK)
    {
        imagePending = true;
        return true;
    }

    return false;
}


static int16_t drvIdentify()
{
    if (!imagePending)
    {
        DrvResult r = drvGetImage();

        if (r == DRV_NOFINGER) return FP_NO_FINGER;
        if (r == DRV_RETRY)    { needLift = true; return FP_UNKNOWN; }
        if (r == DRV_ERROR)    return FP_ERROR;
    }

    imagePending = false;
    needLift     = true;

    DrvResult t = drvToTemplate(1);

    if (t == DRV_RETRY) return FP_UNKNOWN;
    if (t != DRV_OK)    return FP_ERROR;

    uint8_t p = searchAllSlots();                 // v6.6: all 1000 slots, not only 0..163

    if (p == FINGERPRINT_NOTFOUND) return FP_UNKNOWN;
    if (p != FINGERPRINT_OK)       return FP_ERROR;

    // A template outside 1..MAX_STUDENTS is not a student
    if (!validSlot(finger.fingerID)) return FP_UNKNOWN;

    lastConfidence = finger.confidence;

    return (int16_t)finger.fingerID;
}


static DrvResult drvCaptureTo(uint8_t buffer)
{
    DrvResult r = drvGetImage();

    if (r != DRV_OK) return r;

    return drvToTemplate(buffer);
}


static bool drvFingerLifted()
{
    return finger.getImage() == FINGERPRINT_NOFINGER;
}


static DrvResult drvStore(uint16_t slot)
{
    uint8_t p = finger.createModel();

    if (p == FINGERPRINT_ENROLLMISMATCH) return DRV_MISMATCH;
    if (p != FINGERPRINT_OK)             return DRV_ERROR;

    // storeModel overwrites an existing template in the slot
    p = finger.storeModel(slot);
    bitPut(idxKnown, slot, false);                           // ask again next time

    if (p != FINGERPRINT_OK) return DRV_ERROR;
    bitPut(idxHas, slot, true); bitPut(idxKnown, slot, true);
    return DRV_OK;
}


static bool drvDelete(uint16_t slot)
{
    bool ok = finger.deleteModel(slot) == FINGERPRINT_OK;
    bitPut(idxKnown, slot, false);
    if (ok) { bitPut(idxHas, slot, false); bitPut(idxKnown, slot, true); }
    return ok;
}


static int16_t drvCount()
{
    if (finger.getTemplateCount() != FINGERPRINT_OK) return -1;

    return (int16_t)finger.templateCount;
}


static bool drvIsEnrolled(uint16_t slot)
{
    if (bitGet(idxKnown, slot)) return bitGet(idxHas, slot);
    bool has = finger.loadModel(slot) == FINGERPRINT_OK;
    bitPut(idxHas, slot, has); bitPut(idxKnown, slot, true);
    return has;
}


static void drvResetPending()
{
    imagePending = false;
    needLift     = false;
}


// ======================================================
// MOCK DRIVER  (SIMULATION == 1)
// ======================================================
#else

static const int16_t SIM_UNKNOWN_FINGER = 99;

static bool    simConnected = true;

// finger currently on the mock sensor (0 = none).
// One SCAN = one touch: it is consumed when read.
static int16_t simPending   = 0;

// simDb[slot] = which finger is stored there (0 = empty)
static int16_t simDb[MAX_STUDENTS + 1] = { 0 };

// the two enrollment captures (index 1 and 2)
static int16_t simCapture[3] = { 0 };


static bool drvInit()
{
    return simConnected;
}


static bool drvFingerPresent()
{
    return simPending != 0;
}


static int16_t drvIdentify()
{
    if (simPending == 0) return FP_NO_FINGER;

    int16_t f = simPending;
    simPending = 0;

    if (f == SIM_UNKNOWN_FINGER) return FP_UNKNOWN;

    for (uint16_t s = 1; s <= MAX_STUDENTS; s++)
    {
        if (simDb[s] == f)
        {
            lastConfidence = 100;
            return (int16_t)s;
        }
    }

    return FP_UNKNOWN;
}


static DrvResult drvCaptureTo(uint8_t buffer)
{
    if (simPending == 0) return DRV_NOFINGER;

    int16_t f = simPending;
    simPending = 0;

    if (f == SIM_UNKNOWN_FINGER)
    {
        Serial.println("[M2-SIM] Finger 99 means 'unknown' and cannot be enrolled.");
        return DRV_RETRY;
    }

    simCapture[buffer] = f;
    return DRV_OK;
}


static bool drvFingerLifted()
{
    // A mock touch is consumed when read, so it is
    // always lifted by the time we check.
    return simPending == 0;
}


static DrvResult drvStore(uint16_t slot)
{
    if (simCapture[1] != simCapture[2]) return DRV_MISMATCH;

    simDb[slot] = simCapture[1];
    return DRV_OK;
}


static bool drvDelete(uint16_t slot)
{
    simDb[slot] = 0;
    return true;
}


static int16_t drvCount()
{
    int16_t n = 0;

    for (uint16_t s = 1; s <= MAX_STUDENTS; s++)
    {
        if (simDb[s] != 0) n++;
    }

    return n;
}


static bool drvIsEnrolled(uint16_t slot)
{
    return simDb[slot] != 0;
}


static void drvResetPending()
{
    simPending = 0;
}


void fpSimSetSensorConnected(bool connected)
{
    simConnected = connected;
}


int16_t fpSimGetTemplate(uint16_t s) { return validSlot(s) ? simDb[s] : 0; }
void fpSimRestoreTemplate(uint16_t s, int16_t f) { if (validSlot(s)) simDb[s] = f; }

void fpSimPlaceFinger(int16_t f)
{
    simPending = f;
}

#endif  // SIMULATION


// ======================================================
// ENROLLMENT STEP REPORTING
// ======================================================

const char* fpStepText(FpEnrollStep step)
{
    // Max 16 characters: fits a 16x2 LCD line (M7)
    switch (step)
    {
        case FpEnrollStep::NONE:         return "Ready";
        case FpEnrollStep::PLACE_FIRST:  return "Place finger";
        case FpEnrollStep::REMOVE:       return "Remove finger";
        case FpEnrollStep::PLACE_SECOND: return "Place again";
        case FpEnrollStep::STORING:      return "Saving...";
        case FpEnrollStep::DONE:         return "Enrolled OK";
        case FpEnrollStep::FAILED:       return "Enroll failed";
    }

    return "?";
}


static void defaultEnrollCallback(FpEnrollStep step, uint16_t slot)
{
    Serial.print("[M2] Enroll slot ");
    Serial.print((int)slot);
    Serial.print(": ");
    Serial.println(fpStepText(step));
}


static void setStep(FpEnrollStep step)
{
    if (step == enrollStep) return;

    enrollStep = step;

    FpEnrollCallback cb = enrollCb ? enrollCb : defaultEnrollCallback;
    cb(step, enrollSlot);
}


void fpSetEnrollCallback(FpEnrollCallback cb)
{
    enrollCb = cb;
}


// ======================================================
// CORE API
// ======================================================

bool fpInit()
{
    uint32_t t0 = millis();

    fpReady    = drvInit();
    enrollStep = FpEnrollStep::NONE;
    drvResetPending();

    uint32_t elapsed = millis() - t0;

    if (fpReady)
    {
        Serial.print("[M2] Sensor OK, templates stored: ");
        Serial.println((int)drvCount());
    }
    else
    {
        Serial.print("[M2] Sensor not responding after ");
        Serial.print((unsigned long)elapsed);
        Serial.println(" ms");
    }

    return fpReady;
}


bool fpIsReady()
{
    return fpReady;
}


// Called every loop while the sensor is missing: one quiet attempt every
// FP_RECONNECT_EVERY_MS, so a sensor that was late or had a loose wire
// comes back without restarting the board.
bool fpTryReconnect()
{
    if (fpReady) return true;

#if !SIMULATION
    static uint32_t lastTry = 0;
    uint32_t now = millis();
    if (now - lastTry < FP_RECONNECT_EVERY_MS) return false;
    lastTry = now;

    if (!drvReconnect()) return false;

    fpReady    = true;
    enrollStep = FpEnrollStep::NONE;
    drvResetPending();
    Serial.print("[M2] Sensor found again, templates stored: ");
    Serial.println((int)drvCount());
    return true;
#else
    return false;
#endif
}


bool fpEnrollActive()
{
    return enrollStep == FpEnrollStep::PLACE_FIRST  ||
           enrollStep == FpEnrollStep::REMOVE       ||
           enrollStep == FpEnrollStep::PLACE_SECOND ||
           enrollStep == FpEnrollStep::STORING;
}


FpEnrollStep fpEnrollStep()
{
    return enrollStep;
}


// true while M3 runs ENROLL ALL: a finger placed between two students
// must not be read as an attendance scan
static bool scanPaused = false;

void fpPauseScanning(bool paused)
{
    scanPaused = paused;
}


bool fpFingerDetected()
{
    if (!fpReady || fpEnrollActive() || scanPaused) return false;

#if !SIMULATION
    if (imagePending) return true;

    uint32_t now = millis();

    if (now - lastPollMs < FP_POLL_INTERVAL_MS) return false;

    lastPollMs = now;
#endif

    return drvFingerPresent();
}


int16_t fpIdentify()
{
    if (!fpReady) return FP_ERROR;

    // Sensor is busy with enrollment: do not steal the touch
    if (fpEnrollActive()) return FP_NO_FINGER;

    lastConfidence = 0;

    return drvIdentify();
}


bool fpScan(ScanResult& out)
{
    int16_t r = fpIdentify();

    out.timestamp = millis();
    out.slot      = r;
    out.detected  = (r != FP_NO_FINGER);
    out.known     = (r >= 1);

    return out.detected;
}


uint16_t fpLastConfidence()
{
    return lastConfidence;
}


void fpUpdate()
{
    if (!fpReady || !fpEnrollActive()) return;

    uint32_t now = millis();

    if (now - enrollStartMs >= FP_ENROLL_TIMEOUT_MS)
    {
        Serial.println("[M2] Enrollment timed out.");
        setStep(FpEnrollStep::FAILED);
        return;
    }

#if !SIMULATION
    // One sensor command per poll interval keeps loop() fast
    if (now - lastPollMs < FP_POLL_INTERVAL_MS) return;

    lastPollMs = now;
#endif

    DrvResult r;

    switch (enrollStep)
    {
        case FpEnrollStep::PLACE_FIRST:

            r = drvCaptureTo(1);

            if (r == DRV_OK)         setStep(FpEnrollStep::REMOVE);
            else if (r == DRV_RETRY) Serial.println("[M2] Image unclear, place finger again.");
            else if (r == DRV_ERROR) setStep(FpEnrollStep::FAILED);
            break;

        case FpEnrollStep::REMOVE:

            if (drvFingerLifted()) setStep(FpEnrollStep::PLACE_SECOND);
            break;

        case FpEnrollStep::PLACE_SECOND:

            r = drvCaptureTo(2);

            if (r == DRV_OK)         setStep(FpEnrollStep::STORING);
            else if (r == DRV_RETRY) Serial.println("[M2] Image unclear, place finger again.");
            else if (r == DRV_ERROR) setStep(FpEnrollStep::FAILED);
            break;

        case FpEnrollStep::STORING:

            r = drvStore(enrollSlot);

            if (r == DRV_OK)
            {
                setStep(FpEnrollStep::DONE);
            }
            else
            {
                if (r == DRV_MISMATCH)
                    Serial.println("[M2] The two captures did not match.");

                setStep(FpEnrollStep::FAILED);
            }
            break;

        default:
            break;
    }
}


// ======================================================
// ENROLLMENT / DATABASE API
// ======================================================

bool fpEnroll(uint16_t slot)
{
    if (!fpReady || !validSlot(slot) || fpEnrollActive()) return false;

    enrollSlot    = slot;
    enrollStartMs = millis();

    drvResetPending();

#if !SIMULATION
    lastPollMs = 0;
#endif

    // Force the callback even if the last run ended the same way
    enrollStep = FpEnrollStep::NONE;
    setStep(FpEnrollStep::PLACE_FIRST);

    return true;
}


void fpEnrollCancel()
{
    if (!fpEnrollActive()) return;

    Serial.println("[M2] Enrollment cancelled.");
    setStep(FpEnrollStep::FAILED);
}


bool fpDelete(uint16_t slot)
{
    if (!fpReady || !validSlot(slot)) return false;

    return drvDelete(slot);
}


int16_t fpCount()
{
    if (!fpReady) return -1;

    return drvCount();
}


bool fpIsEnrolled(uint16_t slot)
{
    if (!fpReady || !validSlot(slot)) return false;

    return drvIsEnrolled(slot);
}


// ======================================================
// SERIAL COMMANDS
// ======================================================

// Parses a whole-number argument. Returns false if missing/invalid.
static bool parseNumber(const char* s, long& out)
{
    while (*s == ' ') s++;

    if (*s == '\0') return false;

    char* end = nullptr;
    out = strtol(s, &end, 10);

    while (*end == ' ') end++;

    return *end == '\0';
}


// true if line == word, or line starts with "word "
static bool isCommand(const char* line, const char* word, const char** args)
{
    size_t n = strlen(word);

    if (strncmp(line, word, n) != 0) return false;
    if (line[n] != '\0' && line[n] != ' ') return false;

    *args = line + n;
    return true;
}


static void printSlotUsage(const char* cmd)
{
    Serial.print("[M2] Usage: FP ");
    Serial.print(cmd);
    Serial.print(" <1-");
    Serial.print((int)MAX_STUDENTS);
    Serial.println(">");
}


bool fpHandleCommand(const char* line)
{
    // Upper-case, trimmed copy
    char buf[40];
    size_t len = 0;

    while (*line == ' ' || *line == '\t') line++;

    while (*line && len < sizeof(buf) - 1)
    {
        char c = *line++;
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        buf[len++] = c;
    }

    while (len > 0 && (buf[len - 1] == ' ' || buf[len - 1] == '\t' || buf[len - 1] == '\r'))
        len--;

    buf[len] = '\0';

    const char* args = nullptr;
    long n = 0;


    // ---------------- SCAN <n> ----------------
    if (isCommand(buf, "SCAN", &args))
    {
#if SIMULATION
        if (!parseNumber(args, n) || n < 0 || n > SIM_UNKNOWN_FINGER)
        {
            Serial.println("[M2-SIM] Usage: SCAN <0-99>  (0 = no finger, 99 = unknown)");
            return true;
        }

        fpSimPlaceFinger((int16_t)n);

        if (n == 0) Serial.println("[M2-SIM] No finger.");
        else
        {
            Serial.print("[M2-SIM] Finger ");
            Serial.print((int)n);
            Serial.println(" placed.");
        }
#else
        Serial.println("[M2] SCAN only works in the mock build (SIMULATION 1).");
#endif
        return true;
    }


    // ---------------- FP ... ----------------
    if (!isCommand(buf, "FP", &args)) return false;

    while (*args == ' ') args++;

    const char* sub = nullptr;

    if (isCommand(args, "ENROLL", &sub))
    {
        if (!parseNumber(sub, n) || !validSlot(n)) { printSlotUsage("ENROLL"); return true; }

        if (!fpEnroll((uint16_t)n))
            Serial.println("[M2] Cannot start enrollment (sensor not ready or busy).");
        return true;
    }

    if (isCommand(args, "DELETE", &sub))
    {
        if (!parseNumber(sub, n) || !validSlot(n)) { printSlotUsage("DELETE"); return true; }

        Serial.print("[M2] Delete slot ");
        Serial.print((int)n);
        Serial.println(fpDelete((uint16_t)n) ? ": OK" : ": FAILED");
        return true;
    }

    if (isCommand(args, "COUNT", &sub))
    {
        Serial.print("[M2] Templates stored: ");
        Serial.println((int)fpCount());
        return true;
    }

    if (isCommand(args, "CANCEL", &sub))
    {
        fpEnrollCancel();
        return true;
    }

    if (isCommand(args, "TEST", &sub))
    {
#if SIMULATION
        fpSelfTest();
#else
        Serial.println("[M2] FP TEST runs in the mock build only (SIMULATION 1).");
#endif
        return true;
    }

    Serial.println("[M2] Commands: FP ENROLL <n> | FP DELETE <n> | FP COUNT | FP CANCEL | FP TEST");
    return true;
}


// ======================================================
// SELF-TEST  (mock build)
// ======================================================
#if SIMULATION

static int stPassed = 0;
static int stFailed = 0;


static void stCheck(bool ok, const char* name)
{
    if (ok) stPassed++; else stFailed++;

    Serial.print(ok ? "  PASS  " : "  FAIL  ");
    Serial.println(name);
}


static void quietCallback(FpEnrollStep, uint16_t) {}


// Runs a full 2-capture enrollment with finger f
static bool stEnroll(uint16_t slot, int16_t f)
{
    if (!fpEnroll(slot)) return false;

    for (int i = 0; i < 10 && fpEnrollActive(); i++)
    {
        if (enrollStep == FpEnrollStep::PLACE_FIRST ||
            enrollStep == FpEnrollStep::PLACE_SECOND)
        {
            fpSimPlaceFinger(f);
        }

        fpUpdate();
    }

    return enrollStep == FpEnrollStep::DONE;
}


bool fpSelfTest()
{
    if (fpEnrollActive())
    {
        Serial.println("[M2] Self-test skipped: enrollment running.");
        return false;
    }

    Serial.println();
    Serial.println("====== M2 SELF-TEST (mock) ======");

    // Save the user's mock database and settings
    static int16_t savedDb[MAX_STUDENTS + 1];
    memcpy(savedDb, simDb, sizeof(simDb));

    FpEnrollCallback savedCb = enrollCb;
    enrollCb = quietCallback;

    stPassed = 0;
    stFailed = 0;

    simConnected = true;
    fpReady      = true;
    memset(simDb, 0, sizeof(simDb));


    // 1) Enroll then identify slots 1..MAX_STUDENTS (finger = slot + 1000, so finger 99 stays 'unknown')
    int enrolled = 0, identified = 0;

    for (uint16_t s = 1; s <= MAX_STUDENTS; s++)
    {
        if (stEnroll(s, (int16_t)(s + 1000))) enrolled++;
    }

    for (uint16_t s = 1; s <= MAX_STUDENTS; s++)
    {
        fpSimPlaceFinger((int16_t)(s + 1000));
        if (fpIdentify() == s) identified++;
    }

    Serial.print("  enrolled ");   Serial.print(enrolled);
    Serial.print(", identified "); Serial.print(identified);
    Serial.print(" / ");           Serial.println((int)MAX_STUDENTS);

    stCheck(enrolled == MAX_STUDENTS && identified == MAX_STUDENTS &&
            fpCount() == MAX_STUDENTS,
            "1 enroll + identify all slots");


    // 2) Unknown finger
    fpSimPlaceFinger(SIM_UNKNOWN_FINGER);
    stCheck(fpIdentify() == FP_UNKNOWN, "2 unknown finger -> -1");


    // 3) No finger returns fast
    drvResetPending();
    uint32_t t0 = millis();
    int16_t r = fpIdentify();
    uint32_t dt = millis() - t0;
    stCheck(r == FP_NO_FINGER && dt < 50, "3 no finger -> 0 in < 50 ms");


    // 4) Delete then identify gives -1
    bool del = fpDelete(7);
    fpSimPlaceFinger(1007);
    stCheck(del && fpIdentify() == FP_UNKNOWN && !fpIsEnrolled(7) &&
            fpCount() == MAX_STUDENTS - 1,
            "4 delete slot 7 -> identify -1");


    // 5) Init failure returns false in < 3 s
    fpSimSetSensorConnected(false);
    t0 = millis();
    bool initOk = fpInit();
    dt = millis() - t0;
    stCheck(!initOk && dt < 3000 && fpIdentify() == FP_ERROR,
            "5 init failure -> false in < 3 s");

    fpSimSetSensorConnected(true);
    fpInit();


    // 6) Re-enrolling a slot overwrites it
    int16_t before = fpCount();
    bool reOk = stEnroll(3, 1004);       // slot 3 now holds finger 1004

    fpSimPlaceFinger(1003);
    int16_t old = fpIdentify();          // old finger 1003

    fpSimPlaceFinger(1004);
    int16_t now = fpIdentify();          // finger 1004 -> slot 3 (lowest)

    stCheck(reOk && old == FP_UNKNOWN && now == 3 && fpCount() == before,
            "6 re-enroll slot 3 overwrites");


    // Restore
    memcpy(simDb, savedDb, sizeof(simDb));
    enrollCb   = savedCb;
    enrollStep = FpEnrollStep::NONE;
    drvResetPending();

    Serial.print("====== RESULT: ");
    Serial.print(stPassed);
    Serial.print(" passed, ");
    Serial.print(stFailed);
    Serial.println(" failed ======");

    return stFailed == 0;
}

#endif  // SIMULATION