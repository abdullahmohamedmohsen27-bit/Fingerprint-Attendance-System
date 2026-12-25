#pragma once
#include <Arduino.h>
#include "config.h"

// ======================================================
// M6 SETTINGS  (the only file you edit for Wi-Fi / server)
// ======================================================

// ---- Wi-Fi ----
// Wokwi simulator: SSID "Wokwi-GUEST", empty password.
// Real board: put your own network here.
#define WIFI_SSID       "YOUR_WIFI_NAME"      // <-- type your 2.4 GHz Wi-Fi name
#define WIFI_PASSWORD   "YOUR_WIFI_PASSWORD"  // <-- type its password

// ---- Server (Google Apps Script web app) ----
// Paste the ".../exec" URL here when the server side exists.
// While it still says PASTE_, M6 connects to Wi-Fi but does not post.
#define SYNC_URL       "https://script.google.com/macros/s/YOUR_DEPLOYMENT_ID/exec"
#define SYNC_KEY        "CHANGE_ME"
#define DEVICE_ID       "ESP32-01"

// ---- Limits (from the M6 plan) ----
const uint8_t  SYNC_BATCH_MAX        = 20;       // events per POST
const uint32_t SYNC_HTTP_TIMEOUT_MS  = 8000;     // per request
const uint32_t PULL_INTERVAL_MS      = 300000;   // roster + settings every 5 min

// Existing from config.h (M1):
//   WIFI_RETRY_INTERVAL_MS = 15 s   Wi-Fi reconnect
//   SYNC_INTERVAL_MS       = 10 s   one POST per interval
