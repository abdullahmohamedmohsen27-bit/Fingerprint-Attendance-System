#include <Arduino.h>
#include "config.h"
#include "types.h"
#include "fingerprint.h"    // M2 LINK
#include "rtc.h"            // M3 LINK
#include "admin.h"          // M3 LINK
#include "storage.h"
#include "attendance.h"     // M4 LINK
#include "sync.h"           // M6 LINK
#include "ui.h"             // M7 LINK

// ======================================================
// GLOBAL STATE
// ======================================================

MainState currentState = MainState::IDLE;

SystemHealth systemHealth;

AttendanceEvent currentEvent;

ScanResult currentScan;     // M2 LINK: filled by fpScan(), read by M4

uint32_t stateStartTime = 0;


// ======================================================
// HELPER
// ======================================================

void changeState(MainState newState)
{
    currentState = newState;
    stateStartTime = millis();
}


// ======================================================
// MODULE INITIALIZATION
// ======================================================

bool initUI()
{
    Serial.println("[M7] UI initialization...");

    // M7 LINK: LCD + LEDs + buzzer. false = no LCD found
    // (the system keeps running without a display).
    return uiInit(&systemHealth);
}


bool initStorage()
{
    Serial.println("[M5] Storage initialization...");

    return storeInit();
}


bool initRTC()
{
    Serial.println("[M3] RTC initialization...");

    return rtcInit();       // M3 LINK
}


bool initFingerprint()
{
    Serial.println("[M2] Fingerprint initialization...");

    return fpInit();        // M2 LINK
}


bool initAdmin()
{
    Serial.println("[M3] Admin console initialization...");

    return adminInit(&systemHealth);    // M3 LINK
}


bool initWiFiSync()
{
    Serial.println("[M6] Wi-Fi / Sync initialization...");

    // M6 LINK: starts Wi-Fi without waiting. Always true:
    // no Wi-Fi must never stop the boot.
    return syncInit(&systemHealth);
}


// ======================================================
// BOOT HELPER
// ======================================================

void reportModuleResult(
    const char* moduleName,
    bool result,
    ModuleState& moduleState)
{
    if (result)
    {
        moduleState = ModuleState::OK;

        Serial.print("[OK] ");
        Serial.println(moduleName);
    }
    else
    {
        moduleState = ModuleState::FAILED;

        Serial.print("[ERROR] ");
        Serial.print(moduleName);
        Serial.println(" initialization failed.");

        // IMPORTANT:
        // Do NOT stop the system here.
        // M1 must continue booting.
    }
}


// ======================================================
// BOOT SEQUENCE
// ======================================================

void bootSystem()
{
    Serial.println();
    Serial.println("================================");
    Serial.println(" Fingerprint Attendance System ");
    Serial.println("           M1 CORE              ");
    Serial.println("================================");

    systemHealth.bootTime = millis();

    // -------------------------------
    // M7 UI
    // -------------------------------

    bool uiOK = initUI();

    reportModuleResult(
        "UI",
        uiOK,
        systemHealth.modules.ui
    );


    // -------------------------------
    // M5 STORAGE
    // -------------------------------

    bool storageOK = initStorage();

    reportModuleResult(
        "Storage",
        storageOK,
        systemHealth.modules.storage
    );


    // -------------------------------
    // M3 RTC
    // -------------------------------

    bool rtcOK = initRTC();

    reportModuleResult(
        "RTC",
        rtcOK,
        systemHealth.modules.rtc
    );


    // -------------------------------
    // M2 FINGERPRINT
    // -------------------------------

    bool fingerprintOK = initFingerprint();

    reportModuleResult(
        "Fingerprint",
        fingerprintOK,
        systemHealth.modules.fingerprint
    );


    // -------------------------------
    // M3 ADMIN
    // -------------------------------

    bool adminOK = initAdmin();
    if (storageOK && !storeLoadRoster()) {
        systemHealth.modules.storage = ModuleState::FAILED;
        Serial.println("[M5] Roster restore failed");
    }

    reportModuleResult(
        "Admin",
        adminOK,
        systemHealth.modules.admin
    );


    // -------------------------------
    // M6 WIFI / SYNC
    // -------------------------------

    bool wifiOK = initWiFiSync();

    reportModuleResult(
        "WiFi / Sync",
        wifiOK,
        systemHealth.modules.wifi
    );


    // -------------------------------
    // M4 ATTENDANCE (after M5 storage is ready)
    // -------------------------------

    attInit();              // M4 LINK: restores who is IN after a reboot

    uiBootDone();           // M7 LINK: boot summary, then idle clock


    // -------------------------------
    // BOOT COMPLETE
    // -------------------------------

    systemHealth.bootCompleted = true;

    Serial.println();
    Serial.println("================================");
    Serial.println(" Boot completed.");
    Serial.println(" System is ready.");
    Serial.println("================================");

    changeState(MainState::IDLE);
}


// ======================================================
// NON-BLOCKING MODULE POLLING
// ======================================================

void pollAdmin()
{
    // M3 LINK: Serial console (also routes SCAN / FP to M2)
    adminPoll();

    // M3 LINK: NTP sync progress
    rtcUpdate();
}


void pollWiFiSync()
{
    // M6 LINK: Wi-Fi reconnect + HTTPS sync. Never blocks the loop.
    syncUpdate();
}


void updateUI()
{
    // M7 LINK: LCD diff-flush, LED timeout, buzzer pattern.
    // Non-blocking.
    uiUpdate();
}


// ======================================================
// SIMULATION INPUT
// ======================================================

// M13 LINK: scripted scan playback - SIM LIST / PLAY / TEST / STOP (SIMULATION builds only)
#include "sim_script.h"

void handleSimulation()
{
    // M3 LINK: Serial input now belongs to the admin console
    // (pollAdmin -> adminPoll). It passes SCAN <n> and FP ...
    // lines to M2, so nothing is needed here any more.
#if SIMULATION
    simUpdate();            // M13 LINK: places the next scripted touch when the machine is IDLE
#endif
}


// ======================================================
// STATE: IDLE
// ======================================================

void handleIdle()
{
    /*
       In IDLE:

       - wait for fingerprint
       - admin console can still be used
       - Wi-Fi sync continues
       - UI continues

       M2 will provide the real fingerprint detection.
    */

    // M2 LINK
    if (fpFingerDetected())
    {
        changeState(MainState::SCAN);
    }
}


// ======================================================
// STATE: SCAN
// ======================================================

void handleScan()
{
    /*
       M2 identifies the fingerprint.

       Example:

       slot = fingerprintIdentify();

       if slot >= 1:
           known student

       if slot == -1:
           unknown finger
    */

    // M2 LINK
    fpScan(currentScan);

    systemHealth.lastScanTime = currentScan.timestamp;

    if (!currentScan.detected)
    {
        // finger lifted before we could read it
        changeState(MainState::IDLE);
        return;
    }

    if (currentScan.known)
    {
        Serial.print("[M2] Match: slot ");
        Serial.print((int)currentScan.slot);
        Serial.print("  confidence ");
        Serial.println((int)fpLastConfidence());
    }
    else if (currentScan.slot == FP_UNKNOWN)
    {
        Serial.println("[M2] Unknown finger");
    }
    else
    {
        Serial.println("[M2] Sensor error during scan");
    }

    changeState(MainState::PROCESS);
}


// ======================================================
// STATE: PROCESS
// ======================================================

void handleProcess()
{
    /*
       M4 receives the identified student
       and decides:

       IN
       OUT
       DUPLICATE
       UNKNOWN
       STORAGE_FULL
       ERROR
    */

    // M4 LINK: decide + log. Fills currentEvent
    // (status, eventId, epoch, slot) for M7 to show.
    attProcess(currentScan, currentEvent);

    // M7 LINK: screen + LED + sound for this result
    uiShowResult(currentEvent);

    changeState(MainState::FEEDBACK);
}


// ======================================================
// STATE: FEEDBACK
// ======================================================

void handleFeedback()
{
    uint32_t now = millis();

    if (now - stateStartTime >= FEEDBACK_DURATION_MS)
    {
        changeState(MainState::IDLE);
    }
}


// ======================================================
// MAIN STATE MACHINE
// ======================================================

void updateStateMachine()
{
    switch (currentState)
    {
        case MainState::IDLE:
            handleIdle();
            break;

        case MainState::SCAN:
            handleScan();
            break;

        case MainState::PROCESS:
            handleProcess();
            break;

        case MainState::FEEDBACK:
            handleFeedback();
            break;

        case MainState::ERROR:
            // Error state should also remain non-blocking.
            break;

        case MainState::ADMIN:
            // Admin handling is performed by M3.
            break;
    }
}


// ======================================================
// SETUP
// ======================================================

void setup()
{
    Serial.begin(USB_BAUD_RATE);

    delay(10);

    Serial.println();
    Serial.println("M1 starting...");

    // v6: the lists of 999 students live on the heap, taken here (biggest first) before Wi-Fi starts.
#if !SIMULATION
    uint32_t freeBefore = ESP.getFreeHeap(), blockBefore = ESP.getMaxAllocHeap();
#endif
    bool memA = adminMemOk(), memB = attMemOk(), memC = storeMemOk();
#if !SIMULATION
    Serial.printf("[M1] Memory before the lists: %u KB free, largest block %u KB\n", (unsigned)(freeBefore / 1024), (unsigned)(blockBefore / 1024));
    Serial.printf("[M1] Memory after the lists:  %u KB free, largest block %u KB\n", (unsigned)(ESP.getFreeHeap() / 1024), (unsigned)(ESP.getMaxAllocHeap() / 1024));
#endif
    if (!memA || !memB || !memC)
    {
        Serial.printf("[M1] NOT ENOUGH MEMORY for the student lists (students %s, states %s, cache %s) - send this screen\n",
                      memA ? "ok" : "FAILED", memB ? "ok" : "FAILED", memC ? "ok" : "FAILED");
        for (;;) delay(1000);
    }

    systemHealth.bootCompleted = false;

    bootSystem();
}


// ======================================================
// MAIN LOOP
// ======================================================

void loop()
{
    uint32_t loopStart = millis();


    // ---------------------------------------------
    // Background modules
    // ---------------------------------------------

    pollAdmin();

    pollWiFiSync();

    updateUI();

    handleSimulation();

    fpUpdate();             // M2 LINK: advances enrollment

    // M2: a sensor that was not ready at boot is retried every 5 s
    if (!fpIsReady() && fpTryReconnect())
        systemHealth.modules.fingerprint = ModuleState::OK;


    // ---------------------------------------------
    // Main state machine
    // ---------------------------------------------

    updateStateMachine();


    // ---------------------------------------------
    // Measure loop duration
    // ---------------------------------------------

    uint32_t loopDuration = millis() - loopStart;

    systemHealth.lastLoopDuration = loopDuration;


    // ---------------------------------------------
    // FST-1 monitoring
    // ---------------------------------------------

    if (loopDuration > MAX_LOOP_BUDGET_MS)
    {
        static uint32_t lastWarnMs = 0;
        static uint32_t slowLoops  = 0;
        static bool     warnedOnce = false;
        slowLoops++;
        uint32_t now = millis();
        if (!warnedOnce || now - lastWarnMs >= LOOP_WARN_EVERY_MS)
        {
            Serial.print("[WARNING] Loop took ");
            Serial.print(loopDuration);
            Serial.print(" ms (");
            Serial.print(slowLoops);
            Serial.println(" slow loop(s) since the last warning)");
            slowLoops  = 0;
            lastWarnMs = now;
            warnedOnce = true;
        }
    }
}