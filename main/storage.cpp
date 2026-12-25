// ======================================================
// M5 - STORAGE (LittleFS)                       v5: 999 students
// ======================================================
//
// Files (names start with /m5t instead of /m5 during STORE TEST):
//   /m5q5        unsent events queue, one Row per scan (append only)
//   /m5st<k>     student state, 50 students per file (k = slot / 50)
//   /m5ro<k>     student list,  50 students per file
//
// v4 kept one file per student (/m5s<slot>, /m5r<slot>, /m5q0). With 999
// students that is 2000 tiny files; LittleFS gives every file its own 4 KB
// block, so they would not fit and boot would be slow. v5 groups 50 students
// per file (20 files of 3 KB). The first v5 boot moves v4 files into the new
// ones automatically (roster, fingerprint flags, state and unsent scans).
//
// Every record carries a checksum. Files are replaced atomically
// (write *.tmp, then rename), so a power cut keeps the old or the new file.
// ======================================================

#include "storage.h"
#include "fingerprint.h"
#include <LittleFS.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

namespace {

struct Row    { uint32_t seq, epoch; uint16_t slot; uint8_t in, pad; char id[20]; uint32_t crc; };
struct RowV4  { uint32_t seq, epoch; uint8_t slot, in; char id[20]; uint32_t crc; };          // v4 queue layout
struct State  { uint32_t seq, epoch, day; uint8_t valid, inside; uint32_t crc; };
struct Roster { uint32_t uid; uint8_t enrolled; int16_t mock; char group[16], name[32]; uint32_t crc; };

const uint16_t CHUNK  = 50;                                 // students per file
const uint16_t CHUNKS = MAX_STUDENTS / CHUNK + 1;           // slot 0..999 -> file 0..19
const uint16_t V4_MAX = 20;                                 // v4 MAX_STUDENTS

static bool     ready = false, testing = false;
static uint16_t pending = 0;
static uint32_t sequence = 0;
static uint32_t* applied = nullptr;                      // v6: heap (4 KB), taken at the start of setup()
static AttStudentState* cache = nullptr;                 // v6: heap (12 KB)
static char     queuePath[16];

// one roster file kept in RAM (3 KB): reads come from it, writes go through it
static Roster   rosterBuf[CHUNK];
static int16_t  rosterChunk = -1;                           // which file rosterBuf holds (-1 none)
static bool     rosterDirty = false, rosterBatch = false;
static State    stateBuf[CHUNK];                            // scratch for writing one state file

uint32_t checksum(const void* data, size_t n) { uint32_t h = 2166136261u; auto p = (const uint8_t*)data; while (n--) { h ^= *p++; h *= 16777619u; } return h; }
template <class T> void seal(T& x)        { x.crc = checksum(&x, offsetof(T, crc)); }
template <class T> bool valid(const T& x) { return x.crc == checksum(&x, offsetof(T, crc)); }
template <class T> bool blank(const T& x) { auto p = (const uint8_t*)&x; for (size_t i = 0; i < sizeof(T); i++) if (p[i]) return false; return true; }

void path(char* p, const char* kind, unsigned n) { snprintf(p, 16, "/%s%s%u", testing ? "m5t" : "m5", kind, n); }

// LittleFS rename is atomic; do not remove the destination before rename.
bool replace(const char* p, const void* data, size_t n)
{
    char tmp[24]; snprintf(tmp, sizeof(tmp), "%s.tmp", p);
    File f = LittleFS.open(tmp, "w"); if (!f) return false;
    bool ok = (n == 0) || f.write((const uint8_t*)data, n) == n;
    f.flush(); f.close();
    return ok && LittleFS.rename(tmp, p);
}

template <class T> bool readOne(const char* p, T& x) { File f = LittleFS.open(p, "r"); return f && f.size() == sizeof(x) && f.read((uint8_t*)&x, sizeof(x)) == sizeof(x) && valid(x); }

// whole chunk file -> buf (missing file = all blank); false if damaged
template <class T> bool readChunk(const char* kind, uint16_t k, T* buf)
{
    memset(buf, 0, sizeof(T) * CHUNK);
    char p[16]; path(p, kind, k);
    if (!LittleFS.exists(p)) return true;
    File f = LittleFS.open(p, "r");
    if (!f || f.size() != sizeof(T) * CHUNK) return false;
    return f.read((uint8_t*)buf, sizeof(T) * CHUNK) == sizeof(T) * CHUNK;
}

bool validRow(const Row& r) { return valid(r) && r.slot >= 1 && r.slot <= MAX_STUDENTS && r.in <= 1 && memchr(r.id, 0, sizeof(r.id)) && r.seq > 0; }
uint32_t day(uint32_t e)    { return (uint32_t)(((int64_t)e + (int64_t)TIMEZONE_OFFSET_HOURS * 3600) / 86400); }

// ---------- state files ----------
bool writeStateChunk(uint16_t k)
{
    for (uint16_t i = 0; i < CHUNK; i++)
    {
        uint16_t s = k * CHUNK + i;
        State& d = stateBuf[i];
        memset(&d, 0, sizeof(d));
        if (s < 1 || s > MAX_STUDENTS || (!cache[s].valid && applied[s] == 0)) continue;   // blank
        d.seq = applied[s]; d.epoch = cache[s].lastEpoch; d.day = cache[s].day;
        d.valid = cache[s].valid; d.inside = cache[s].inside; seal(d);
    }
    char p[16]; path(p, "st", k);
    return replace(p, stateBuf, sizeof(stateBuf));
}

bool checkpoint(uint16_t s, const AttStudentState& a, uint32_t seq)
{
    AttStudentState oldA = cache[s]; uint32_t oldSeq = applied[s];
    cache[s] = a; applied[s] = seq;
    if (writeStateChunk(s / CHUNK)) return true;
    cache[s] = oldA; applied[s] = oldSeq;
    return false;
}

// ---------- roster files ----------
bool flushRoster()
{
    if (!rosterDirty || rosterChunk < 0) return true;
    char p[16]; path(p, "ro", (unsigned)rosterChunk);
    if (!replace(p, rosterBuf, sizeof(rosterBuf))) return false;
    rosterDirty = false;
    return true;
}

bool loadRoster(uint16_t k)
{
    if (rosterChunk == (int16_t)k) return true;
    if (!flushRoster()) return false;
    rosterChunk = -1;
    if (!readChunk("ro", k, rosterBuf)) return false;
    rosterChunk = (int16_t)k;
    return true;
}

bool putRoster(uint16_t s, const Roster* r)                  // r == nullptr -> delete
{
    if (!loadRoster(s / CHUNK)) return false;
    Roster& slotRec = rosterBuf[s % CHUNK];
    Roster saved = slotRec;
    if (r) slotRec = *r; else memset(&slotRec, 0, sizeof(slotRec));
    rosterDirty = true;
    if (rosterBatch) return true;                            // written when the batch ends / file changes
    if (flushRoster()) return true;
    slotRec = saved; rosterDirty = false;
    return false;
}

// ---------- queue ----------
// Keep complete records; only a short final record is recoverable automatically.
bool repair(size_t bytes)
{
    char tmp[24]; snprintf(tmp, sizeof(tmp), "%s.tmp", queuePath);
    File src = LittleFS.open(queuePath, "r"), dst = LittleFS.open(tmp, "w");
    if (!src || !dst) return false;
    uint8_t b[128];
    while (bytes) { size_t n = bytes > sizeof(b) ? sizeof(b) : bytes; if (src.read(b, n) != n || dst.write(b, n) != n) return false; bytes -= n; }
    src.close(); dst.flush(); dst.close();
    return LittleFS.rename(tmp, queuePath);
}

// ---------- v4 -> v5 (runs once, production files only) ----------
bool migrateV4()
{
    if (testing || LittleFS.exists("/m5v5")) return true;
    char p[16];
    bool any = false;

    // roster
    rosterChunk = -1; rosterDirty = false;
    if (!readChunk("ro", 0, rosterBuf)) return false;        // v4 slots 1..20 all live in file 0
    rosterChunk = 0;
    for (uint16_t s = 1; s <= V4_MAX; s++)
    {
        snprintf(p, sizeof(p), "/m5r%u", (unsigned)s);
        Roster r{};
        if (LittleFS.exists(p) && readOne(p, r)) { rosterBuf[s] = r; rosterDirty = true; any = true; }
    }
    if (!flushRoster()) return false;

    // state
    for (uint16_t s = 1; s <= V4_MAX; s++)
    {
        snprintf(p, sizeof(p), "/m5s%u", (unsigned)s);
        State d{};
        if (LittleFS.exists(p) && readOne(p, d) && d.valid <= 1 && d.inside <= 1)
        { cache[s] = { bool(d.valid), bool(d.inside), d.epoch, d.day }; applied[s] = d.seq; any = true; }
    }
    if (any && !writeStateChunk(0)) return false;

    // unsent scans
    if (LittleFS.exists("/m5q0"))
    {
        File src = LittleFS.open("/m5q0", "r"), dst = LittleFS.open("/m5q5.tmp", "w");
        if (!src || !dst) return false;
        RowV4 o{};
        while (src.read((uint8_t*)&o, sizeof(o)) == sizeof(o))
        {
            if (!valid(o) || o.slot < 1 || o.in > 1 || !memchr(o.id, 0, sizeof(o.id))) continue;
            Row r{}; r.seq = o.seq; r.epoch = o.epoch; r.slot = o.slot; r.in = o.in; memcpy(r.id, o.id, sizeof(r.id)); seal(r);
            if (dst.write((const uint8_t*)&r, sizeof(r)) != sizeof(r)) return false;
        }
        src.close(); dst.flush(); dst.close();
        if (!LittleFS.rename("/m5q5.tmp", "/m5q5")) return false;
        any = true;
    }

    if (!replace("/m5v5", "5", 1)) return false;             // done marker, then tidy up
    for (uint16_t s = 0; s <= V4_MAX; s++)
    {
        snprintf(p, sizeof(p), "/m5r%u", (unsigned)s); if (LittleFS.exists(p)) LittleFS.remove(p);
        snprintf(p, sizeof(p), "/m5s%u", (unsigned)s); if (LittleFS.exists(p)) LittleFS.remove(p);
    }
    if (LittleFS.exists("/m5q0")) LittleFS.remove("/m5q0");
    if (any) Serial.println("[M5] v4 files moved to the v5 layout (students, fingerprint flags, unsent scans kept)");
    return true;
}

bool recover()
{
    pending = 0; sequence = 0;
    memset(applied, 0, sizeof(uint32_t) * (MAX_STUDENTS + 1));
    for (uint16_t s = 0; s <= MAX_STUDENTS; s++) cache[s] = AttStudentState();
    rosterChunk = -1; rosterDirty = false; rosterBatch = false;
    snprintf(queuePath, sizeof(queuePath), "/%sq5", testing ? "m5t" : "m5");

    if (!migrateV4()) return false;

    for (uint16_t k = 0; k < CHUNKS; k++)
    {
        if (!readChunk("st", k, stateBuf)) return false;
        for (uint16_t i = 0; i < CHUNK; i++)
        {
            const State& d = stateBuf[i];
            uint16_t s = k * CHUNK + i;
            if (blank(d)) continue;
            if (!valid(d) || d.valid > 1 || d.inside > 1 || s < 1 || s > MAX_STUDENTS) return false;
            cache[s] = { bool(d.valid), bool(d.inside), d.epoch, d.day };
            applied[s] = d.seq;
            if (d.seq > sequence) sequence = d.seq;
        }
    }

    if (!LittleFS.exists(queuePath)) return replace(queuePath, "", 0);

    File f = LittleFS.open(queuePath, "r"); if (!f) return false;
    size_t bytes = f.size(), complete = bytes / sizeof(Row) * sizeof(Row);
    uint32_t prev = 0;
    for (size_t i = 0; i < complete; i += sizeof(Row))
    {
        Row r{};
        if (f.read((uint8_t*)&r, sizeof(r)) != sizeof(r) || !validRow(r) || r.seq <= prev || pending >= STORE_CAPACITY) return false;
        prev = r.seq; pending++;
        if (r.seq > sequence) sequence = r.seq;
        if (r.seq > applied[r.slot]) { AttStudentState a{ true, bool(r.in), r.epoch, day(r.epoch) }; if (!checkpoint(r.slot, a, r.seq)) return false; }
    }
    f.close();
    return bytes == complete || repair(complete);
}

}  // namespace


bool storeInit()
{
    ready = LittleFS.begin(false) && recover();
    static const AttStorage ops = { storeLoadStates, storeSaveState, storeAppend };
    attSetStorage(&ops);
    Serial.println(ready ? "[M5] LittleFS ready" : "[M5] Storage FAILED (not formatted) - first time on this board? Type STORE FORMAT YES");
    return ready;
}

bool storeReady() { return ready; }
bool storeMemOk()
{
    if (!cache)   cache   = attStatesArray();            // v6.5: share attendance's list (12 KB less)
    if (!cache)   cache   = (AttStudentState*)calloc(MAX_STUDENTS + 1, sizeof(AttStudentState));
    if (!applied) applied = (uint32_t*)calloc(MAX_STUDENTS + 1, sizeof(uint32_t));
    return applied != nullptr && cache != nullptr;
}

bool storeLoadStates(AttStudentState* out, uint16_t maxSlot)
{
    if (!ready || !out || maxSlot > MAX_STUDENTS) return false;
    for (uint16_t s = 0; s <= maxSlot; s++) out[s] = cache[s];
    return true;
}

bool storeSaveState(uint16_t s, const AttStudentState& a)
{
    if (!ready || s < 1 || s > MAX_STUDENTS) return false;
    if (cache[s].valid == a.valid && cache[s].inside == a.inside && cache[s].lastEpoch == a.lastEpoch && cache[s].day == a.day) return true;
    if (!checkpoint(s, a, sequence)) { ready = false; return false; }
    return true;
}

AttStoreResult storeAppend(const AttendanceEvent& e)
{
    if (!ready || e.slot < 1 || e.slot > MAX_STUDENTS || !e.eventId.length() || e.eventId.length() >= 20 || sequence == UINT32_MAX ||
        (e.status != AttendanceStatus::ATT_IN && e.status != AttendanceStatus::ATT_OUT)) return AttStoreResult::ERROR;
    if (pending >= STORE_CAPACITY) return AttStoreResult::FULL;
    Row r{}; r.seq = sequence + 1; r.epoch = e.epoch; r.slot = e.slot; r.in = e.status == AttendanceStatus::ATT_IN;
    strcpy(r.id, e.eventId.c_str()); seal(r);
    File f = LittleFS.open(queuePath, "a"); if (!f) { ready = false; return AttStoreResult::ERROR; }
    bool ok = f.write((const uint8_t*)&r, sizeof(r)) == sizeof(r);
    f.flush(); f.close();
    if (!ok) { ready = false; return AttStoreResult::ERROR; }
    sequence = r.seq; pending++;
    // Recover state from this durable event even if power fails before M4 saves state.
    AttStudentState a{ true, bool(r.in), r.epoch, day(r.epoch) };
    if (!checkpoint(r.slot, a, r.seq)) ready = false;
    return AttStoreResult::OK;
}

uint16_t storePendingCount() { return pending; }

uint16_t storeReadBatch(AttendanceEvent* out, uint16_t limit)
{
    if (!ready || !out) return 0;
    File f = LittleFS.open(queuePath, "r");
    uint16_t n = 0;
    while (n < limit && n < pending)
    {
        Row r{};
        if (!f || f.read((uint8_t*)&r, sizeof(r)) != sizeof(r) || !validRow(r)) { ready = false; return 0; }
        out[n].eventId = r.id; out[n].slot = r.slot; out[n].epoch = r.epoch;
        out[n].status = r.in ? AttendanceStatus::ATT_IN : AttendanceStatus::ATT_OUT; out[n].synced = false;
        n++;
    }
    return n;
}

bool storeAck(const String* ids, size_t count)
{
    if (!ready || (!ids && count)) return false;
    if (!count) return true;
    char tmp[24]; snprintf(tmp, sizeof(tmp), "%s.tmp", queuePath);
    File src = LittleFS.open(queuePath, "r"), dst = LittleFS.open(tmp, "w");
    if (!src || !dst) return false;
    uint16_t kept = 0;
    for (uint16_t i = 0; i < pending; i++)
    {
        Row r{};
        if (src.read((uint8_t*)&r, sizeof(r)) != sizeof(r) || !validRow(r)) return false;
        bool ack = false;
        for (size_t j = 0; j < count; j++) if (ids[j] == r.id) { ack = true; break; }
        if (!ack) { if (dst.write((const uint8_t*)&r, sizeof(r)) != sizeof(r)) return false; kept++; }
    }
    src.close(); dst.flush(); dst.close();
    if (!LittleFS.rename(tmp, queuePath)) return false;
    pending = kept;
    return true;
}

bool storeSaveStudent(const StudentRecord& a)
{
    if (!ready || a.slot < 1 || a.slot > MAX_STUDENTS || !a.uid || !a.active || !a.group.length() || a.group.length() > 15 ||
        !a.name.length() || a.name.length() > 31) return false;
    Roster r{}; r.uid = a.uid; r.enrolled = a.enrolled; strcpy(r.group, a.group.c_str()); strcpy(r.name, a.name.c_str());
#if SIMULATION
    r.mock = fpSimGetTemplate(a.slot);
#endif
    seal(r);
    return putRoster(a.slot, &r);
}

bool storeDeleteStudent(uint16_t s)
{
    if (!ready || s < 1 || s > MAX_STUDENTS) return false;
    return putRoster(s, nullptr);
}

bool storeReadStudent(uint16_t s, StudentRecord& a)
{
    if (!ready || s < 1 || s > MAX_STUDENTS || !loadRoster(s / CHUNK)) return false;
    const Roster& r = rosterBuf[s % CHUNK];
    if (blank(r) || !valid(r) || !memchr(r.group, 0, sizeof(r.group)) || !memchr(r.name, 0, sizeof(r.name))) return false;
    a = StudentRecord(); a.slot = s; a.uid = r.uid; a.active = true; a.enrolled = r.enrolled; a.group = r.group; a.name = r.name;
    return true;
}

bool storeLoadRoster()
{
    if (!ready) return false;
    for (uint16_t s = 1; s <= MAX_STUDENTS; s++)
    {
        if (!loadRoster(s / CHUNK)) return false;
        const Roster& r = rosterBuf[s % CHUNK];
        if (blank(r)) continue;
        StudentRecord a{};
        if (!storeReadStudent(s, a) || !adminPutStudent(a)) return false;
#if SIMULATION
        fpSimRestoreTemplate(s, r.mock);
#endif
    }
    return true;
}

// Many roster changes at once (Sheet pull): each 50-student file is written once.
bool storeRosterBatch(bool on)
{
    if (on) { rosterBatch = true; return true; }
    rosterBatch = false;
    if (!ready) return false;
    if (flushRoster()) return true;
    ready = false;
    return false;
}

bool storeTestBegin()
{
    if (testing || !ready) return false;
    if (!flushRoster()) return false;
    testing = true;
    char p[16];
    for (uint16_t k = 0; k < CHUNKS; k++) { path(p, "st", k); LittleFS.remove(p); path(p, "ro", k); LittleFS.remove(p); }
    snprintf(p, sizeof(p), "/m5tq5"); LittleFS.remove(p);
    return storeInit();
}

bool storeTestEnd() { if (!testing) return false; testing = false; return storeInit(); }

bool storeTestTornTail()
{
    if (!testing || !ready) return false;
    File f = LittleFS.open(queuePath, "a"); if (!f) return false;
    uint8_t b[3] = { 1, 2, 3 };
    bool ok = f.write(b, 3) == 3;
    f.close();
    return ok;
}
