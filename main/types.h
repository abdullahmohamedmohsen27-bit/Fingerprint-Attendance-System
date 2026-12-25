#pragma once

#include <Arduino.h>
#include <string.h>


// ======================================================
// MAIN SYSTEM STATE
// ======================================================

enum class MainState
{
    IDLE,
    SCAN,
    PROCESS,
    FEEDBACK,
    ERROR,
    ADMIN
};


// ======================================================
// ATTENDANCE RESULT
// ======================================================

enum class AttendanceStatus
{
    ATT_IN,
    ATT_OUT,
    ATT_DUPLICATE,
    ATT_UNKNOWN,
    ATT_STORAGE_FULL,
    ATT_ERROR
};


// ======================================================
// UI SCREENS
// ======================================================

enum class UIScreen
{
    BOOT,
    IDLE_CLOCK,
    CHECK_IN,
    CHECK_OUT,
    DUPLICATE,
    UNKNOWN_FINGER,
    STORAGE_SYNC_STATUS,
    ERROR_SCREEN,
    ENROLLMENT
};


// ======================================================
// MODULE STATUS
// ======================================================

enum class ModuleState
{
    NOT_INITIALIZED,
    OK,
    FAILED
};


// ======================================================
// STUDENT RECORD
// ======================================================

// v5: fixed-size text (no heap) so 999 students fit in RAM: 60 bytes each.
// Behaves like the old String fields: = "text", .c_str(), .length(), == "text".
template <size_t N>
struct FixStr
{
    char buf[N];

    FixStr() { buf[0] = '\0'; }
    FixStr(const char* s) { set(s); }
    void set(const char* s) { if (!s) s = ""; strncpy(buf, s, N - 1); buf[N - 1] = '\0'; }
    FixStr& operator=(const char* s)   { set(s); return *this; }
    FixStr& operator=(const String& s) { set(s.c_str()); return *this; }
    const char* c_str() const  { return buf; }
    size_t      length() const { return strlen(buf); }
    bool operator==(const char* s) const   { return strcmp(buf, s ? s : "") == 0; }
    bool operator!=(const char* s) const   { return !(*this == s); }
    bool operator==(const FixStr& o) const { return strcmp(buf, o.buf) == 0; }
    bool operator==(const String& s) const { return strcmp(buf, s.c_str()) == 0; }
};


struct StudentRecord
{
    uint32_t uid;       // 9-digit college ID (000000001-999999999)

    uint16_t slot;

    bool active;

    bool enrolled;

    FixStr<12> group;   // v6.5: 11 characters in the board's memory (groups are "A1".. "O3"); flash keeps 15

    FixStr<20> name;    // v6.5: 19 characters in memory (the LCD shows 16; the Sheet keeps the full name)
};                      // v6.2: 56 bytes (no padding)


// ======================================================
// ATTENDANCE EVENT
// ======================================================

struct AttendanceEvent
{
    String eventId;

    uint16_t slot;

    uint32_t epoch;

    AttendanceStatus status;

    bool synced;
};


// ======================================================
// MODULE HEALTH
// ======================================================

struct ModuleStatus
{
    ModuleState fingerprint;
    ModuleState rtc;
    ModuleState storage;
    ModuleState wifi;
    ModuleState ui;
    ModuleState admin;
};


// ======================================================
// SYSTEM HEALTH
// ======================================================

struct SystemHealth
{
    ModuleStatus modules;

    bool bootCompleted;

    uint32_t bootTime;

    uint32_t lastLoopDuration;

    uint32_t lastScanTime;

    uint32_t lastSyncTime;
};


// ======================================================
// CURRENT SCAN
// ======================================================

struct ScanResult
{
    bool detected;

    bool known;

    int16_t slot;

    uint32_t timestamp;
};