#pragma once
#include <Arduino.h>

// ======================================================
// M1 CONFIGURATION
// ======================================================

// 1 = simulation / Wokwi / mock fingerprint
// 0 = real hardware
#define SIMULATION 0


// ======================================================
// SERIAL
// ======================================================

#define USB_BAUD_RATE       115200
#define FINGERPRINT_BAUD    57600


// ======================================================
// ESP32 PINS
// ======================================================

// Fingerprint sensor R307 - Serial2 (TX/RX are CROSSED: match the R307 pin NAMES, not wire colours)
#define FINGERPRINT_RX_PIN  16   // RX2 = GPIO16  <-  R307 pin 3 TXD (sensor sends)
#define FINGERPRINT_TX_PIN  17   // TX2 = GPIO17  ->  R307 pin 4 RXD (sensor receives)

// I2C
#define I2C_SDA_PIN         21
#define I2C_SCL_PIN         22

// I2C addresses
#define RTC_I2C_ADDRESS     0x68
#define LCD_I2C_ADDRESS     0x27


// ======================================================
// FEEDBACK PINS
// ======================================================

#define GREEN_LED_PIN       26
#define RED_LED_PIN         27
#define BUZZER_PIN          25


// ======================================================
// TIMING
// ======================================================

// Maximum allowed loop time. The real R307 needs about 200 ms to answer
// each "is there a finger?" check, so the budget is 400 ms on the board.
const uint32_t MAX_LOOP_BUDGET_MS = 400;

// A slow-loop warning is printed at most once per this period
const uint32_t LOOP_WARN_EVERY_MS = 30000;

// How long feedback stays on screen
const uint32_t FEEDBACK_DURATION_MS = 1500;

// Wi-Fi retry interval
const uint32_t WIFI_RETRY_INTERVAL_MS = 15000;

// Background HTTPS sync interval
const uint32_t SYNC_INTERVAL_MS = 10000;

// Duplicate scan protection window
const uint32_t DUPLICATE_WINDOW_MS = 10000;


// ======================================================
// TIMEZONE
// ======================================================

// Egypt = UTC+2 normally.
// If your project handles DST differently, M3 can adjust it.
const int TIMEZONE_OFFSET_HOURS = 2;


// ======================================================
// STUDENT SETTINGS
// ======================================================

const uint16_t MAX_STUDENTS = 999;       // v5: R307 holds 1000 templates (ids 0..999); slot 0 unused


// ======================================================
// ATTENDANCE SETTINGS
// ======================================================

const uint32_t SCAN_TO_FEEDBACK_TARGET_MS = 2000;