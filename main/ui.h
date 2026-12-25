#pragma once

// ======================================================
// M7 - LCD / LED / BUZZER  (the student-facing UI)
// ======================================================
//
// Shows what the student sees and hears after each scan.
//
//   LCD   : 16x2 I2C (address LCD_I2C_ADDRESS, config.h)
//   LEDs  : green (GREEN_LED_PIN) / red (RED_LED_PIN)
//   Buzzer: BUZZER_PIN
//
// 9 screens (UIScreen, types.h):
//   1 BOOT  2 IDLE_CLOCK  3 CHECK_IN  4 CHECK_OUT  5 DUPLICATE
//   6 UNKNOWN_FINGER  7 STORAGE_SYNC_STATUS  8 ERROR_SCREEN
//   9 ENROLLMENT
//
// Sound : IN = 1 short beep, OUT = 2 short beeps,
//         error (unknown / error / storage full) = 1 long beep,
//         duplicate = silent (red LED only).
// LED   : green (IN / OUT) or red (everything else) for
//         FEEDBACK_DURATION_MS (1.5 s).
//
// Everything is NON-BLOCKING (millis only, no delay()).
// The LCD is written with a "changed characters only" diff,
// at most UI_FLUSH_CHARS_PER_CALL characters per uiUpdate(),
// so one loop() never spends more than ~15 ms on I2C.
//
// Serial commands (routed by M3's console):
//   UI TEST         run the 6 self-test cases
//   UI SHOW <1-9>   show screen n with demo data (5 s)
//   UI STATUS       LCD present? current screen
//
// Library needed: "LiquidCrystal I2C" (Frank de Brabander).
// Wokwi libraries.txt:  LiquidCrystal I2C
// ======================================================

#include <Arduino.h>
#include "config.h"
#include "types.h"


// ------------------------------------------------------
// Display geometry
// ------------------------------------------------------

const uint8_t  UI_COLS = 16;
const uint8_t  UI_ROWS = 2;

// Student names longer than this are cut (one LCD line)
const uint8_t  UI_NAME_MAX = 16;

// Idle screen, row 2: "Place finger" and "WiFi / queue" take turns
const uint32_t UI_IDLE_ALT_MS = 3000;


// ------------------------------------------------------
// Timing
// ------------------------------------------------------

// Buzzer patterns
const uint16_t UI_BEEP_SHORT_MS = 100;
const uint16_t UI_BEEP_GAP_MS   = 100;
const uint16_t UI_BEEP_LONG_MS  = 600;

// Max LCD characters written per uiUpdate() call
// (~1.5 ms each on a 100 kHz I2C bus -> about 12 ms)
const uint8_t  UI_FLUSH_CHARS_PER_CALL = 8;

// How often the idle clock / status screen is repainted
const uint32_t UI_REPAINT_MS = 100;

// How long the boot summary stays up after boot
const uint32_t UI_BOOT_HOLD_MS = 1200;

// How long "UI SHOW <n>" keeps a demo screen (screenshots)
const uint32_t UI_DEMO_HOLD_MS = 5000;


// ------------------------------------------------------
// Buzzer type
// ------------------------------------------------------

// Buzzer on / off
// 0 = NO buzzer: the code never touches BUZZER_PIN (D25 stays free);
//     feedback is the LCD + green / red LED only.
// 1 = buzzer connected to BUZZER_PIN.
#define UI_BUZZER_ENABLED   0

// Only used when UI_BUZZER_ENABLED is 1:
// 1 = tone on the pin (passive buzzer)
// 0 = plain digitalWrite (active buzzer)
#define UI_BUZZER_PASSIVE   0
const uint16_t UI_BUZZER_FREQ_HZ = 2000;


// ------------------------------------------------------
// Core API (used by M1)
// ------------------------------------------------------

// Init LCD, LEDs, buzzer and show the BOOT screen.
// Returns false if the LCD does not answer on I2C
// (the system keeps running without a display).
bool        uiInit(SystemHealth* health);

// Call once per loop(). Non-blocking.
void        uiUpdate();

// Call at the end of boot: shows "Modules OK: n/6",
// then goes to the idle clock.
void        uiBootDone();

// Show the result of one scan: screen + LED + sound.
// Call once, right after attProcess() fills the event.
void        uiShowResult(const AttendanceEvent& event);

// Generic error screen (2 short lines) + red LED + long beep
void        uiShowError(const char* line1, const char* line2);

// Two lines of information, LEDs off, back to idle after holdMs (ENROLL ALL)
void        uiShowNotice(const char* line1, const char* line2, uint32_t holdMs);

// Show one screen with demo data (UI SHOW <n>)
void        uiShowScreen(UIScreen screen);

// Screen currently on the display
UIScreen    uiCurrentScreen();


// ------------------------------------------------------
// Serial command hook (called by M3's console)
// ------------------------------------------------------
// Returns true if the line was a UI command.
bool        uiHandleCommand(const char* line);

// 6 cases. true if all pass. Safe on both builds.
// (The buzzer is muted during the test.)
bool        uiSelfTest();
