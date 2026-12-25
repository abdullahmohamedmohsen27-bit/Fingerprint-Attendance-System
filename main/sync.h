#pragma once

// ======================================================
// M6 - Wi-Fi + HTTPS SYNC
// ======================================================
//
// Sends saved scans (M5 queue) to the server and removes
// each one from the queue only after the server confirms it.
//
//   syncInit()    start Wi-Fi (never blocks, never fails boot)
//   syncUpdate()  call every loop(); never blocks the loop
//
// Rules
//   - Wi-Fi connect is non-blocking, retried every 15 s.
//   - Every 10 s: up to 20 events in ONE POST.
//   - The HTTPS request runs in its own task, so a slow
//     server cannot stall scanning. Storage is only touched
//     from loop(), never from that task.
//   - Server answers {"ok":true,"ack":[ids...]}.
//     Only ids in "ack" go to storeAck(). No ack = kept.
//     Event ids are unique, so a resend is harmless
//     (the server ignores an id it already has).
//   - At first connect and every 5 min: pull roster +
//     settings (see "SERVER CONTRACT" in sync.cpp).
//
// Serial commands (routed by M3's console):
//   WIFI STATUS   connection, queue, last sync
//   WIFI HELLO    one "hello" POST (creates a row in Device_Log)
//   WIFI NOW      sync + pull immediately
//   WIFI PULL     roster + settings now
//   WIFI OFF/ON   simulate no Wi-Fi
//   WIFI TEST     7 self-test cases with a mock server
// ======================================================

#include <Arduino.h>
#include "config.h"
#include "types.h"

bool syncInit(SystemHealth* health);
void syncUpdate();
bool syncWifiConnected();

// true if the line was a WIFI command
bool syncHandleCommand(const char* line);

// 7 cases, mock server, own test storage. true if all pass.
bool syncSelfTest();
