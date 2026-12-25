// ======================================================
// M4 - ATTENDANCE LOGIC
// ======================================================

#include "attendance.h"
#include "rtc.h"
#include "admin.h"
#include "fingerprint.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>


// ======================================================
// BUILT-IN RAM STORE  (until M5 plugs in)
// ======================================================

// v5: 999 students x 12 bytes; only used before M5 storage plugs in, so it is
// taken from the heap on first use instead of being reserved all the time
static AttStudentState* ramStates = nullptr;
static bool ramReady()
{
    if (!ramStates) ramStates = (AttStudentState*)calloc(MAX_STUDENTS + 1, sizeof(AttStudentState));
    return ramStates != nullptr;
}
static AttendanceEvent ramLog[ATT_RAM_LOG_MAX];
static uint16_t        ramLogHead  = 0;   // next write position
static uint16_t        ramLogCount = 0;


static bool ramLoad(AttStudentState* states, uint16_t maxSlot)
{
    if (!ramReady()) return false;
    for (uint16_t s = 0; s <= maxSlot; s++) states[s] = ramStates[s];
    return true;
}


static bool ramSave(uint16_t slot, const AttStudentState& st)
{
    if (!ramReady()) return false;
    ramStates[slot] = st;
    return true;
}


static AttStoreResult ramAppend(const AttendanceEvent& ev)
{
    // Ring buffer: keeps the newest 64 events
    ramLog[ramLogHead] = ev;
    ramLogHead = (uint16_t)((ramLogHead + 1) % ATT_RAM_LOG_MAX);

    if (ramLogCount < ATT_RAM_LOG_MAX) ramLogCount++;

    return AttStoreResult::OK;
}


static const AttStorage ramStorage = { ramLoad, ramSave, ramAppend };


uint16_t attRamLogCount()
{
    return ramLogCount;
}


const AttendanceEvent* attRamLogGet(uint16_t i)
{
    if (i >= ramLogCount) return nullptr;

    uint16_t oldest = (uint16_t)((ramLogHead + ATT_RAM_LOG_MAX - ramLogCount) % ATT_RAM_LOG_MAX);

    return &ramLog[(oldest + i) % ATT_RAM_LOG_MAX];
}


void attRamLogClear()
{
    ramLogHead  = 0;
    ramLogCount = 0;
}


// ======================================================
// STATE
// ======================================================

static const AttStorage* store      = &ramStorage;
static AttStudentState* states = nullptr;                // v6: heap (12 KB), taken at the start of setup()
bool attMemOk() { if (!states) states = (AttStudentState*)calloc(MAX_STUDENTS + 1, sizeof(AttStudentState)); return states != nullptr; }
// v6.5: storage keeps its copy in this same list (12 KB less memory), so a state is saved BEFORE it is put here
AttStudentState* attStatesArray() { return states; }
static bool              loaded     = false;
static uint32_t          windowMs   = DUPLICATE_WINDOW_MS;
static bool              quiet      = false;


static bool validSlot(int32_t slot)
{
    return slot >= 1 && slot <= MAX_STUDENTS;
}


// Local calendar day number (days since 1970 in local time)
static uint32_t localDay(uint32_t utcEpoch)
{
    int64_t local = (int64_t)utcEpoch + (int64_t)TIMEZONE_OFFSET_HOURS * 3600;

    return (uint32_t)(local / 86400);
}


static void clearStates()
{
    for (uint16_t s = 0; s <= MAX_STUDENTS; s++) states[s] = AttStudentState();
}


// ======================================================
// SETTINGS / HELPERS
// ======================================================

void attSetStorage(const AttStorage* ops)
{
    store  = (ops != nullptr) ? ops : &ramStorage;
    loaded = false;
}


void attSetDuplicateWindow(uint32_t ms)
{
    windowMs = ms;
}


uint32_t attGetDuplicateWindow()
{
    return windowMs;
}


const char* attStatusText(AttendanceStatus status)
{
    switch (status)
    {
        case AttendanceStatus::ATT_IN:           return "IN";
        case AttendanceStatus::ATT_OUT:          return "OUT";
        case AttendanceStatus::ATT_DUPLICATE:    return "DUPLICATE";
        case AttendanceStatus::ATT_UNKNOWN:      return "UNKNOWN";
        case AttendanceStatus::ATT_STORAGE_FULL: return "STORAGE FULL";
        case AttendanceStatus::ATT_ERROR:        return "ERROR";
    }

    return "?";
}


void attMakeEventId(uint32_t utcEpoch, uint16_t slot, char* buf, size_t len)
{
    snprintf(buf, len, "E%lu-%u", (unsigned long)utcEpoch, (unsigned)slot);
}


bool attInit()
{
    // v6.5: no clearing first - with storage the list IS storage's copy; a failed load clears below
    bool ok = (store->loadStates != nullptr) && store->loadStates(states, MAX_STUDENTS);

    if (!ok) clearStates();

    loaded = true;

    if (!quiet)
    {
        Serial.print("[M4] Attendance ready (");
        Serial.print(store == &ramStorage ? "RAM store" : "M5 storage");
        Serial.println(ok ? ")" : ") - WARNING: could not load saved state");
    }

    return ok;
}


const AttStudentState* attGetState(uint16_t slot)
{
    if (!validSlot(slot)) return nullptr;
    if (!loaded) attInit();

    return &states[slot];
}


void attResetSlot(uint16_t slot)
{
    if (!validSlot(slot)) return;
    if (!loaded) attInit();

    AttStudentState blank;

    if (store->saveState) store->saveState(slot, blank);   // v6.5: save first, then set

    states[slot] = blank;
}


// ======================================================
// CORE LOGIC
// ======================================================

AttendanceStatus attProcessAt(int16_t slot, uint32_t utcEpoch, AttendanceEvent& event)
{
    event          = AttendanceEvent();
    event.epoch    = utcEpoch;
    event.slot     = validSlot(slot) ? (uint16_t)slot : 0;
    event.synced   = false;

    if (slot == FP_ERROR)
    {
        event.status = AttendanceStatus::ATT_ERROR;
        return event.status;
    }

    if (!validSlot(slot))
    {
        event.status = AttendanceStatus::ATT_UNKNOWN;
        return event.status;
    }

    if (!loaded) attInit();

    const AttStudentState& old = states[slot];
    const uint32_t windowSec   = windowMs / 1000;

    // 1) Accidental double scan? (measured from the last ACCEPTED scan)
    if (old.valid && utcEpoch >= old.lastEpoch && (utcEpoch - old.lastEpoch) < windowSec)
    {
        event.status = AttendanceStatus::ATT_DUPLICATE;
        return event.status;
    }

    // 2) IN or OUT (a new local date starts with IN)
    uint32_t today      = localDay(utcEpoch);
    bool     firstToday = !old.valid || old.day != today;

    AttendanceStatus status = (firstToday || !old.inside)
                            ? AttendanceStatus::ATT_IN
                            : AttendanceStatus::ATT_OUT;

    char id[20];
    attMakeEventId(utcEpoch, (uint16_t)slot, id, sizeof(id));

    event.eventId = id;
    event.status  = status;

    // 3) Write Raw_Log first; only then change the state
    AttStoreResult r = store->appendEvent ? store->appendEvent(event) : AttStoreResult::ERROR;

    if (r == AttStoreResult::FULL)
    {
        event.status = AttendanceStatus::ATT_STORAGE_FULL;
        return event.status;
    }

    if (r != AttStoreResult::OK)
    {
        event.status = AttendanceStatus::ATT_ERROR;
        return event.status;
    }

    AttStudentState now;
    now.valid     = true;
    now.inside    = (status == AttendanceStatus::ATT_IN);
    now.lastEpoch = utcEpoch;
    now.day       = today;

    bool saved = store->saveState && store->saveState((uint16_t)slot, now);   // v6.5: save first, then set

    states[slot] = now;

    if (!saved && !quiet)
    {
        Serial.println("[M4] WARNING: event logged but student state not saved");
    }

    return status;
}


AttendanceStatus attProcess(const ScanResult& scan, AttendanceEvent& event)
{
    AttendanceStatus st;
    const char*      why = nullptr;

    if (scan.slot == FP_ERROR)
    {
        st  = attProcessAt(FP_ERROR, rtcNow(), event);
        why = "sensor error";
    }
    else if (!scan.known || adminGetStudent((uint16_t)scan.slot) == nullptr)
    {
        st  = attProcessAt(FP_UNKNOWN, rtcNow(), event);
        why = scan.known ? "fingerprint has no student record (use ENROLL)" : nullptr;
    }
    else if (!rtcTimeValid())
    {
        attProcessAt(FP_ERROR, rtcNow(), event);
        event.slot = (uint16_t)scan.slot;
        st  = event.status;
        why = "clock not set - use SETTIME";
    }
    else
    {
        st = attProcessAt(scan.slot, rtcNow(), event);
    }

    // One log line per scan
    char when[RTC_TIME_LEN];
    rtcFormatTime(event.epoch, when, sizeof(when));

    const StudentRecord* who = adminGetStudent(event.slot);

    Serial.print("[M4] ");
    Serial.print(attStatusText(st));

    if (event.slot != 0)
    {
        Serial.print("  slot ");
        Serial.print((int)event.slot);

        if (who != nullptr)
        {
            Serial.print("  ");
            Serial.print(who->name.c_str());
        }
    }

    Serial.print("  ");
    Serial.print(when);

    if (event.eventId.length() > 0)
    {
        Serial.print("  ");
        Serial.print(event.eventId.c_str());
    }

    if (why != nullptr)
    {
        Serial.print("  (");
        Serial.print(why);
        Serial.print(")");
    }

    Serial.println();

    return st;
}


// ======================================================
// SERIAL COMMANDS
// ======================================================

static void cmdLog()
{
    if (store != &ramStorage)
    {
        Serial.println("[M4] Raw_Log is kept by M5 storage");
        return;
    }

    Serial.print("[M4] RAM Raw_Log: ");
    Serial.print((int)ramLogCount);
    Serial.println(" event(s) (newest 64 kept)");

    char when[RTC_DATETIME_LEN];

    for (uint16_t i = 0; i < ramLogCount; i++)
    {
        const AttendanceEvent* e = attRamLogGet(i);
        rtcFormat(e->epoch, when, sizeof(when));

        Serial.print("  ");
        Serial.print(when);
        Serial.print("  ");
        Serial.print(attStatusText(e->status));
        Serial.print("  slot ");
        Serial.print((int)e->slot);
        Serial.print("  ");
        Serial.println(e->eventId.c_str());
    }
}


static void cmdState()
{
    if (!loaded) attInit();

    uint32_t today = localDay(rtcNow());
    int      in    = 0;

    Serial.println("[M4] Students IN now:");

    for (uint16_t s = 1; s <= MAX_STUDENTS; s++)
    {
        const AttStudentState& st = states[s];

        if (st.valid && st.inside && st.day == today)
        {
            const StudentRecord* who = adminGetStudent(s);

            Serial.print("  slot ");
            Serial.print((int)s);
            Serial.print("  ");
            Serial.println(who ? who->name.c_str() : "(no record)");
            in++;
        }
    }

    Serial.print("[M4] ");
    Serial.print(in);
    Serial.println(" IN");
}


bool attHandleCommand(const char* line)
{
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

    if (strncmp(buf, "ATT", 3) != 0 || (buf[3] != '\0' && buf[3] != ' ')) return false;

    const char* arg = buf + 3;
    while (*arg == ' ') arg++;

    if      (strcmp(arg, "TEST")  == 0) attSelfTest();
    else if (strcmp(arg, "LOG")   == 0) cmdLog();
    else if (strcmp(arg, "STATE") == 0) cmdState();
    else Serial.println("[M4] Commands: ATT TEST | ATT LOG | ATT STATE");

    return true;
}


// ======================================================
// SELF-TEST: 30 TABLE-DRIVEN CASES
// ======================================================

static AttStudentState* testStates = nullptr;      // heap, only while the self-test runs
static uint16_t        testLogCount = 0;
static bool            testFull     = false;
static AttendanceEvent testLastEvent;


static bool testLoad(AttStudentState* st, uint16_t maxSlot)
{
    for (uint16_t s = 0; s <= maxSlot; s++) st[s] = testStates[s];
    return true;
}


static bool testSave(uint16_t slot, const AttStudentState& st)
{
    testStates[slot] = st;
    return true;
}


static AttStoreResult testAppend(const AttendanceEvent& ev)
{
    if (testFull) return AttStoreResult::FULL;

    testLastEvent = ev;
    testLogCount++;
    return AttStoreResult::OK;
}


static const AttStorage testStorage = { testLoad, testSave, testAppend };


enum TestAction : uint8_t { T_NONE, T_REBOOT, T_FULL };

struct AttCase
{
    const char*      name;
    TestAction       action;
    int16_t          slot;
    const char*      at;        // local time, or nullptr = previous + advance
    int32_t          advance;   // seconds
    AttendanceStatus expect;
};


typedef AttendanceStatus S;

static const AttCase cases[30] =
{
    //  name                                      action    slot  at                     adv  expect
    { "first scan = IN",                          T_NONE,    1, "2026-12-03 08:00:00",   0, S::ATT_IN },
    { "second scan = OUT",                        T_NONE,    1, nullptr,                11, S::ATT_OUT },
    { "re-entry = IN",                            T_NONE,    1, nullptr,                11, S::ATT_IN },
    { "leave again = OUT",                        T_NONE,    1, nullptr,                11, S::ATT_OUT },
    { "rapid scan 1/3 = IN",                      T_NONE,    2, nullptr,                20, S::ATT_IN },
    { "rapid scan 2/3 = DUPLICATE",               T_NONE,    2, nullptr,                 1, S::ATT_DUPLICATE },
    { "rapid scan 3/3 = DUPLICATE",               T_NONE,    2, nullptr,                 1, S::ATT_DUPLICATE },
    { "9 s after accepted scan = DUPLICATE",      T_NONE,    2, nullptr,                 7, S::ATT_DUPLICATE },
    { "11 s after accepted scan = OUT",           T_NONE,    2, nullptr,                 2, S::ATT_OUT },
    { "slot 3 first scan = IN",                   T_NONE,    3, nullptr,                30, S::ATT_IN },
    { "exactly 10 s = not a duplicate (OUT)",     T_NONE,    3, nullptr,                10, S::ATT_OUT },
    { "slot 20 first scan = IN",                  T_NONE,   20, nullptr,                 5, S::ATT_IN },
    { "slot 20 after 9 s = DUPLICATE",            T_NONE,   20, nullptr,                 9, S::ATT_DUPLICATE },
    { "slot 20 after 11 s = OUT",                 T_NONE,   20, nullptr,                 2, S::ATT_OUT },
    { "other student same second = IN",           T_NONE,    4, nullptr,                 0, S::ATT_IN },
    { "unknown finger (-1) = UNKNOWN",            T_NONE,   -1, nullptr,                 1, S::ATT_UNKNOWN },
    { "slot 0 = UNKNOWN",                         T_NONE,    0, nullptr,                 1, S::ATT_UNKNOWN },
    { "slot 1000 (past 999) = UNKNOWN",           T_NONE, 1000, nullptr,                 1, S::ATT_UNKNOWN },
    { "sensor error (-2) = ERROR",                T_NONE,   -2, nullptr,                 1, S::ATT_ERROR },
    { "slot 5 before reboot = IN",                T_NONE,    5, nullptr,                 5, S::ATT_IN },
    { "reboot, slot 5 = OUT (state restored)",    T_REBOOT,  5, nullptr,                11, S::ATT_OUT },
    { "slot 6 = IN",                              T_NONE,    6, nullptr,                 5, S::ATT_IN },
    { "reboot, slot 6 after 3 s = DUPLICATE",     T_REBOOT,  6, nullptr,                 3, S::ATT_DUPLICATE },
    { "storage full = STORAGE_FULL",              T_FULL,    7, nullptr,                20, S::ATT_STORAGE_FULL },
    { "after full, slot 7 = IN (not duplicate)",  T_NONE,    7, nullptr,                 1, S::ATT_IN },
    { "slot 8 at 23:59:50 = IN",                  T_NONE,    8, "2026-12-03 23:59:50",   0, S::ATT_IN },
    { "slot 8 at 00:00:01 next day = IN",         T_NONE,    8, nullptr,                11, S::ATT_IN },
    { "new day: slot 4 (was IN) = IN",            T_NONE,    4, "2026-12-04 08:00:00",   0, S::ATT_IN },
    { "new day: slot 4 second scan = OUT",        T_NONE,    4, nullptr,                11, S::ATT_OUT },
    { "new day: duplicate still caught",          T_NONE,    4, nullptr,                 2, S::ATT_DUPLICATE },
};


bool attSelfTest()
{
    Serial.println();
    Serial.println("====== M4 SELF-TEST (30 cases) ======");

    // ---- switch to test storage ----
    const AttStorage* savedStore  = store;
    uint32_t          savedWindow = windowMs;
    bool              savedQuiet  = quiet;

    testStates = (AttStudentState*)calloc(MAX_STUDENTS + 1, sizeof(AttStudentState));
    if (!testStates) { Serial.println("[M4] Self-test: not enough memory"); return false; }
    testLogCount = 0;
    testFull     = false;

    quiet    = true;
    windowMs = 10000;
    store    = &testStorage;
    attInit();

    int      passed = 0, failed = 0;
    uint32_t t      = 0;
    char     line[100];
    char     wantId[20];

    for (uint8_t i = 0; i < 30; i++)
    {
        const AttCase& c = cases[i];

        if (c.at != nullptr) rtcParse(c.at, t);
        t += (uint32_t)c.advance;

        if (c.action == T_REBOOT) attInit();      // reload from storage
        testFull = (c.action == T_FULL);

        uint16_t        logBefore = testLogCount;
        AttendanceEvent ev;
        S               got = attProcessAt(c.slot, t, ev);

        bool accepted = (c.expect == S::ATT_IN || c.expect == S::ATT_OUT);
        bool ok       = (got == c.expect);

        if (accepted)
        {
            attMakeEventId(t, (uint16_t)c.slot, wantId, sizeof(wantId));

            ok = ok && testLogCount == logBefore + 1 &&
                 ev.eventId == wantId && testLastEvent.eventId == wantId &&
                 ev.epoch == t && ev.slot == (uint16_t)c.slot && !ev.synced;
        }
        else
        {
            ok = ok && testLogCount == logBefore;   // nothing logged
        }

        if (ok) passed++; else failed++;

        snprintf(line, sizeof(line), "  %s  %2u  %-42s got %s",
                 ok ? "PASS" : "FAIL", (unsigned)(i + 1), c.name, attStatusText(got));
        Serial.println(line);
    }

    testFull = false;
    free(testStates);
    testStates = nullptr;

    // ---- restore real state ----
    store    = savedStore;
    windowMs = savedWindow;
    attInit();
    quiet    = savedQuiet;

    Serial.print("====== RESULT: ");
    Serial.print(passed);
    Serial.print(" passed, ");
    Serial.print(failed);
    Serial.println(" failed ======");

    return failed == 0;
}
