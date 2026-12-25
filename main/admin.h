#pragma once

// ======================================================
// M3 - ADMIN CONSOLE
// ======================================================
//
// Typed over the USB Serial Monitor (115200, "Newline").
//
//   HELP
//   ENROLL <slot> <uid> <group> <name>   (uid = 9-digit college ID)
//   DELETE <slot>
//   LIST
//   SETTIME <YYYY-MM-DD HH:MM:SS>      (local time)
//   STATUS
//   SYNC                               (NTP, needs Wi-Fi)
//   TIME
//
// The console owns the Serial input. Lines it does not
// know go to M2 (SCAN <n>, FP ...). SELFTEST runs the
// M3 self-test in the mock build.
//
// Students are kept in RAM here. M5 (storage) saves and
// loads them with adminGetStudent() / adminPutStudent().
// ======================================================

#include <Arduino.h>
#include "config.h"
#include "types.h"

// Limits for ENROLL (CSV-safe: no commas or quotes)
const uint8_t ADMIN_GROUP_MAX = 15;
const uint8_t ADMIN_NAME_MAX  = 31;
const uint8_t ADMIN_LINE_MAX  = 127;

// College ID: exactly 9 digits (leading zeros allowed)
const uint8_t  ADMIN_UID_DIGITS = 9;
const uint32_t ADMIN_UID_MAX    = 999999999UL;

// Start the console. health = M1's systemHealth (for STATUS).
bool    adminInit(SystemHealth* health);

// Call once per loop(): reads Serial, runs commands,
// saves the student when an enrollment finishes.
void    adminPoll();

// Runs one line: M3 command, else M2 command, else
// "Unknown command". Used by adminPoll() and tests.
void    adminProcessLine(const char* line);

// Runs one line if it is an M3 command (true), else false.
bool    adminHandleLine(const char* line);

// true while an ENROLL is waiting for fingers
bool    adminBusy();


// ------------------------------------------------------
// Student table (used by M4 / M5 / M7)
// ------------------------------------------------------

// nullptr if the slot has no student
const StudentRecord* adminGetStudent(uint16_t slot);

// Number of students
uint16_t adminStudentCount();

// Load a student (e.g. M5 at boot). false if invalid.
bool    adminPutStudent(const StudentRecord& rec);

// Prints the LIST table, returns how many were printed
uint16_t adminList(const char* group = nullptr);   // v5: nullptr / "" = every group

// Forget a student in RAM only (M6 self-test uses it; flash untouched)
void    adminClearStudent(uint16_t slot);

bool    adminMemOk();      // v6: the student list got its memory


#if SIMULATION
// Runs the 7 M3 self-test cases (mock build only).
// Your students and the clock are restored afterwards.
bool    adminSelfTest();

#endif
