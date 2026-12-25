// ======================================================
// M3 - ADMIN CONSOLE
// ======================================================

#include "admin.h"
#include "storage.h"
#include "storage_debug.h"
#include "rtc.h"
#include "fingerprint.h"
#include "attendance.h"     // M4 LINK
#include "sync.h"           // M6 LINK
#include "ui.h"             // M7 LINK
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <string.h>


// ======================================================
// STATE
// ======================================================

static SystemHealth*  health        = nullptr;

// students[slot], slot 1..MAX_STUDENTS (index 0 unused)
// v6: 999 students = 56 KB. Fixed (static) memory on the ESP32 is too small for that (the linker said
// "dram0_0_seg overflowed"), so the list is taken from the heap once, at the start of setup() - NOT in a
// global initializer: before setup() part of the RAM still holds the start-up stacks and is not free yet.
// In 4 blocks of 250 (14 KB each), so it does not need one big free block; students[s] works as before.
struct StudentList
{
    static const uint16_t PART = 250;
    StudentRecord* part[(MAX_STUDENTS + PART) / PART] = { nullptr };
    StudentRecord& operator[](uint16_t s) { return part[s / PART][s % PART]; }
    bool alloc()
    {
        for (uint16_t k = 0; k < sizeof(part) / sizeof(part[0]); k++)
            if (!part[k] && !(part[k] = (StudentRecord*)calloc(PART, sizeof(StudentRecord)))) return false;
        return true;
    }
};
static StudentList students;
bool adminMemOk() { return students.alloc(); }

// ENROLL waiting for the fingerprint to finish
static StudentRecord  pending;
static bool           pendingActive = false;

// ENROLL ALL: walks through every student that has no fingerprint yet
static const uint32_t ENROLL_ALL_GAP_MS = 3000;     // "Next: <name>" on the LCD between two students
static bool           batchActive   = false;
static uint16_t        batchSlot     = 0;          // slot of the last student started
static uint16_t        batchOk       = 0;
static uint16_t        batchSkipped  = 0;
static char           batchSkipList[64];         // "7 12 15"
static char           batchGroup[ADMIN_GROUP_MAX + 1] = "";   // v5: ENROLL ALL <group> ("" = every group)
static uint32_t       batchNextMs   = 0;
static uint16_t        batchShownFor = 0;          // slot whose "Next" screen is showing
static bool           batchWaiting  = false;      // gap before the next student
// v6.7: ENROLL 474 476 488 - a list of slots instead of a group
static const uint8_t  BATCH_LIST_MAX = 40;
static uint16_t       batchList[BATCH_LIST_MAX];
static uint8_t        batchListN    = 0;           // 0 = ENROLL ALL (group mode)
static uint8_t        batchListPos  = 0;           // next list entry to look at

// Serial line reader
static char           lineBuf[ADMIN_LINE_MAX + 1];
static uint8_t        lineLen       = 0;
static bool           lineOverflow  = false;

// Self-test silences normal output
static bool           quiet         = false;


// ======================================================
// SMALL HELPERS
// ======================================================

static void say(const char* text)
{
    if (!quiet) Serial.println(text);
}


static bool validSlot(long slot)
{
    return slot >= 1 && slot <= MAX_STUDENTS;
}


// Whole number with nothing else in it
static bool parseNumber(const char* s, long& out)
{
    if (s == nullptr || *s == '\0') return false;

    for (const char* p = s; *p; p++)
    {
        if (*p < '0' || *p > '9') return false;
    }

    if (strlen(s) > 6) return false;   // avoids overflow

    out = strtol(s, nullptr, 10);
    return true;
}


static const char* skipSpaces(const char* p)
{
    while (*p == ' ') p++;
    return p;
}


// Copies the next word. Returns its length, 0 if none,
// -1 if it does not fit in out.
static int nextToken(const char*& p, char* out, size_t outSize)
{
    p = skipSpaces(p);

    size_t n = 0;

    while (*p && *p != ' ')
    {
        if (n + 1 >= outSize) return -1;
        out[n++] = *p++;
    }

    out[n] = '\0';
    return (int)n;
}


static bool validGroup(const char* g)
{
    size_t n = strlen(g);

    if (n < 1 || n > ADMIN_GROUP_MAX) return false;

    for (const char* p = g; *p; p++)
    {
        char c = *p;
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) return false;
    }

    return true;
}


static bool validName(const char* name)
{
    size_t n = strlen(name);

    if (n < 1 || n > ADMIN_NAME_MAX) return false;

    for (const char* p = name; *p; p++)
    {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == 0x7F || c == ',' || c == '"') return false;
    }

    return true;
}


static const char* moduleText(ModuleState s)
{
    switch (s)
    {
        case ModuleState::OK:              return "OK";
        case ModuleState::FAILED:          return "FAILED";
        case ModuleState::NOT_INITIALIZED: return "--";
    }

    return "?";
}


// ======================================================
// STUDENT TABLE
// ======================================================

const StudentRecord* adminGetStudent(uint16_t slot)
{
    if (!validSlot(slot) || !students[slot].active) return nullptr;

    return &students[slot];
}


uint16_t adminStudentCount()
{
    uint16_t n = 0;

    for (uint16_t s = 1; s <= MAX_STUDENTS; s++)
    {
        if (students[s].active) n++;
    }

    return n;
}


void adminClearStudent(uint16_t slot)
{
    if (validSlot(slot)) students[slot] = StudentRecord();
}


bool adminPutStudent(const StudentRecord& rec)
{
    if (!validSlot(rec.slot) || rec.uid == 0 || rec.uid > ADMIN_UID_MAX) return false;
    if (!validGroup(rec.group.c_str()) || !validName(rec.name.c_str())) return false;

    students[rec.slot] = rec;
    students[rec.slot].active = true;
    return true;
}


bool adminBusy()
{
    return pendingActive || batchActive;
}


// Saves the student once M2 reports DONE
static bool lastEnrollOk = false;

static void checkEnrollment()
{
    if (!pendingActive || fpEnrollActive()) return;

    pendingActive = false;
    lastEnrollOk  = false;

    char line[96];

    if (fpEnrollStep() == FpEnrollStep::DONE)
    {
        if (!quiet) {
            if (!storeSaveStudent(pending)) {
                say("[M5] Roster save failed; enrollment needs repair");
                return;
            }
            attResetSlot(pending.slot);
        }
        students[pending.slot] = pending;
        lastEnrollOk = true;

        snprintf(line, sizeof(line), "[M3] Student saved: slot %u, UID %09lu, %s, %s",
                 (unsigned)pending.slot, (unsigned long)pending.uid,
                 pending.group.c_str(), pending.name.c_str());
    }
    else
    {
        snprintf(line, sizeof(line), "[M3] Enrollment of slot %u failed - student NOT saved",
                 (unsigned)pending.slot);
    }

    say(line);

    if (!lastEnrollOk && students[pending.slot].active)
        say("     the student stays in the list without a new fingerprint: ENROLL <slot> or ENROLL ALL to try again");
}


// ======================================================
// COMMANDS
// ======================================================

static void cmdHelp()
{
    say("[M3] ===== ADMIN COMMANDS =====");
    say("  HELP                               this list");
    say("  ENROLL <slot> <uid> <group> <name> enroll a student (slot 1-999)");
    say("  ENROLL <slot>                      enroll the student the Sheet put in that slot");
    say("  ENROLL ALL [group] | ENROLL STOP   every student (of one group) without a fingerprint, one after another");
    say("  ENROLL <slot> <slot> ...           only these students, one after another (e.g. ENROLL 474 476 488)");
    say("  DELETE <slot>                      remove a student + fingerprint");
    say("  LIST [group]                       show the students (of one group); Finger = fingerprint saved");
    say("  GROUPS                             each group: students, how many still need a fingerprint");
    say("  SETTIME YYYY-MM-DD HH:MM:SS        set the clock (local time)");
    say("  STATUS                             system health");
    say("  SYNC                               set the clock from NTP (Wi-Fi)");
    say("  TIME                               show the current time");
    say("  ATT TEST | ATT LOG | ATT STATE     attendance (M4)");   // M4 LINK
    say("  STORE STATUS | STORE LOG | STORE TEST | STORE FORMAT");
    say("  WIFI STATUS | SCAN | HELLO | NOW | PULL | OFF | ON | TEST");
    say("  Example: ENROLL 5 202310005 CS-3A Ahmed Ali   (UID = 9-digit college ID)");
#if SIMULATION
    say("  Mock: SCAN <n> | SCAN 99 | SCAN 0 | SELFTEST | FP TEST");
    say("  UI TEST | UI SHOW <1-9> | UI STATUS    (M7 screens)");
#endif
}


// Starts the fingerprint part for a student record (full form, short form, ENROLL ALL)
static bool startEnroll(const StudentRecord& rec)
{
    if (pendingActive || fpEnrollActive())
    {
        say("[M3] Busy: an enrollment is already running (FP CANCEL to stop it)");
        return false;
    }

    pending          = rec;
    pending.active   = true;
    pending.enrolled = true;

    if (!fpEnroll(rec.slot))
    {
        say("[M3] Fingerprint sensor not ready - student NOT saved");
        return false;
    }

    pendingActive = true;

    char line[96];
    snprintf(line, sizeof(line), "[M3] Enrolling slot %u (%s): follow the sensor prompts",
             (unsigned)rec.slot, rec.name.c_str());
    say(line);
    return true;
}


// ENROLL <slot>: the name, ID and group come from the Sheet (WIFI PULL)
static void enrollFromRoster(const char* tSlot)
{
    long slot = 0;

    if (!parseNumber(tSlot, slot) || !validSlot(slot))
    {
        say("[M3] Slot must be a number from 1 to 999");
        return;
    }

    char line[128];

    if (!students[slot].active)
    {
        snprintf(line, sizeof(line), "[M3] Slot %ld has no student yet: import the class list in the Sheet and type WIFI PULL,", slot);
        say(line);
        say("     or use ENROLL <slot> <9-digit ID> <group> <name>");
        return;
    }

    if (fpIsEnrolled((uint16_t)slot))
    {
        snprintf(line, sizeof(line), "[M3] Slot %ld (%s) already has a fingerprint - it will be replaced",
                 slot, students[slot].name.c_str());
        say(line);
    }

    startEnroll(students[slot]);
}


// v5: is the student in slot s in group g? (g empty = every group; A1 = a1)
static bool inGroup(uint16_t s, const char* g)
{
    return !g || !*g || strcasecmp(students[s].group.c_str(), g) == 0;
}


static uint16_t studentsWithoutFinger(const char* group = "")
{
    uint16_t n = 0;

    for (uint16_t s = 1; s <= MAX_STUDENTS; s++)
    {
        if (students[s].active && inGroup(s, group) && !fpIsEnrolled(s)) n++;
    }

    return n;
}


static uint16_t studentsInGroup(const char* group)
{
    uint16_t n = 0;
    for (uint16_t s = 1; s <= MAX_STUDENTS; s++) if (students[s].active && inGroup(s, group)) n++;
    return n;
}


static void batchFinish(bool stopped)
{
    batchActive  = false;
    batchWaiting = false;
    fpPauseScanning(false);                 // M2 LINK: attendance scans again

    char line[128];
    snprintf(line, sizeof(line), "[M3] %s %s: %u enrolled, %u skipped%s%s",
             batchListN ? "ENROLL list" : "ENROLL ALL", stopped ? "stopped" : "finished", (unsigned)batchOk, (unsigned)batchSkipped,
             batchSkipped ? " (slots " : "", batchSkipped ? batchSkipList : "");
    if (batchSkipped) strncat(line, ")", sizeof(line) - strlen(line) - 1);
    say(line);

    if (batchListN)                         // v6.7: list mode - name the slots still without a fingerprint
    {
        char rest[100] = "";
        uint16_t nLeft = 0;
        for (uint8_t i = 0; i < batchListN; i++)
        {
            uint16_t s = batchList[i];
            if (!students[s].active || fpIsEnrolled(s)) continue;
            char n[6]; snprintf(n, sizeof(n), " %u", (unsigned)s);
            strncat(rest, n, sizeof(rest) - strlen(rest) - 1); nLeft++;
        }
        if (nLeft) { snprintf(line, sizeof(line), "[M3] Still without a fingerprint: type ENROLL%s", rest); say(line); }
    }
    uint16_t left = batchListN ? 0 : studentsWithoutFinger(batchGroup);
    batchListN = 0;

    if (left > 0)
    {
        snprintf(line, sizeof(line), "[M3] %u student(s)%s%s still have no fingerprint: type ENROLL ALL%s%s again when they are here",
                 (unsigned)left, batchGroup[0] ? " of group " : "", batchGroup, batchGroup[0] ? " " : "", batchGroup);
        say(line);
    }

    char l2[24];
    snprintf(l2, sizeof(l2), "%u OK, %u skip", (unsigned)batchOk, (unsigned)batchSkipped);
    if (!quiet) uiShowNotice(stopped ? "ENROLL STOPPED" : "ENROLL DONE", l2, 3000);   // M7 LINK
}


static void cmdEnrollAll(const char* group)
{
    if (pendingActive || fpEnrollActive() || batchActive)
    {
        say("[M3] Busy: an enrollment is already running (ENROLL STOP to end it)");
        return;
    }

    if (!fpIsReady())
    {
        say("[M3] Fingerprint sensor not ready - ENROLL ALL not started");
        return;
    }

    if (adminStudentCount() == 0)
    {
        say("[M3] No students yet: import the class list in the Sheet, then type WIFI PULL");
        return;
    }

    if (*group && !validGroup(group))
    {
        say("[M3] ENROLL ALL <group>: the group is 1-15 letters/digits/-/_ (e.g. ENROLL ALL A1)");
        return;
    }

    if (*group && studentsInGroup(group) == 0)
    {
        char l[80];
        snprintf(l, sizeof(l), "[M3] No student is in group %s (GROUPS shows the groups)", group);
        say(l);
        return;
    }

    uint16_t todo = studentsWithoutFinger(group);

    if (todo == 0)
    {
        say(*group ? "[M3] ENROLL ALL: every student of that group already has a fingerprint (LIST <group> to check)"
                   : "[M3] ENROLL ALL: every student in the list already has a fingerprint (LIST to check)");
        return;
    }

    // keep the group as the Sheet spells it ("a1" typed -> "A1")
    const char* spelled = group;
    for (uint16_t s = 1; s <= MAX_STUDENTS && *group; s++)
        if (students[s].active && inGroup(s, group)) { spelled = students[s].group.c_str(); break; }
    strncpy(batchGroup, spelled, sizeof(batchGroup) - 1);
    batchGroup[sizeof(batchGroup) - 1] = '\0';

    batchActive      = true;
    batchWaiting     = false;
    batchSlot        = 0;
    batchOk          = 0;
    batchSkipped     = 0;
    batchSkipList[0] = '\0';
    batchNextMs      = millis();
    batchShownFor    = 0;
    fpPauseScanning(true);                  // M2 LINK: no attendance scans during the session

    char line[128];
    snprintf(line, sizeof(line), "[M3] ENROLL ALL%s%s: %u student(s) need a fingerprint. Call each student by the name on the screen.",
             batchGroup[0] ? " " : "", batchGroup, (unsigned)todo);
    say(line);
    say("[M3] FP CANCEL skips the current student, ENROLL STOP ends the session");
}


static void cmdEnrollStop()
{
    if (!batchActive)
    {
        say("[M3] ENROLL ALL is not running");
        return;
    }

    if (fpEnrollActive()) fpEnrollCancel();   // the current student is not saved
    pendingActive = false;
    batchFinish(true);
}


// Called every loop: starts the next student of ENROLL ALL
static void batchPoll()
{
    if (!batchActive || pendingActive || fpEnrollActive()) return;

    if (batchSlot != 0 && !batchWaiting)
    {
        // the student in batchSlot just finished (saved, failed, timed out or FP CANCEL)
        if (lastEnrollOk) batchOk++;
        else
        {
            batchSkipped++;
            char n[5];
            snprintf(n, sizeof(n), "%s%u", batchSkipList[0] ? " " : "", (unsigned)batchSlot);
            strncat(batchSkipList, n, sizeof(batchSkipList) - strlen(batchSkipList) - 1);
        }
        batchWaiting = true;
        batchNextMs  = millis() + ENROLL_ALL_GAP_MS;
    }

    // next student without a fingerprint
    uint16_t next = 0;
    uint8_t nextIdx = 0;
    if (batchListN)                         // v6.7: the slots in the order they were typed
    {
        for (uint8_t i = batchListPos; i < batchListN && next == 0; i++)
            if (students[batchList[i]].active && !fpIsEnrolled(batchList[i])) { next = batchList[i]; nextIdx = i; }
    }
    else
    for (uint16_t s = batchSlot + 1; s <= MAX_STUDENTS && next == 0; s++)
    {
        if (students[s].active && inGroup(s, batchGroup) && !fpIsEnrolled(s)) next = s;
    }

    if (next == 0) { batchFinish(false); return; }

    if (batchWaiting && batchSlot != 0)
    {
        if (batchShownFor != next && !quiet)
        {
            char l1[24];
            snprintf(l1, sizeof(l1), "NEXT: slot %u", (unsigned)next);
            uiShowNotice(l1, students[next].name.c_str(), ENROLL_ALL_GAP_MS);   // M7 LINK
            batchShownFor = next;
        }
        if ((int32_t)(millis() - batchNextMs) < 0) return;
    }

    batchWaiting = false;
    batchSlot    = next;
    if (batchListN) batchListPos = nextIdx + 1;   // v6.7: a skipped student is not asked again

    if (!startEnroll(students[next]))
    {
        batchFinish(true);                  // sensor lost: stop, nothing half-saved
    }
}


// v6.7: ENROLL <slot> <slot> ... - true if args is a list of 2+ slot numbers (then it is handled here)
static bool enrollListForm(const char* args)
{
    uint16_t list[BATCH_LIST_MAX];
    uint8_t  n = 0;
    char buf[200];                                       // "474, 476,488" works too
    strncpy(buf, args, sizeof(buf) - 1); buf[sizeof(buf) - 1] = '\0';
    for (char* q = buf; *q; q++) if (*q == ',') *q = ' ';
    const char* p = buf;
    char tok[12];
    int t;
    while ((t = nextToken(p, tok, sizeof(tok))) > 0)
    {
        long v = 0;
        if (strlen(tok) > 4 || !parseNumber(tok, v)) return false;      // not a slot (a college ID has 9 digits): the long form
        if (n >= BATCH_LIST_MAX) { say("[M3] ENROLL list: at most 40 slots at a time"); return true; }
        list[n++] = (uint16_t)v;
    }
    if (t < 0 || n < 2) return false;

    for (uint8_t i = 0; i < n; i++)
        if (!validSlot(list[i])) { say("[M3] ENROLL list: every slot must be a number from 1 to 999"); return true; }

    if (pendingActive || fpEnrollActive() || batchActive) { say("[M3] Busy: an enrollment is already running (ENROLL STOP to end it)"); return true; }
    if (!fpIsReady()) { say("[M3] Fingerprint sensor not ready - ENROLL not started"); return true; }

    // keep the order typed, drop repeats, report slots that cannot be enrolled
    uint8_t m = 0, todo = 0;
    char line[128];
    for (uint8_t i = 0; i < n; i++)
    {
        bool dup = false;
        for (uint8_t j = 0; j < m; j++) if (batchList[j] == list[i]) dup = true;
        if (dup) continue;
        if (!students[list[i]].active)
        {
            snprintf(line, sizeof(line), "[M3]   slot %u: no student in this slot (LIST <group> shows the slots) - skipped", (unsigned)list[i]);
            say(line); continue;
        }
        if (fpIsEnrolled(list[i]))
        {
            snprintf(line, sizeof(line), "[M3]   slot %u: %s already has a fingerprint - skipped", (unsigned)list[i], students[list[i]].name.c_str());
            say(line); continue;
        }
        batchList[m++] = list[i]; todo++;
    }
    if (todo == 0) { say("[M3] ENROLL list: nobody to enroll"); return true; }

    batchListN       = m;
    batchListPos     = 0;
    batchGroup[0]    = '\0';
    batchActive      = true;
    batchWaiting     = false;
    batchSlot        = 0;
    batchOk          = 0;
    batchSkipped     = 0;
    batchSkipList[0] = '\0';
    batchNextMs      = millis();
    batchShownFor    = 0;
    fpPauseScanning(true);                  // M2 LINK: no attendance scans during the session

    snprintf(line, sizeof(line), "[M3] ENROLL list: %u student(s), in this order:", (unsigned)todo);
    say(line);
    for (uint8_t i = 0; i < m; i++)
    {
        snprintf(line, sizeof(line), "[M3]   %u. slot %u  %s", (unsigned)(i + 1), (unsigned)batchList[i], students[batchList[i]].name.c_str());
        say(line);
    }
    say("[M3] FP CANCEL skips the current student, ENROLL STOP ends the session");
    return true;
}


static void cmdEnroll(const char* args)
{
    static const char* usage = "[M3] Usage: ENROLL <slot 1-999> <9-digit college ID> <group> <name>";

    char tSlot[8], tUid[12], tGroup[ADMIN_GROUP_MAX + 1];
    const char* p = args;

    int a = nextToken(p, tSlot, sizeof(tSlot));

    if (a > 0 && strcasecmp(tSlot, "ALL") == 0)
    {
        char g[ADMIN_GROUP_MAX + 2];
        int gn = nextToken(p, g, sizeof(g));
        if (gn < 0 || *skipSpaces(p) != '\0') { say("[M3] Usage: ENROLL ALL  or  ENROLL ALL <group>"); return; }
        cmdEnrollAll(gn > 0 ? g : "");
        return;
    }
    if (a > 0 && strcmp(tSlot, "STOP") == 0 && *skipSpaces(p) == '\0') { cmdEnrollStop(); return; }

    // short form: ENROLL <slot>  -> the student the Sheet put in that slot
    if (a > 0 && *skipSpaces(p) == '\0') { enrollFromRoster(tSlot); return; }

    // v6.7 list form: ENROLL 474 476 488 (only slot numbers 1-999; a 9-digit college ID makes it the long form)
    if (a > 0 && enrollListForm(args)) return;

    int b = (a > 0) ? nextToken(p, tUid, sizeof(tUid)) : 0;
    int c = (b > 0) ? nextToken(p, tGroup, sizeof(tGroup)) : 0;

    const char* name = skipSpaces(p);

    if (a <= 0 || b <= 0 || c <= 0 || *name == '\0')
    {
        if (c < 0) say("[M3] Group is too long (max 15 characters)");
        else       say(usage);
        return;
    }

    long slot = 0, uid = 0;

    if (!parseNumber(tSlot, slot) || !validSlot(slot))
    {
        say("[M3] Slot must be a number from 1 to 999");
        return;
    }

    // College ID: exactly 9 digits, not all zeros
    bool uidOk = strlen(tUid) == ADMIN_UID_DIGITS;

    for (const char* q = tUid; uidOk && *q; q++)
    {
        if (*q < '0' || *q > '9') uidOk = false;
    }

    if (uidOk) uid = strtol(tUid, nullptr, 10);

    if (!uidOk || uid < 1)
    {
        say("[M3] UID must be the 9-digit college ID, e.g. 202312345");
        return;
    }

    if (!validGroup(tGroup))
    {
        say("[M3] Group may only use letters, digits, - and _ (max 15)");
        return;
    }

    if (!validName(name))
    {
        say("[M3] Name must be 1-31 characters, no commas or quotes");
        return;
    }

    if (pendingActive || fpEnrollActive() || batchActive)
    {
        say("[M3] Busy: an enrollment is already running (FP CANCEL to stop it)");
        return;
    }

    char line[96];

    for (uint16_t s = 1; s <= MAX_STUDENTS; s++)
    {
        if (s != slot && students[s].active && students[s].uid == (uint32_t)uid)
        {
            snprintf(line, sizeof(line), "[M3] UID %09ld is already used by slot %u", uid, (unsigned)s);
            say(line);
            return;
        }
    }

    if (students[slot].active)
    {
        snprintf(line, sizeof(line), "[M3] Slot %ld already has %s - it will be replaced",
                 slot, students[slot].name.c_str());
        say(line);
    }

    StudentRecord rec = StudentRecord();
    rec.slot  = (uint16_t)slot;
    rec.uid   = (uint32_t)uid;
    rec.group = tGroup;
    rec.name  = name;

    startEnroll(rec);
}


static void cmdDelete(const char* args)
{
    char tSlot[8];
    const char* p = args;

    int a = nextToken(p, tSlot, sizeof(tSlot));
    long slot = 0;

    if (a <= 0 || *skipSpaces(p) != '\0' || !parseNumber(tSlot, slot) || !validSlot(slot))
    {
        say("[M3] Usage: DELETE <slot 1-999>");
        return;
    }

    if (pendingActive || fpEnrollActive() || batchActive)
    {
        say("[M3] Busy: an enrollment is running");
        return;
    }

    bool hadStudent  = students[slot].active;
    bool hadTemplate = fpIsEnrolled((uint16_t)slot);

    char line[80];

    if (!hadStudent && !hadTemplate)
    {
        snprintf(line, sizeof(line), "[M3] Slot %ld is already empty", slot);
        say(line);
        return;
    }

    if (hadTemplate && !fpDelete((uint16_t)slot))
    {
        say("[M3] Could not delete the fingerprint - student kept");
        return;
    }

    if (!quiet && !storeDeleteStudent((uint16_t)slot)) {
        say("[M5] Roster delete failed; retry DELETE"); return;
    }
    students[slot] = StudentRecord();
    attResetSlot((uint16_t)slot);          // M4 LINK: re-used slot starts fresh

    snprintf(line, sizeof(line), "[M3] Slot %ld deleted", slot);
    say(line);
}


uint16_t adminList(const char* group)
{
    if (group && *group && !validGroup(group))
    {
        say("[M3] Usage: LIST  or  LIST <group>   (GROUPS shows the groups)");
        return 0;
    }

    say("[M3] Slot  UID       Group           Finger  Name");

    uint16_t n = 0, noFinger = 0;
    bool    sensor = fpIsReady();
    char line[112];

    for (uint16_t s = 1; s <= MAX_STUDENTS; s++)
    {
        const StudentRecord& r = students[s];
        if (!r.active || !inGroup(s, group)) continue;

        const char* fin = "?";
        if (sensor) { bool has = fpIsEnrolled(s); fin = has ? "yes" : "NO"; if (!has) noFinger++; }

        snprintf(line, sizeof(line), "     %4u  %09lu  %-15s %-6s  %s",
                 (unsigned)s, (unsigned long)r.uid, r.group.c_str(), fin, r.name.c_str());
        say(line);
        n++;
    }

    const char* g = (group && *group) ? group : "";
    if (noFinger > 0) snprintf(line, sizeof(line), "[M3] %u student(s)%s%s, %u without a fingerprint (ENROLL ALL%s%s)",
                               (unsigned)n, *g ? " in group " : "", g, (unsigned)noFinger, *g ? " " : "", g);
    else              snprintf(line, sizeof(line), "[M3] %u student(s)%s%s", (unsigned)n, *g ? " in group " : "", g);
    say(line);

    return n;
}


// v5: GROUPS - one line per group (up to 64 groups), in the order first met
static void cmdGroups()
{
    static char names[64][ADMIN_GROUP_MAX + 1];
    static uint16_t count[64], missing[64];
    uint8_t ng = 0;
    uint16_t other = 0;
    bool sensor = fpIsReady();

    for (uint16_t s = 1; s <= MAX_STUDENTS; s++)
    {
        if (!students[s].active) continue;
        uint8_t k = 0;
        while (k < ng && strcasecmp(names[k], students[s].group.c_str()) != 0) k++;
        if (k == ng)
        {
            if (ng == 64) { other++; continue; }
            strncpy(names[ng], students[s].group.c_str(), ADMIN_GROUP_MAX);
            names[ng][ADMIN_GROUP_MAX] = '\0';
            count[ng] = missing[ng] = 0;
            ng++;
        }
        count[k]++;
        if (sensor && !fpIsEnrolled(s)) missing[k]++;
    }

    say("[M3] Group            Students  No fingerprint");
    char line[80];
    uint16_t total = 0;
    for (uint8_t k = 0; k < ng; k++)
    {
        if (sensor) snprintf(line, sizeof(line), "     %-15s  %5u     %5u", names[k], (unsigned)count[k], (unsigned)missing[k]);
        else        snprintf(line, sizeof(line), "     %-15s  %5u     ?", names[k], (unsigned)count[k]);
        say(line);
        total += count[k];
    }
    if (other) { snprintf(line, sizeof(line), "     (+%u student(s) in more groups)", (unsigned)other); say(line); }
    snprintf(line, sizeof(line), "[M3] %u group(s), %u student(s) of %u slots", (unsigned)ng, (unsigned)(total + other), (unsigned)MAX_STUDENTS);
    say(line);
}


static void printTime(const char* label)
{
    char text[RTC_DATETIME_LEN];
    char line[80];

    rtcFormat(rtcNow(), text, sizeof(text));

    snprintf(line, sizeof(line), "%s%s (UTC%+d)%s", label, text, TIMEZONE_OFFSET_HOURS,
             rtcTimeValid() ? "" : "  NOT SET - use SETTIME");
    say(line);
}


static void cmdSetTime(const char* args)
{
    uint32_t utc;

    if (!rtcParse(skipSpaces(args), utc))
    {
        say("[M3] Usage: SETTIME YYYY-MM-DD HH:MM:SS  (local time, 2020-2099)");
        return;
    }

    if (!rtcSet(utc))
    {
        say("[M3] Could not write the clock (RTC error)");
        return;
    }

    printTime("[M3] Time set: ");
}


static void cmdStatus()
{
    char line[96];

    say("[M3] ===== STATUS =====");
    printTime("  Time      : ");

    say(!rtcIsPresent() ? "  RTC       : NOT FOUND (software clock)"
      : rtcLostPower()  ? "  RTC       : LOST POWER - use SETTIME or SYNC"
                        : "  RTC       : OK");

    uint32_t up = millis() / 1000;
    snprintf(line, sizeof(line), "  Uptime    : %lud %02lu:%02lu:%02lu",
             (unsigned long)(up / 86400), (unsigned long)((up / 3600) % 24),
             (unsigned long)((up / 60) % 60), (unsigned long)(up % 60));
    say(line);

    snprintf(line, sizeof(line), "  Students  : %u / %u", (unsigned)adminStudentCount(), (unsigned)MAX_STUDENTS);
    say(line);

    snprintf(line, sizeof(line), "  Templates : %d", (int)fpCount());
    say(line);

    if (health != nullptr)
    {
        const ModuleStatus& m = health->modules;

        snprintf(line, sizeof(line), "  Modules   : FP %s, RTC %s, STORAGE %s, WIFI %s, UI %s, ADMIN %s",
                 moduleText(m.fingerprint), moduleText(m.rtc), moduleText(m.storage),
                 moduleText(m.wifi), moduleText(m.ui), moduleText(m.admin));
        say(line);

        snprintf(line, sizeof(line), "  Last loop : %lu ms", (unsigned long)health->lastLoopDuration);
        say(line);
    }

    if (pendingActive)
    {
        snprintf(line, sizeof(line), "  Enrolling : slot %u (%s)",
                 (unsigned)pending.slot, fpStepText(fpEnrollStep()));
        say(line);
    }
}


static void cmdSync()
{
    if (rtcNtpActive())
    {
        say("[M3] NTP sync already running");
    }
    else if (rtcNtpStart())
    {
        say("[M3] NTP sync started (up to 10 s)...");
    }
    else
    {
        say("[M3] Wi-Fi not connected - SYNC needs M6. Use SETTIME instead.");
    }
}


// ======================================================
// COMMAND DISPATCH
// ======================================================

bool adminHandleLine(const char* text)
{
    if (text == nullptr) return true;

    // Trimmed copy
    char buf[ADMIN_LINE_MAX + 1];

    text = skipSpaces(text);

    size_t n = strlen(text);
    if (n > ADMIN_LINE_MAX) n = ADMIN_LINE_MAX;

    memcpy(buf, text, n);
    while (n > 0 && (buf[n - 1] == ' ' || buf[n - 1] == '\r')) n--;
    buf[n] = '\0';

    if (n == 0) return true;   // empty line: nothing to do

    // First word, upper-case
    char cmd[12];
    size_t k = 0;

    while (buf[k] && buf[k] != ' ')
    {
        if (k + 1 >= sizeof(cmd)) return false;   // too long: not ours

        char c = buf[k];
        cmd[k] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
        k++;
    }

    cmd[k] = '\0';

    const char* args = skipSpaces(buf + k);
    bool noArgs = (*args == '\0');

    if (strcmp(cmd, "ENROLL")  == 0) { cmdEnroll(args);  return true; }
    if (strcmp(cmd, "DELETE")  == 0) { cmdDelete(args);  return true; }
    if (strcmp(cmd, "SETTIME") == 0) { cmdSetTime(args); return true; }
    if (strcmp(cmd, "LIST")    == 0) { adminList(args);  return true; }    // v5: LIST <group>
    if (strcmp(cmd, "GROUPS")  == 0) { if (noArgs) cmdGroups(); else say("[M3] GROUPS takes no arguments"); return true; }

    if (strcmp(cmd, "HELP") == 0 || strcmp(cmd, "LIST") == 0 || strcmp(cmd, "STATUS") == 0 ||
        strcmp(cmd, "SYNC") == 0 || strcmp(cmd, "TIME") == 0 || strcmp(cmd, "SELFTEST") == 0)
    {
        if (!noArgs)
        {
            char line[48];
            snprintf(line, sizeof(line), "[M3] %s takes no arguments", cmd);
            say(line);
            return true;
        }

        if      (strcmp(cmd, "HELP")   == 0) cmdHelp();
        else if (strcmp(cmd, "LIST")   == 0) adminList();
        else if (strcmp(cmd, "STATUS") == 0) cmdStatus();
        else if (strcmp(cmd, "SYNC")   == 0) cmdSync();
        else if (strcmp(cmd, "TIME")   == 0) printTime("[M3] ");
        else
        {
#if SIMULATION
            adminSelfTest();
#else
            say("[M3] SELFTEST runs in the mock build only (SIMULATION 1)");
#endif
        }

        return true;
    }

    return false;
}


#if SIMULATION
bool simScriptCommand(const char* line);  // M13: defined in sim_script.h (included by main.ino)
#endif

void adminProcessLine(const char* line)
{
    if (line == nullptr) return;

    // Reject control characters (keeps UTF-8 names)
    for (const char* p = line; *p; p++)
    {
        unsigned char c = (unsigned char)*p;

        if ((c < 0x20 && c != '\t') || c == 0x7F)
        {
            say("[M3] Ignored a line with invalid characters");
            return;
        }
    }

    // Tabs count as spaces
    char buf[ADMIN_LINE_MAX + 1];
    size_t n = 0;

    for (const char* p = line; *p && n < ADMIN_LINE_MAX; p++)
    {
        buf[n++] = (*p == '\t') ? ' ' : *p;
    }

    buf[n] = '\0';

#if SIMULATION
    if (simScriptCommand(buf)) return;    // M13 LINK: SIM LIST / PLAY / TEST / STOP (main/sim_script.h)
#endif
    if (storeDebugCommand(buf)) return;
    if (syncHandleCommand(buf)) return;   // M6 LINK: WIFI STATUS / HELLO / NOW / PULL / OFF / ON / TEST
    if (adminHandleLine(buf)) return;     // M3
    if (attHandleCommand(buf)) return;    // M4 LINK: ATT TEST / LOG / STATE
    if (uiHandleCommand(buf)) return;     // M7 LINK: UI TEST / SHOW / STATUS
    if (fpHandleCommand(buf)) return;     // M2: SCAN, FP ...

    char out[64];
    char word[16];
    const char* p = buf;

    if (nextToken(p, word, sizeof(word)) < 0) strcpy(word, "?");

    snprintf(out, sizeof(out), "[M3] Unknown command '%s' - type HELP", word);
    say(out);
}


// ======================================================
// INIT + POLL
// ======================================================

bool adminInit(SystemHealth* h)
{
    health        = h;
    pendingActive = false;
    lineLen       = 0;
    lineOverflow  = false;

    say("[M3] Admin console ready - type HELP");
    return true;
}


void adminPoll()
{
    // At most 64 characters per loop keeps loop() fast
    for (uint8_t i = 0; i < 64 && Serial.available() > 0; i++)
    {
        int c = Serial.read();

        if (c < 0) break;

        if (c == '\r' || c == '\n')
        {
            if (lineOverflow)
            {
                // Show what actually arrived, to find where extra bytes come from.
                // EF 01 = a fingerprint-sensor packet: the R307 is wired to RXD.
                char hex[3 * 16 + 1];
                size_t hp = 0;
                for (uint8_t k = 0; k < 16 && k < lineLen; k++)
                    hp += snprintf(hex + hp, sizeof(hex) - hp, "%02X ", (uint8_t)lineBuf[k]);
                hex[hp] = '\0';
                char msg[160];
                snprintf(msg, sizeof(msg), "[M3] Line too long (max 127 characters) - ignored. First bytes: %s", hex);
                say(msg);
                if ((uint8_t)lineBuf[0] == 0xEF && lineLen > 1 && (uint8_t)lineBuf[1] == 0x01)
                    say("[M3] These are fingerprint-sensor bytes: move the R307 wires off TXD/RXD to pins 16/17");
                else if (hp > 0)
                    say("[M3] Readable letters are 41-5A / 61-7A. Other values = noise from a wire on TXD/RXD");
                lineOverflow = false;
                lineLen = 0;
                continue;
            }

            if (lineLen == 0) continue;

            lineBuf[lineLen] = '\0';
            lineLen = 0;

            adminProcessLine(lineBuf);
        }
        else if (c == 8 || c == 127)            // backspace
        {
            if (lineLen > 0) lineLen--;
        }
        else if (lineOverflow)
        {
            // drop until end of line
        }
        else if (lineLen < ADMIN_LINE_MAX)
        {
            lineBuf[lineLen++] = (char)c;
        }
        else
        {
            lineOverflow = true;
        }
    }

    checkEnrollment();
    batchPoll();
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


static void quietEnroll(FpEnrollStep, uint16_t) {}


// ENROLL command + simulated fingers until saved
static bool stEnroll(const char* command, uint16_t slot)
{
    adminHandleLine(command);

    if (!pendingActive) return false;

    for (int i = 0; i < 10 && fpEnrollActive(); i++)
    {
        FpEnrollStep s = fpEnrollStep();

        if (s == FpEnrollStep::PLACE_FIRST || s == FpEnrollStep::PLACE_SECOND)
            fpSimPlaceFinger((int16_t)(slot + 1000));

        fpUpdate();
    }

    checkEnrollment();

    return adminGetStudent(slot) != nullptr;
}


struct EdgeDate { const char* text; uint32_t epoch; };


bool adminSelfTest()
{
    if (pendingActive || fpEnrollActive())
    {
        Serial.println("[M3] Self-test skipped: enrollment running");
        return false;
    }

    Serial.println();
    Serial.println("====== M3 SELF-TEST (mock) ======");

    // ---- save state ----
    // v5: 999 students do not fit on the stack -> heap copy while the test runs
    StudentRecord* savedStudents = new StudentRecord[MAX_STUDENTS + 1];
    bool*          savedTemplate = new bool[MAX_STUDENTS + 1];

    for (uint16_t s = 0; s <= MAX_STUDENTS; s++)
    {
        savedStudents[s] = students[s];
        savedTemplate[s] = (s > 0) && fpIsEnrolled(s);
    }

    uint32_t savedTime = rtcNow();
    uint32_t savedMs   = millis();
    bool     wasValid  = rtcTimeValid();

    stPassed = 0;
    stFailed = 0;

    char text[RTC_DATETIME_LEN];
    const int32_t tz = (int32_t)TIMEZONE_OFFSET_HOURS * 3600L;


    // 1) 10 edge dates (local time) format + parse correctly
    static const EdgeDate dates[10] =
    {
        { "2000-01-01 00:00:00",  946684800UL },   // start of range
        { "2000-02-29 12:00:00",  951825600UL },   // leap (div by 400)
        { "2024-02-29 23:59:59", 1709251199UL },   // leap day
        { "2024-03-01 00:00:00", 1709251200UL },   // after leap day
        { "2025-02-28 23:59:59", 1740787199UL },   // non-leap Feb
        { "2025-03-01 00:00:00", 1740787200UL },
        { "2025-12-31 23:59:59", 1767225599UL },   // year end
        { "2026-01-01 00:00:00", 1767225600UL },   // new year midnight
        { "2026-12-03 00:00:00", 1796256000UL },   // midnight
        { "2099-12-31 23:59:59", 4102444799UL }    // end of range
    };

    int dateOk = 0;

    for (uint8_t i = 0; i < 10; i++)
    {
        const EdgeDate& e = dates[i];
        RtcDateTime dt;

        rtcFromEpoch(e.epoch, dt);
        bool ok = (rtcToEpoch(dt) == e.epoch);

        uint32_t utc = (uint32_t)((int64_t)e.epoch - tz);
        rtcFormat(utc, text, sizeof(text));
        ok = ok && strcmp(text, e.text) == 0;

        uint32_t parsed = 0;
        bool inRange = (dt.year >= RTC_MIN_YEAR);
        if (inRange) ok = ok && rtcParse(e.text, parsed) && parsed == utc;

        if (ok) dateOk++;
        else { Serial.print("        wrong: "); Serial.println(e.text); }
    }

    stCheck(dateOk == 10, "1 ten edge dates format correctly");


    // 2) SETTIME reads back within +-1 s
    quiet = true;
    adminHandleLine("SETTIME 2026-05-17 08:30:00");
    quiet = false;

    uint32_t want = 0;
    rtcParse("2026-05-17 08:30:00", want);
    int32_t diff = (int32_t)(rtcNow() - want);

    stCheck(diff >= -1 && diff <= 1, "2 SETTIME reads back within 1 s");


    // 3) Time never goes backwards over 1 simulated hour,
    //    even when the chip reading jitters back 3 s
    uint32_t start = rtcNow();
    uint32_t prev  = start;
    bool     mono  = true;

    for (int i = 1; i <= 3600; i++)
    {
        rtcSimAdvance(1);

        if (i % 10 == 0) rtcSimAdvance(-3);      // jitter back
        if (i % 10 == 1 && i > 1) rtcSimAdvance(3);  // and recover

        uint32_t t = rtcNow();
        if (t < prev) mono = false;
        prev = t;
    }

    uint32_t gained = prev - start;
    stCheck(mono && gained >= 3590 && gained <= 3600, "3 time never goes backwards (1 h)");


    // 4) Lost-power flag
    rtcSimPowerLoss();
    rtcNow();
    bool flagged = rtcLostPower() && !rtcTimeValid();

    quiet = true;
    adminHandleLine("SETTIME 2026-05-17 09:30:00");
    quiet = false;

    stCheck(flagged && !rtcLostPower() && rtcTimeValid(), "4 lost-power flag set, cleared by SETTIME");


    // 5) 20 malformed commands never crash or change anything
    static const char* bad[20] =
    {
        "ENROLL",                       "ENROLL 1 202600001",
        "ENROLL 0 202600001 CS-A Ali",   "ENROLL 1000 202600001 CS-A A",
        "ENROLL x 202600001 CS-A Ali",   "ENROLL 1 0 CS-A Ali",
        "ENROLL 1 20260001 CS-A Ali",    "ENROLL 1 202600001 CS-A",      // 8-digit ID = too short
        "ENROLL 1 202600001 CS,A Ali",   "ENROLL 1 202600001 CS-A Ali, Omar",
        "ENROLL 1 202600001 ABCDEFGHIJKLMNOPQ Ali",
        "DELETE",                       "DELETE -1",
        "DELETE 1000",                  "SETTIME",
        "SETTIME 2026-13-01 10:00:00",  "SETTIME 2025-02-29 10:00:00",
        "SETTIME 2026-01-01 24:00:00",  "LIST everything",
        "ZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZ"
    };

    uint16_t  countBefore = adminStudentCount();
    uint32_t timeBefore  = rtcNow();

    quiet = true;
    for (uint8_t i = 0; i < 20; i++) adminProcessLine(bad[i]);
    quiet = false;

    int32_t drift = (int32_t)(rtcNow() - timeBefore);

    stCheck(adminStudentCount() == countBefore && !pendingActive && !fpEnrollActive() &&
            drift >= 0 && drift <= 1,
            "5 20 malformed commands: no crash, no change");


    // ---- clear table for 6 + 7 ----
    for (uint16_t s = 1; s <= MAX_STUDENTS; s++) students[s] = StudentRecord();

    fpSetEnrollCallback(quietEnroll);
    quiet = true;


    // 6) ENROLL saves the student
    bool saved = stEnroll("ENROLL 1 202600001 CS-A Ahmed Ali", 1);
    const StudentRecord* r = adminGetStudent(1);

    bool fieldsOk = saved && r != nullptr && r->uid == 202600001UL &&
                    r->group == "CS-A" && r->name == "Ahmed Ali" && r->enrolled;


    // 7) LIST shows 20 (the first 20 slots; finger = slot + 1000 so finger 99 stays 'unknown')
    const uint16_t ST_N = 20;
    char command[64];
    int enrolledOk = saved ? 1 : 0;

    for (uint16_t s = 2; s <= ST_N; s++)
    {
        snprintf(command, sizeof(command), "ENROLL %u %09lu G%u Student %u",
                 (unsigned)s, (unsigned long)(202600000UL + s), (unsigned)s, (unsigned)s);
        if (stEnroll(command, s)) enrolledOk++;
    }

    uint16_t listed = adminList(nullptr);

    quiet = false;
    fpSetEnrollCallback(nullptr);   // back to M2's default messages

    stCheck(fieldsOk, "6 ENROLL saves the student");

    Serial.print("        listed ");
    Serial.println(listed);
    stCheck(enrolledOk == ST_N && listed == ST_N, "7 LIST shows 20");


    // ---- restore ----
    for (uint16_t s = 1; s <= MAX_STUDENTS; s++)
    {
        students[s] = savedStudents[s];
        if (!savedTemplate[s]) fpDelete(s);
    }
    delete[] savedStudents;
    delete[] savedTemplate;

    rtcSet(savedTime + (millis() - savedMs) / 1000);

    if (!wasValid)
    {
        Serial.println("        note: clock was not set before the test; it is now marked as set");
    }

    Serial.print("====== RESULT: ");
    Serial.print(stPassed);
    Serial.print(" passed, ");
    Serial.print(stFailed);
    Serial.println(" failed ======");

    return stFailed == 0;
}

#endif  // SIMULATION
