#pragma once

// ======================================================
// M2 - FINGERPRINT (real + mock)
// ======================================================
//
// Real driver : Adafruit_Fingerprint on Serial2
//               (GPIO16 RX / GPIO17 TX, 57600 baud)
// Mock driver : used when SIMULATION == 1 (config.h)
//               Serial commands:
//                 SCAN <n>   place the finger of student n (any number; 99 = unknown finger)
//                 SCAN 0     no finger (clears a pending finger)
//                 SCAN 99    unknown finger (never matches)
//
// Every function here is NON-BLOCKING (FST-1, 200 ms loop
// budget), except fpInit() which runs once in setup()
// and fpSelfTest() which is a test command.
//
// Slots are 1 .. MAX_STUDENTS (config.h).
// ======================================================

#include <Arduino.h>
#include "config.h"
#include "types.h"


// ------------------------------------------------------
// fpIdentify() return values
// ------------------------------------------------------
//   >= 1  : slot of the matched student
//      0  : no finger on the sensor
//     -1  : finger present but not enrolled (unknown)
//     -2  : sensor / communication error

const int16_t FP_NO_FINGER = 0;
const int16_t FP_UNKNOWN   = -1;
const int16_t FP_ERROR     = -2;


// ------------------------------------------------------
// M2 timing
// ------------------------------------------------------

// How often IDLE polls the real sensor for a finger
const uint32_t FP_POLL_INTERVAL_MS   = 100;

// Enrollment gives up after this long
const uint32_t FP_ENROLL_TIMEOUT_MS  = 30000;

// Sensor power-up time before the first command
const uint32_t FP_SENSOR_BOOT_MS     = 500;
const uint8_t  FP_INIT_ATTEMPTS      = 4;      // start-up: ask the sensor up to 4 times
const uint32_t FP_INIT_RETRY_GAP_MS  = 250;    // pause between those attempts
const uint32_t FP_RECONNECT_EVERY_MS = 5000;   // later: one retry every 5 s while missing


// ------------------------------------------------------
// Enrollment steps (2 captures)
// ------------------------------------------------------

enum class FpEnrollStep : uint8_t
{
    NONE,           // no enrollment started yet
    PLACE_FIRST,    // waiting for capture 1
    REMOVE,         // waiting for the finger to be lifted
    PLACE_SECOND,   // waiting for capture 2
    STORING,        // building + saving the template
    DONE,           // saved successfully
    FAILED          // mismatch, timeout or sensor error
};

// Called on every step change so M7 (UI) / M3 (admin)
// can show the message. Default prints to Serial.
typedef void (*FpEnrollCallback)(FpEnrollStep step, uint16_t slot);


// ------------------------------------------------------
// Core API (used by M1)
// ------------------------------------------------------

// Init the sensor. Returns false (in < 3 s) if absent.
bool    fpInit();

// true after a successful fpInit()
bool    fpIsReady();
bool    fpTryReconnect();   // retry a missing sensor (rate-limited); true once it answers

// Call once per loop(). Advances enrollment.
void    fpUpdate();

// IDLE poll: is a finger on the sensor right now?
// Always false while an enrollment is running.
bool    fpFingerDetected();

// Identify the finger. See return values above.
int16_t fpIdentify();

// Identify and fill M1's ScanResult.
// Returns true when a finger was detected.
bool    fpScan(ScanResult& out);

// Match confidence of the last successful identify
uint16_t fpLastConfidence();


// ------------------------------------------------------
// Enrollment / database API (used by M3 admin console)
// ------------------------------------------------------

// Start enrolling a slot (re-enrolling overwrites).
// Non-blocking: progress happens in fpUpdate().
bool    fpEnroll(uint16_t slot);

// Current / last enrollment step
FpEnrollStep fpEnrollStep();

// true while waiting for fingers or storing
bool    fpEnrollActive();

// Abort a running enrollment
void    fpEnrollCancel();

// Human-readable text for a step (for UI / Serial)
const char* fpStepText(FpEnrollStep step);

// Register the UI step callback (nullptr = default)
void    fpSetEnrollCallback(FpEnrollCallback cb);

// Delete one slot
bool    fpDelete(uint16_t slot);

// Number of stored templates (-1 on error)
int16_t fpCount();

// Is this slot enrolled?
bool    fpIsEnrolled(uint16_t slot);

// ENROLL ALL: no attendance scans between two enrollments (M3 sets it)
void    fpPauseScanning(bool paused);


// ------------------------------------------------------
// Serial command hook (called by M1 handleSimulation)
// ------------------------------------------------------
//
// Handles:  SCAN <n>                  (mock build only)
//           FP ENROLL <slot>
//           FP DELETE <slot>
//           FP COUNT
//           FP CANCEL
//           FP TEST                   (mock build only)
//
// Returns true if the line was an M2 command.

bool    fpHandleCommand(const char* line);


#if SIMULATION
// ------------------------------------------------------
// Mock-only helpers (self-test / M13 test harness)
// ------------------------------------------------------

// Simulate sensor plugged in / unplugged for fpInit()
void    fpSimSetSensorConnected(bool connected);

// Place finger n (0 = none, 99 = unknown)
void    fpSimPlaceFinger(int16_t finger);
int16_t fpSimGetTemplate(uint16_t slot);
void fpSimRestoreTemplate(uint16_t slot, int16_t finger);

// Runs the 6 M2 self-test cases. Returns true if all pass.
// Your mock enrolled fingers are restored afterwards.
bool    fpSelfTest();
#endif