#pragma once

// ======================================================
// M4 - ATTENDANCE LOGIC
// ======================================================
//
// Decides IN / OUT for every scan and ignores accidental
// double scans.
//
//   - First scan of the day        -> ATT_IN
//   - Then it alternates           -> OUT, IN, OUT ...
//   - Same student again within the duplicate window
//     (10 s, DUPLICATE_WINDOW_MS)  -> ATT_DUPLICATE (not logged)
//   - A new (local) date resets everyone to "first scan"
//   - Unknown finger / no student  -> ATT_UNKNOWN   (not logged)
//   - Storage full                 -> ATT_STORAGE_FULL
//   - Sensor error / clock not set -> ATT_ERROR
//
// Event ID: "E<epoch>-<slot>", e.g. E1796292000-5
// epoch = UTC seconds from M3's rtcNow().
//
// STORAGE: M4 never touches files. M5 plugs in with
// attSetStorage(). Until then a built-in RAM store is used
// (works, but does not survive a real power-off).
// ======================================================

#include <Arduino.h>
#include "config.h"
#include "types.h"


// Saved per student (what M5 must store)
struct AttStudentState
{
    bool     valid;       // false = never scanned
    bool     inside;      // last accepted scan was IN
    uint32_t lastEpoch;   // UTC time of last accepted scan
    uint32_t day;         // local day number of that scan
};


// Result of writing one event to Raw_Log
enum class AttStoreResult : uint8_t
{
    OK,
    FULL,
    ERROR
};


// M5 fills this in and calls attSetStorage(&ops).
struct AttStorage
{
    // Fill states[1..maxSlot]. Return false on read error.
    bool           (*loadStates)(AttStudentState* states, uint16_t maxSlot);

    // Save one student's state. Return false on error.
    bool           (*saveState)(uint16_t slot, const AttStudentState& state);

    // Append one event to Raw_Log.
    AttStoreResult (*appendEvent)(const AttendanceEvent& event);
};


// Built-in RAM Raw_Log size (only until M5 plugs in)
const uint8_t ATT_RAM_LOG_MAX = 64;


// ------------------------------------------------------
// Core API
// ------------------------------------------------------

// Load per-student state from storage. Call at boot
// (after M5 has called attSetStorage).
bool    attInit();

// Main entry from M1's PROCESS state. Uses rtcNow() and
// M3's student table. Fills event; logs it if accepted.
AttendanceStatus attProcess(const ScanResult& scan, AttendanceEvent& event);

// Same logic with an explicit slot and time (tests, M13).
// slot: 1..MAX_STUDENTS, or FP_UNKNOWN / FP_ERROR / other.
AttendanceStatus attProcessAt(int16_t slot, uint32_t utcEpoch, AttendanceEvent& event);


// ------------------------------------------------------
// Settings / helpers
// ------------------------------------------------------

// Plug in M5 storage (nullptr = built-in RAM store)
void    attSetStorage(const AttStorage* ops);

// Duplicate window in ms (M5 may read it from settings).
// Default: DUPLICATE_WINDOW_MS from config.h
void    attSetDuplicateWindow(uint32_t ms);
uint32_t attGetDuplicateWindow();

// Current state of one student (nullptr if bad slot)
const AttStudentState* attGetState(uint16_t slot);

// Forget a slot's state (call when a slot is deleted / re-used)
void    attResetSlot(uint16_t slot);

// "IN", "OUT", "DUPLICATE", "UNKNOWN", "STORAGE FULL", "ERROR"
const char* attStatusText(AttendanceStatus status);

// Builds "E<epoch>-<slot>" into buf (needs 16 bytes)
void    attMakeEventId(uint32_t utcEpoch, uint16_t slot, char* buf, size_t len);


// ------------------------------------------------------
// Serial commands (routed by M3's console)
// ------------------------------------------------------
//   ATT TEST   run the 30 table cases (safe on both builds)
//   ATT LOG    show the built-in RAM Raw_Log
//   ATT STATE  show who is IN right now
// Returns true if the line was an ATT command.
bool    attHandleCommand(const char* line);

// Runs the 30 table-driven cases. true if all pass.
// Uses its own test storage; real state is restored.
bool    attSelfTest();


// Built-in RAM Raw_Log (for tests before M5 exists)
uint16_t attRamLogCount();                       // events stored (max 64)
const AttendanceEvent* attRamLogGet(uint16_t i); // 0 = oldest kept
void    attRamLogClear();

AttStudentState* attStatesArray();   // v6.5: storage shares this list
bool attMemOk();        // v6: the state list got its memory
