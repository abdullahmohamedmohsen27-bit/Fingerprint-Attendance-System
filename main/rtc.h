#pragma once

// ======================================================
// M3 - CLOCK (DS3231 + mock)
// ======================================================
//
// Real clock : DS3231 on I2C (SDA 21, SCL 22, address 0x68),
//              talked to directly with Wire - no extra library.
// Mock clock : used when SIMULATION == 1. Starts at the
//              time the sketch was compiled.
//
// Time rules (everyone uses these):
//   - rtcNow() returns UTC epoch seconds (since 1970-01-01).
//     Store THIS number in logs (AttendanceEvent.epoch).
//   - Show time with rtcFormat...(). They add
//     TIMEZONE_OFFSET_HOURS from config.h (local time).
//   - SETTIME is typed in LOCAL time.
//   - rtcNow() never goes backwards (except after SETTIME).
//
// All functions are non-blocking except rtcInit().
// ======================================================

#include <Arduino.h>
#include "config.h"


// Broken-down date/time (no timezone applied)
struct RtcDateTime
{
    uint16_t year;     // 1970 .. 2105
    uint8_t  month;    // 1 .. 12
    uint8_t  day;      // 1 .. 31
    uint8_t  hour;     // 0 .. 23
    uint8_t  minute;   // 0 .. 59
    uint8_t  second;   // 0 .. 59
};


// SETTIME accepts local years in this range
const uint16_t RTC_MIN_YEAR = 2020;
const uint16_t RTC_MAX_YEAR = 2099;

// How often the real DS3231 is read (between reads the
// time is counted with millis())
const uint32_t RTC_REFRESH_MS = 1000;

// NTP gives up after this long
const uint32_t RTC_NTP_TIMEOUT_MS = 10000;

// Buffer sizes for the format functions (incl. '\0')
const size_t RTC_DATETIME_LEN = 20;   // "YYYY-MM-DD HH:MM:SS"
const size_t RTC_DATE_LEN     = 11;   // "YYYY-MM-DD"
const size_t RTC_TIME_LEN     = 9;    // "HH:MM:SS"


// ------------------------------------------------------
// Core API
// ------------------------------------------------------

// Start I2C + DS3231. Returns false if the chip does not
// answer; the clock then keeps running in software.
bool     rtcInit();

// Call once per loop(). Handles NTP sync.
void     rtcUpdate();

// Current time, UTC epoch seconds. Never goes backwards.
uint32_t rtcNow();

// Set the clock (UTC epoch). Clears the lost-power flag.
bool     rtcSet(uint32_t utcEpoch);

// DS3231 found at boot?
bool     rtcIsPresent();

// true if the DS3231 lost power (battery) and the time
// is wrong until SETTIME / SYNC
bool     rtcLostPower();

// true when the time can be trusted for attendance logs
bool     rtcTimeValid();


// ------------------------------------------------------
// Formatting / parsing (local time, for UI and admin)
// ------------------------------------------------------

void     rtcFormat(uint32_t utcEpoch, char* buf, size_t len);      // YYYY-MM-DD HH:MM:SS
void     rtcFormatDate(uint32_t utcEpoch, char* buf, size_t len);  // YYYY-MM-DD
void     rtcFormatTime(uint32_t utcEpoch, char* buf, size_t len);  // HH:MM:SS

// Parse "YYYY-MM-DD HH:MM:SS" (local) strictly.
// Checks month lengths and leap years.
bool     rtcParse(const char* text, uint32_t& utcEpoch);


// ------------------------------------------------------
// Pure helpers (no timezone)
// ------------------------------------------------------

uint32_t rtcToEpoch(const RtcDateTime& dt);
void     rtcFromEpoch(uint32_t epoch, RtcDateTime& dt);
bool     rtcIsLeapYear(uint16_t year);
uint8_t  rtcDaysInMonth(uint16_t year, uint8_t month);


// ------------------------------------------------------
// NTP (optional, needs Wi-Fi from M6)
// ------------------------------------------------------

// Starts a sync. false if Wi-Fi is not connected.
bool     rtcNtpStart();

// true while waiting for the NTP answer
bool     rtcNtpActive();


#if SIMULATION
// ------------------------------------------------------
// Mock-only helpers (self-test)
// ------------------------------------------------------

void     rtcSimSetPresent(bool present);   // chip plugged in?
void     rtcSimPowerLoss();                // battery removed
void     rtcSimAdvance(int32_t seconds);   // move mock chip time
#endif
