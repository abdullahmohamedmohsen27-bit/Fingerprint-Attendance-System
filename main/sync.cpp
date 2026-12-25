// ======================================================
// M6 - Wi-Fi + HTTPS SYNC
// ======================================================
//
// SERVER CONTRACT (what the Apps Script must answer)
// --------------------------------------------------
// All replies are JSON with HTTP 200.
//
// 1) POST  (body = JSON)
//    {"key":"..","device":"..","events":[
//        {"id":"E1796292000-5","slot":5,"uid":202600001,
//         "epoch":1796292000,"status":"IN"}, ... up to 20 ]}
//    reply  {"ok":true,"ack":["E1796292000-5", ...]}
//    wrong key -> {"ok":false,"error":".."}   (no ack)
//    The server must ignore an id it already stored, but
//    still list it in "ack".
//
// 2) POST hello  {"key":"..","device":"..","hello":true}
//    reply {"ok":true}   (server adds a HELLO row to Device_Log)
//
// 3) GET  <url>?action=pull&key=..&device=..
//    reply {"ok":true,
//           "roster":[{"slot":1,"uid":202600001,"group":"G1","name":"Ali"}],
//           "settings":{"duplicateWindowSec":10}}
//    Roster: the Students tab is the class list. A slot the
//    board does not know yet is CREATED from it (name, ID,
//    group, no fingerprint: ENROLL ALL adds the fingers).
//    A slot that changes to another student loses its old
//    fingerprint. Students are never deleted from here
//    (DELETE <slot> on the board does that).
//    Settings: only duplicateWindowSec (1..3600).
// ======================================================

#include "sync.h"
#include "sync_config.h"
#include "storage.h"
#include "admin.h"
#include "attendance.h"
#include "rtc.h"
#include "fingerprint.h"    // M2 LINK: a slot that changes student loses its old fingerprint
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>


// ArduinoJson 6 and 7 both work
#if defined(ARDUINOJSON_VERSION_MAJOR) && ARDUINOJSON_VERSION_MAJOR >= 7
  #define SYNC_DOC(name, cap) JsonDocument name
#else
  #define SYNC_DOC(name, cap) DynamicJsonDocument name(cap)
#endif


// ======================================================
// TRANSPORT  (real HTTPS task, or the mock in the self-test)
// ======================================================

enum class SyncOp : uint8_t { HELLO, POST, PULL };

struct SyncTransport
{
    // start a request; false if one is already running
    bool (*begin)(SyncOp op, const String& body);

    // 0 = still running, >0 = HTTP status, -1 = failed / timeout
    int  (*poll)(String& response);
};


// ---------------- real transport ----------------

static volatile uint8_t httpState = 0;      // 0 idle, 1 requested, 2 done
static SyncOp           httpOp    = SyncOp::POST;
static String           httpBody;
static String           httpResp;
static volatile int     httpCode  = -1;
static TaskHandle_t     httpTask  = nullptr;


static const uint16_t SYNC_PULL_TIMEOUT_MS = 20000;       // v6.4: a pull page reads 4 tabs in the Sheet: give it time

// v6.4b: what went wrong in the last request, printed by markFail()
static String httpWhy;

static int doRequest(SyncOp op, const String& body, String& out)
{
    String url = SYNC_URL;
    bool isPull = (op == SyncOp::PULL);
    uint32_t t0 = millis();
    httpWhy = "";

    if (isPull)
    {
        url += "?action=pull&key=";
        url += SYNC_KEY;
        url += "&device=";
        url += DEVICE_ID;
        if (body.length()) { url += "&"; url += body; }      // one page of the list, "from=21&max=20"
    }

    // Step 1: Apps Script runs doGet()/doPost() on this request and answers
    // 302 -> a script.googleusercontent.com URL that holds the reply.
    // v6.4b: the PULL now follows that redirect by hand too, with a fresh
    // connection, exactly as the POST (which works on the real board).
    String location;
    int code;
    {
        WiFiClientSecure client;
        client.setInsecure();                       // no certificate check (project decision)
        HTTPClient http;
        http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
        http.setTimeout(SYNC_PULL_TIMEOUT_MS);
        http.setConnectTimeout(10000);
        const char* keys[] = { "Location" };
        http.collectHeaders(keys, 1);
        if (!http.begin(client, url)) { httpWhy = "bad URL"; return -1; }
        if (isPull) code = http.GET();
        else { http.addHeader("Content-Type", "application/json"); code = http.POST(body); }
        if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308)
            location = http.header("Location");
        else if (code > 0)
            out = http.getString();
        else
            httpWhy = String("step 1 (script.google.com): ") + HTTPClient::errorToString(code);
        http.end();
    }

    if (location.length() == 0)
    {
        if (code > 0 && code != 200) httpWhy = String("step 1 answered HTTP ") + code;
        httpWhy += String(", ") + (millis() - t0) + " ms";
        return (code > 0) ? code : -1;
    }

    // Step 2: a clean GET of the reply. v6.4c: up to 3 tries, 1.5 s apart -
    // on the real board the first connection to googleusercontent.com was
    // refused once right after step 1 (the step-1 connection still closing).
    for (uint8_t attempt = 1; attempt <= 3; attempt++)
    {
        vTaskDelay(pdMS_TO_TICKS(attempt == 1 ? 300 : 1500));
        WiFiClientSecure client2;
        client2.setInsecure();
        HTTPClient get;
        get.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
        get.setTimeout(SYNC_PULL_TIMEOUT_MS);
        get.setConnectTimeout(10000);
        if (!get.begin(client2, location)) { httpWhy = "bad reply URL"; return -1; }
        code = get.GET();
        if (code > 0) out = get.getString();
        else
        {
            char tls[100] = "";
            client2.lastError(tls, sizeof(tls));
            httpWhy = String("step 2 (googleusercontent.com) try ") + attempt + ": " + HTTPClient::errorToString(code);
            if (tls[0]) httpWhy += String(" [") + tls + "]";
        }
        get.end();
        if (code > 0) break;
    }
    httpWhy += String(httpWhy.length() ? ", " : "") + (millis() - t0) + " ms, " + out.length() + " bytes";
    return (code > 0) ? code : -1;
}


static void httpWorker(void*)
{
    for (;;)
    {
        if (httpState == 1)
        {
            httpCode = doRequest(httpOp, httpBody, httpResp);
            __sync_synchronize();
            httpState = 2;
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}


static bool realBegin(SyncOp op, const String& body)
{
    if (httpState != 0) return false;

    if (httpTask == nullptr)
    {
        xTaskCreatePinnedToCore(httpWorker, "m6http", 12288, nullptr, 1, &httpTask, 0);

        if (httpTask == nullptr) return false;
    }

    httpOp   = op;
    httpBody = body;
    httpResp = "";
    httpCode = -1;
    __sync_synchronize();
    httpState = 1;

    return true;
}


static int realPoll(String& out)
{
    if (httpState != 2) return 0;

    __sync_synchronize();
    out = httpResp;
    int code = httpCode;
    httpState = 0;

    return code;
}


static const SyncTransport realTransport = { realBegin, realPoll };


// ======================================================
// STATE
// ======================================================

static SystemHealth*         health = nullptr;
static const SyncTransport*  tp     = &realTransport;

// Time source (the self-test replaces it with a fake clock)
static bool     useFakeClock = false;
static uint32_t fakeNow      = 0;
static bool     inSelfTest   = false;
static const char* keyOverride = nullptr;       // self-test: wrong key

static uint32_t nowMs() { return useFakeClock ? fakeNow : millis(); }

// Wi-Fi
static bool     wifiWanted    = true;           // false after WIFI OFF
static bool     wasConnected  = false;
static uint32_t lastWifiTry   = 0;
static int8_t   forceWifi     = -1;             // self-test: -1 real, 0 off, 1 on

// Sync engine
enum : uint8_t { BUSY_NONE = 0, BUSY_HELLO, BUSY_POST, BUSY_PULL };

struct Engine
{
    uint8_t  busy;
    bool     triedSync;
    uint32_t lastSyncTry;
    bool     syncNow;
    bool     helloNow;
    bool     pullNow;
    bool     pullTried;
    bool     pullOK;
    uint32_t lastPullTry;
    String   sent[SYNC_BATCH_MAX];
    uint8_t  sentCount;
    uint32_t failStreak;
    bool     everOk;
    uint32_t lastOk;
    bool     warnedNoUrl;
    uint16_t lastRejected;      // roster entries refused in the last pull
    uint16_t lastAdded;         // students created by the last pull
    uint16_t lastChanged;       // v5: students created or updated by the last pull (all pages)
    uint16_t pullFrom;          // v5: next page starts at this slot (0 = no pull in progress)
    uint8_t  pullPages;         // v5: pages read in this pull
};

static Engine eng;

// v5: students per roster page (999 students = 25 pages). Here, not in sync_config.h,
// so your old sync_config.h (Wi-Fi name / password) can be kept as it is.
static const uint8_t SYNC_PULL_PAGE = 20;                 // v6.4: 40 -> 20 (about 2 KB per answer, as the old pull)


static void resetEngine()
{
    eng.busy        = BUSY_NONE;
    eng.triedSync   = false;
    eng.lastSyncTry = 0;
    eng.syncNow     = false;
    eng.helloNow    = false;
    eng.pullNow     = false;
    eng.pullTried   = false;
    eng.pullOK      = false;
    eng.lastPullTry = 0;
    for (uint8_t i = 0; i < SYNC_BATCH_MAX; i++) eng.sent[i] = "";
    eng.sentCount   = 0;
    eng.failStreak  = 0;
    eng.everOk      = false;
    eng.lastOk      = 0;
    eng.warnedNoUrl = false;
    eng.lastRejected = 0;
    eng.lastAdded    = 0;
    eng.lastChanged  = 0;
    eng.pullFrom     = 0;
    eng.pullPages    = 0;
}


static bool urlConfigured()
{
    return inSelfTest || strstr(SYNC_URL, "PASTE_") == nullptr;
}


// ======================================================
// WI-FI  (non-blocking)
// ======================================================

static void wifiBegin()
{
    WiFi.mode(WIFI_STA);

    // v6.3: the zip's sync_config.h has placeholders - say so instead of trying forever
    if (strcmp(WIFI_SSID, "YOUR_WIFI_NAME") == 0)
    {
        Serial.println("[M6] Wi-Fi name is not set: type it in sync_config.h lines 12-13, then upload again");
    }

#if SIMULATION
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD, 6);        // Wokwi-GUEST uses channel 6
#else
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
#endif
}


bool syncWifiConnected()
{
    if (forceWifi >= 0) return forceWifi == 1;

    return WiFi.status() == WL_CONNECTED;
}


static void wifiUpdate(uint32_t now)
{
    if (forceWifi >= 0 || !wifiWanted) return;

    bool up = (WiFi.status() == WL_CONNECTED);

    // STATUS must show the real link state (M1's boot marks the
    // module OK because syncInit() returns true)
    if (health) health->modules.wifi = up ? ModuleState::OK : ModuleState::FAILED;

    if (up && !wasConnected)
    {
        wasConnected = true;

        if (health) health->modules.wifi = ModuleState::OK;

        Serial.print("[M6] Wi-Fi connected, IP ");
        Serial.println(WiFi.localIP());

        // M3 LINK: the clock may be wrong after a battery loss
        if (!rtcTimeValid()) rtcNtpStart();
    }
    else if (!up && wasConnected)
    {
        wasConnected = false;

        if (health) health->modules.wifi = ModuleState::FAILED;

        Serial.println("[M6] Wi-Fi lost - will retry");
        lastWifiTry = now;
    }

    if (!up && (now - lastWifiTry) >= WIFI_RETRY_INTERVAL_MS)
    {
        lastWifiTry = now;

        // v6.3: why the last try failed (shown before the next one)
        wl_status_t st = WiFi.status();
        if (st == WL_NO_SSID_AVAIL)
        {
            Serial.print("[M6] Wi-Fi \"");
            Serial.print(WIFI_SSID);
            Serial.println("\" not found - wrong name, 5 GHz only, or too far (type WIFI SCAN to see the 2.4 GHz networks)");
        }
        else if (st == WL_CONNECT_FAILED)
        {
            Serial.println("[M6] Wi-Fi refused the connection - check the password in sync_config.h (capital letters count)");
        }

        Serial.print("[M6] Wi-Fi connecting to \"");
        Serial.print(WIFI_SSID);
        Serial.println("\"...");

        WiFi.disconnect();
        wifiBegin();
    }
}


// ======================================================
// BUILDING AND READING MESSAGES
// ======================================================

static const char* activeKey()
{
    return keyOverride ? keyOverride : SYNC_KEY;
}


static String bodyHello()
{
    String b = "{\"key\":\"";
    b += activeKey();
    b += "\",\"device\":\"";
    b += DEVICE_ID;
    b += "\",\"hello\":true}";
    return b;
}


static String bodyEvents(const AttendanceEvent* ev, uint16_t n)
{
    String b;
    b.reserve(120 + (size_t)n * 100);

    b  = "{\"key\":\"";
    b += activeKey();
    b += "\",\"device\":\"";
    b += DEVICE_ID;
    b += "\",\"events\":[";

    for (uint16_t i = 0; i < n; i++)
    {
        const StudentRecord* who = adminGetStudent(ev[i].slot);

        if (i) b += ",";

        // ids are "E<digits>-<slot>": nothing to escape
        b += "{\"id\":\"";
        b += ev[i].eventId;
        b += "\",\"slot\":";
        b += (int)ev[i].slot;
        b += ",\"uid\":";
        b += (unsigned long)(who ? who->uid : 0);
        b += ",\"epoch\":";
        b += (unsigned long)ev[i].epoch;
        b += ",\"status\":\"";
        b += (ev[i].status == AttendanceStatus::ATT_IN) ? "IN" : "OUT";
        b += "\"}";
    }

    b += "]}";

    return b;
}


// ---------- roster ----------

static bool safeText(const char* s, size_t maxLen)
{
    size_t n = strlen(s);

    if (n == 0 || n > maxLen) return false;

    for (size_t i = 0; i < n; i++)
    {
        unsigned char c = (unsigned char)s[i];

        if (c < 0x20 || c == 0x7F || c == ',' || c == '"') return false;
    }

    return true;
}


// Brings the board's student list in line with the Students tab.
// Creates slots it does not know yet, updates changed ones. Returns how many changed.
static uint16_t applyRoster(JsonArray roster)
{
    uint16_t changed = 0;                // lastRejected / lastAdded add up over the pages of one pull

    for (JsonVariant item : roster)
    {
        int slot = item["slot"] | 0;

        if (slot < 1 || slot > MAX_STUDENTS) { eng.lastRejected++; continue; }

        const StudentRecord* cur = adminGetStudent((uint16_t)slot);

        JsonVariant uidV = item["uid"];
        uint32_t uid = uidV.is<const char*>() ? (uint32_t)strtoul(uidV.as<const char*>(), nullptr, 10)
                                              : uidV.as<uint32_t>();
        const char* group = item["group"] | "";
        const char* name  = item["name"]  | "";

        if (uid == 0 || uid > ADMIN_UID_MAX ||
            !safeText(group, ADMIN_GROUP_MAX) || !safeText(name, ADMIN_NAME_MAX))
        {
            eng.lastRejected++;
            continue;
        }

        if (cur != nullptr && cur->uid == uid && cur->group == decltype(cur->group)(group) && cur->name == decltype(cur->name)(name)) continue;   // v6.5: compare as stored (shortened)

        // A college ID may belong to one student only
        bool idTaken = false;

        for (uint16_t other = 1; other <= MAX_STUDENTS && !idTaken; other++)
        {
            const StudentRecord* o = (other != slot) ? adminGetStudent(other) : nullptr;

            if (o != nullptr && o->uid == uid) idTaken = true;
        }

        if (idTaken)
        {
            Serial.print("[M6] Pull: slot ");
            Serial.print(slot);
            Serial.println(" refused - that college ID belongs to another student");
            eng.lastRejected++;
            continue;
        }

        bool created   = (cur == nullptr);
        bool newPerson = !created && cur->uid != uid;      // the slot now belongs to someone else

        // The old student's fingerprint must never count for the new one.
        // Without the sensor this cannot be checked: try again at the next pull.
        if (newPerson && !fpIsReady())
        {
            Serial.print("[M6] Pull: slot ");
            Serial.print(slot);
            Serial.println(" changes student - postponed until the fingerprint sensor answers");
            eng.lastRejected++;
            continue;
        }

        StudentRecord old = created ? StudentRecord() : *cur;
        StudentRecord rec = old;
        rec.slot   = (uint16_t)slot;
        rec.uid    = uid;
        rec.group  = group;
        rec.name   = name;
        rec.active = true;
        if (created)   rec.enrolled = fpIsEnrolled((uint16_t)slot);   // M2 LINK
        if (newPerson) rec.enrolled = false;

        if (!adminPutStudent(rec)) { eng.lastRejected++; continue; }

        if (!storeSaveStudent(rec))                 // M5 LINK: keep flash and RAM equal
        {
            if (created) adminClearStudent((uint16_t)slot);
            else         adminPutStudent(old);
            eng.lastRejected++;
            continue;
        }

        if (newPerson)
        {
            if (fpIsEnrolled((uint16_t)slot)) fpDelete((uint16_t)slot);       // M2 LINK: old finger removed
            attResetSlot((uint16_t)slot);                                     // M4 LINK: starts fresh
            Serial.print("[M6] Pull: slot ");
            Serial.print(slot);
            Serial.print(" is now ");
            Serial.print(name);
            Serial.println(" - old fingerprint removed, needs ENROLL");
        }

        if (created)
        {
            attResetSlot((uint16_t)slot);
            eng.lastAdded++;
        }

        changed++;
    }

    return changed;
}


// ======================================================
// FINISHING A REQUEST
// ======================================================

static void markFail(const char* what, int code)
{
    eng.failStreak++;

    Serial.print("[M6] ");
    Serial.print(what);

    if (code < 0) Serial.print(" failed (timeout / no connection)");
    else { Serial.print(" failed, HTTP "); Serial.print(code); }

    Serial.println(" - will retry");
#if !SIMULATION
    // v6.4b: the reason, so a screenshot tells us what to fix
    Serial.printf("[M6]   why: %s | Wi-Fi signal %d dBm | free memory %u KB, largest block %u KB\n",
                  httpWhy.c_str(), (int)WiFi.RSSI(), (unsigned)(ESP.getFreeHeap() / 1024), (unsigned)(ESP.getMaxAllocHeap() / 1024));
#endif
}


static void finishPost(int code, const String& resp)
{
    if (code != 200) { markFail("POST", code); return; }

    SYNC_DOC(doc, 4096);

    if (deserializeJson(doc, resp))
    {
        eng.failStreak++;
        Serial.println("[M6] Server reply is not valid JSON - events kept");
        return;
    }

    if (!(doc["ok"] | false))
    {
        eng.failStreak++;
        Serial.print("[M6] Server refused the batch (");
        Serial.print((const char*)(doc["error"] | "no reason"));
        Serial.println(") - events kept");
        return;
    }

    JsonArray ack = doc["ack"].as<JsonArray>();

    String   ids[SYNC_BATCH_MAX];
    uint16_t n = 0;

    // only ids we really sent and the server really confirmed
    for (uint8_t i = 0; i < eng.sentCount; i++)
    {
        for (JsonVariant v : ack)
        {
            const char* s = v.as<const char*>();

            if (s && eng.sent[i] == s) { ids[n++] = eng.sent[i]; break; }
        }
    }

    if (n == 0)
    {
        eng.failStreak++;
        Serial.println("[M6] Server confirmed nothing - events kept");
        return;
    }

    if (!storeAck(ids, n))                          // M5 LINK
    {
        eng.failStreak++;
        Serial.println("[M6] Could not remove confirmed events - they stay queued (server ignores repeats)");
        return;
    }

    eng.failStreak = 0;
    eng.everOk     = true;
    eng.lastOk     = nowMs();

    if (health) health->lastSyncTime = nowMs();

    Serial.print("[M6] Synced ");
    Serial.print(n);
    Serial.print(" of ");
    Serial.print((int)eng.sentCount);
    Serial.print(" event(s), ");
    Serial.print(storePendingCount());
    Serial.println(" pending");
}


static void finishHello(int code, const String& resp)
{
    SYNC_DOC(doc, 512);

    if (code == 200 && !deserializeJson(doc, resp) && (doc["ok"] | false))
    {
        Serial.println("[M6] hello OK - the server should have added a HELLO row to the Device_Log tab");
    }
    else
    {
        markFail("hello", code);
    }
}


static void pullDone(bool ok)
{
    eng.pullFrom  = 0;
    eng.pullPages = 0;
    eng.pullOK    = ok;
}


static void finishPull(int code, const String& resp)
{
    if (code != 200) { pullDone(false); markFail("Pull", code); return; }

    SYNC_DOC(doc, 16384);

    DeserializationError jerr = deserializeJson(doc, resp);
    if (jerr || !(doc["ok"] | false))
    {
        pullDone(false);
        // v6.4: say exactly what came back (cut / empty / an error from the Sheet)
        Serial.printf("[M6] Pull refused or not valid JSON (%s, %u bytes received, free memory %u KB)\n",
                      jerr ? jerr.c_str() : (const char*)(doc["error"] | "ok=false"), (unsigned)resp.length(), (unsigned)(ESP.getFreeHeap() / 1024));
        Serial.print("[M6]   starts: "); Serial.println(resp.substring(0, 70));
        if (resp.length() > 70) { Serial.print("[M6]   ends:   "); Serial.println(resp.substring(resp.length() > 140 ? resp.length() - 70 : 70)); }
        return;
    }

    // settings
    int dupSec = doc["settings"]["duplicateWindowSec"] | 0;

    if (dupSec >= 1 && dupSec <= 3600)
    {
        attSetDuplicateWindow((uint32_t)dupSec * 1000UL);       // M4 LINK
    }

    // roster (not while ENROLL is running)
    if (doc["roster"].is<JsonArray>())
    {
        if (adminBusy())
        {
            pullDone(false);                                     // retried soon, from the first page
            Serial.println("[M6] Enrollment running - roster pull postponed");
            return;
        }

        storeRosterBatch(true);                                  // M5 LINK: each 50-student file written once
        eng.lastChanged += applyRoster(doc["roster"].as<JsonArray>());
        if (!storeRosterBatch(false)) Serial.println("[M6] Pull: saving the student list to flash FAILED");
    }

    eng.pullPages++;

    // v5: a big class comes in pages ("next" = first slot of the next page, 0 = last page)
    long next = doc["next"] | 0L;

    if (next > (long)eng.pullFrom && next <= (long)MAX_STUDENTS && eng.pullPages < 60)
    {
        eng.pullFrom = (uint16_t)next;
        eng.pullNow  = true;                                     // next page at once
        return;
    }

    uint16_t changed = eng.lastChanged;
    uint8_t  pages   = eng.pullPages;
    pullDone(true);

    Serial.print("[M6] Pull OK: ");
    Serial.print(changed - eng.lastAdded);
    Serial.print(" student(s) updated");
    if (eng.lastAdded) { Serial.print(", "); Serial.print(eng.lastAdded); Serial.print(" added"); }

    if (eng.lastRejected) { Serial.print(", "); Serial.print(eng.lastRejected); Serial.print(" refused"); }

    if (pages > 1) { Serial.print(", "); Serial.print(pages); Serial.print(" pages"); }

    Serial.print(", duplicate window ");
    Serial.print(attGetDuplicateWindow() / 1000UL);
    Serial.println(" s");

    if (eng.lastAdded) Serial.println("[M6] New students have no fingerprint yet: type ENROLL ALL or ENROLL ALL <group> (GROUPS shows who)");
}


// ======================================================
// START A REQUEST
// ======================================================

static void startPost(uint32_t now)
{
    eng.triedSync   = true;
    eng.lastSyncTry = now;
    eng.syncNow     = false;

    AttendanceEvent ev[SYNC_BATCH_MAX];
    uint16_t n = storeReadBatch(ev, SYNC_BATCH_MAX);        // M5 LINK

    if (n == 0) return;

    String body = bodyEvents(ev, n);

    if (!tp->begin(SyncOp::POST, body)) return;

    for (uint16_t i = 0; i < n; i++) eng.sent[i] = ev[i].eventId;

    eng.sentCount = (uint16_t)n;
    eng.busy      = BUSY_POST;
}


static void startPull(uint32_t now)
{
    eng.pullTried   = true;
    eng.lastPullTry = now;
    eng.pullNow     = false;

    if (eng.pullFrom == 0)                                       // a new pull: first page, counters from zero
    {
        eng.pullFrom     = 1;
        eng.pullPages    = 0;
        eng.lastChanged  = 0;
        eng.lastAdded    = 0;
        eng.lastRejected = 0;
        eng.pullOK       = false;
    }

    char q[32];
    snprintf(q, sizeof(q), "from=%u&max=%u", (unsigned)eng.pullFrom, (unsigned)SYNC_PULL_PAGE);

    if (tp->begin(SyncOp::PULL, String(q))) eng.busy = BUSY_PULL;
}


static void startHello(uint32_t)
{
    eng.helloNow = false;

    if (tp->begin(SyncOp::HELLO, bodyHello())) eng.busy = BUSY_HELLO;
}


// ======================================================
// PUBLIC: INIT + UPDATE
// ======================================================

bool syncInit(SystemHealth* h)
{
    health = h;
    tp     = &realTransport;

    resetEngine();

    wifiWanted   = true;
    wasConnected = false;
    forceWifi    = -1;

    wifiBegin();                    // returns at once
    lastWifiTry = millis();

    if (health) health->modules.wifi = ModuleState::FAILED;     // until connected

    Serial.print("[M6] Wi-Fi starting (");
    Serial.print(WIFI_SSID);
    Serial.println(") - boot does not wait for it");

    if (!urlConfigured())
    {
        Serial.println("[M6] SYNC_URL not set (sync_config.h) - scans stay queued, nothing is lost");
    }

    return true;                    // Wi-Fi problems must never stop the boot
}


void syncUpdate()
{
    uint32_t now = nowMs();

    wifiUpdate(now);

    // ---- a request is running: just check on it ----
    if (eng.busy != BUSY_NONE)
    {
        String resp;
        int code = tp->poll(resp);

        if (code == 0) return;

        uint8_t was = eng.busy;
        eng.busy = BUSY_NONE;

        if      (was == BUSY_POST)  finishPost(code, resp);
        else if (was == BUSY_HELLO) finishHello(code, resp);
        else                        finishPull(code, resp);

        return;
    }

    // ---- nothing to do without Wi-Fi (cheap: loop stays fast) ----
    if (!syncWifiConnected()) return;

    if (!urlConfigured())
    {
        if (!eng.warnedNoUrl && (eng.syncNow || eng.helloNow || eng.pullNow))
        {
            eng.warnedNoUrl = true;
            Serial.println("[M6] SYNC_URL not set - edit sync_config.h");
        }

        eng.syncNow = eng.helloNow = eng.pullNow = false;
        return;
    }

    if (eng.helloNow) { startHello(now); return; }

    bool postDue = storeReady() && storePendingCount() > 0 &&
                   (eng.syncNow || !eng.triedSync || (now - eng.lastSyncTry) >= SYNC_INTERVAL_MS);

    if (postDue) { startPost(now); return; }

    bool pullDue = eng.pullNow || !eng.pullTried ||
                   (now - eng.lastPullTry) >= (eng.pullOK ? PULL_INTERVAL_MS : SYNC_INTERVAL_MS);

    if (pullDue) startPull(now);
}


// ======================================================
// SERIAL COMMANDS
// ======================================================

static void cmdStatus()
{
    uint32_t now = nowMs();

    Serial.println("[M6] ---- Wi-Fi / Sync ----");

    if (syncWifiConnected())
    {
        Serial.print("[M6] Wi-Fi   : CONNECTED  ");
        Serial.print(WiFi.SSID());
        Serial.print("  IP ");
        Serial.print(WiFi.localIP());
        Serial.print("  RSSI ");
        Serial.println(WiFi.RSSI());
    }
    else if (!wifiWanted)
    {
        Serial.println("[M6] Wi-Fi   : OFF (WIFI ON to enable)");
    }
    else
    {
        uint32_t since = now - lastWifiTry;
        uint32_t left  = since >= WIFI_RETRY_INTERVAL_MS ? 0 : (WIFI_RETRY_INTERVAL_MS - since) / 1000;

        Serial.print("[M6] Wi-Fi   : NOT connected, next try in ");
        Serial.print(left);
        Serial.println(" s");
    }

    Serial.print("[M6] Server  : ");
    Serial.println(urlConfigured() ? "URL set" : "URL NOT SET (sync_config.h)");

    Serial.print("[M6] Queue   : ");
    Serial.print(storePendingCount());
    Serial.print(" pending, last good sync ");

    if (eng.everOk) { Serial.print((now - eng.lastOk) / 1000UL); Serial.print(" s ago"); }
    else            Serial.print("never");

    Serial.print(", ");
    Serial.print(eng.failStreak);
    Serial.println(" failed in a row");

    Serial.print("[M6] Settings: duplicate window ");
    Serial.print(attGetDuplicateWindow() / 1000UL);
    Serial.print(" s, roster pull ");
    Serial.println(eng.pullOK ? "OK" : "not yet");
}


bool syncHandleCommand(const char* raw)
{
    if (raw == nullptr) return false;

    char line[24];
    size_t k = 0;

    while (*raw == ' ') raw++;

    while (*raw && k + 1 < sizeof(line))
    {
        char c = *raw++;
        line[k++] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
    }

    while (k > 0 && line[k - 1] == ' ') k--;
    line[k] = '\0';

    if (strncmp(line, "WIFI", 4) != 0 || (line[4] != '\0' && line[4] != ' ')) return false;

    const char* arg = line + 4;
    while (*arg == ' ') arg++;

    if      (!strcmp(arg, "STATUS")) cmdStatus();
    else if (!strcmp(arg, "HELLO"))  { eng.helloNow = true; Serial.println("[M6] hello queued"); }
    else if (!strcmp(arg, "NOW"))    { eng.syncNow = true; eng.pullNow = true; Serial.println("[M6] sync + pull queued"); }
    else if (!strcmp(arg, "PULL"))   { eng.pullNow = true; Serial.println("[M6] pull queued"); }
    else if (!strcmp(arg, "OFF"))
    {
        wifiWanted = false;
        WiFi.disconnect(true);
        wasConnected = false;
        if (health) health->modules.wifi = ModuleState::FAILED;
        Serial.println("[M6] Wi-Fi OFF (events keep queuing)");
    }
    else if (!strcmp(arg, "ON"))
    {
        wifiWanted  = true;
        lastWifiTry = nowMs();
        wifiBegin();
        Serial.println("[M6] Wi-Fi ON, connecting...");
    }
    else if (!strcmp(arg, "SCAN"))                           // v6.3: the networks this board can see (2.4 GHz only)
    {
        Serial.println("[M6] Scanning Wi-Fi (2-5 s)...");
        int n = WiFi.scanNetworks();
        if (n <= 0) Serial.println("[M6] No Wi-Fi network found");
        bool mine = false;
        for (int i = 0; i < n; i++)
        {
            char line[96];
            snprintf(line, sizeof(line), "  %2d  %-32s  signal %d dBm  channel %d", i + 1, WiFi.SSID(i).c_str(), (int)WiFi.RSSI(i), (int)WiFi.channel(i));
            Serial.println(line);
            if (WiFi.SSID(i) == WIFI_SSID) mine = true;
        }
        Serial.print("[M6] Your network \"");
        Serial.print(WIFI_SSID);
        Serial.println(mine ? "\" IS in the list: if it still does not connect, check the password"
                            : "\" is NOT in the list: check its exact name, or use a 2.4 GHz network / phone hotspot");
        WiFi.scanDelete();
        lastWifiTry = nowMs();
        wifiBegin();
    }
    else if (!strcmp(arg, "TEST"))
    {
        if (adminBusy()) Serial.println("[M6] Enrollment busy");
        else             syncSelfTest();
    }
    else Serial.println("[M6] WIFI STATUS | SCAN | HELLO | NOW | PULL | OFF | ON | TEST");

    return true;
}


// ======================================================
// SELF-TEST  (mock server, fake clock, own test storage)
// ======================================================

enum MockMode : uint8_t { MK_NORMAL, MK_TIMEOUT, MK_DROP_ACK };

static MockMode  mkMode;
static String*   mkRows        = nullptr;       // what the "sheet" holds
static uint16_t  mkRowCount;
static uint16_t  mkDupArrivals;
static uint16_t  mkPosts;
static uint16_t  mkBadKey;
static uint16_t  mkLastBatch;
static String    mkPullJson;
static bool      mkHave;
static int       mkCode;
static String    mkResp;
static const uint16_t MK_ROWS_MAX = 200;


static bool mkBegin(SyncOp op, const String& body)
{
    mkHave = true;
    mkCode = 200;
    mkResp = "";

    if (mkMode == MK_TIMEOUT) { mkCode = -1; return true; }

    if (op == SyncOp::PULL) { mkResp = mkPullJson; return true; }

    SYNC_DOC(doc, 8192);

    if (deserializeJson(doc, body))
    {
        mkResp = "{\"ok\":false,\"error\":\"bad json\"}";
        return true;
    }

    const char* key = doc["key"] | "";

    if (strcmp(key, SYNC_KEY) != 0)
    {
        mkBadKey++;
        // a sloppy server might even include an ack list; the device must ignore it
        mkResp = "{\"ok\":false,\"error\":\"bad key\",\"ack\":[\"E1-1\"]}";
        return true;
    }

    if (op == SyncOp::HELLO) { mkResp = "{\"ok\":true}"; return true; }

    mkPosts++;

    JsonArray ev = doc["events"].as<JsonArray>();
    mkLastBatch  = (uint16_t)ev.size();

    String ack = "[";
    bool first = true;

    for (JsonVariant o : ev)
    {
        const char* id = o["id"] | "";
        bool known = false;

        for (uint16_t i = 0; i < mkRowCount; i++)
        {
            if (mkRows[i] == id) { known = true; break; }
        }

        if (known) mkDupArrivals++;
        else if (mkRowCount < MK_ROWS_MAX) mkRows[mkRowCount++] = id;

        if (!first) ack += ",";
        first = false;
        ack += "\"";
        ack += id;
        ack += "\"";
    }

    ack += "]";

    if (mkMode == MK_DROP_ACK) { mkCode = -1; return true; }     // stored, but the reply is lost

    mkResp = "{\"ok\":true,\"ack\":" + ack + "}";
    return true;
}


static int mkPoll(String& out)
{
    if (!mkHave) return 0;

    mkHave = false;
    out = mkResp;
    return mkCode;
}


static const SyncTransport mockTransport = { mkBegin, mkPoll };


static uint32_t evCounter;


static bool addEvents(unsigned n)
{
    for (unsigned i = 0; i < n; i++, evCounter++)
    {
        AttendanceEvent e;
        e.slot   = (uint16_t)(1 + evCounter % MAX_STUDENTS);
        e.epoch  = 1796292000u + evCounter * 11;
        char id[20];
        attMakeEventId(e.epoch, e.slot, id, sizeof(id));
        e.eventId = id;
        e.status  = ((evCounter / MAX_STUDENTS) % 2) ? AttendanceStatus::ATT_OUT : AttendanceStatus::ATT_IN;
        e.synced  = false;

        if (storeAppend(e) != AttStoreResult::OK) return false;
    }

    return true;
}


// run the sync loop for ms of fake time
static void runFor(uint32_t ms)
{
    uint32_t end = fakeNow + ms;

    while (fakeNow < end)
    {
        fakeNow += 250;
        syncUpdate();
    }
}


// run until the queue is empty; elapsed = fake ms used
static bool runUntilDrained(uint32_t maxMs, uint32_t& elapsed)
{
    uint32_t start = fakeNow;

    while (fakeNow - start < maxMs)
    {
        fakeNow += 250;
        syncUpdate();

        if (storePendingCount() == 0) { elapsed = fakeNow - start; return true; }
    }

    elapsed = maxMs;
    return false;
}


static unsigned tPassed, tFailed;


static void check(bool ok, const char* label)
{
    if (ok) tPassed++; else tFailed++;
    Serial.printf("%s %s\n", ok ? "PASS" : "FAIL", label);
}


bool syncSelfTest()
{
    if (adminBusy() || eng.busy != BUSY_NONE || httpState != 0)
    {
        Serial.println("[M6] Busy (enrollment or a request is running) - try again in a few seconds");
        return false;
    }

    Serial.println();
    Serial.println("====== M6 SELF-TEST (7 cases, mock server) ======");

    tPassed = tFailed = 0;

    if (!storeTestBegin())                          // M5 LINK: isolated test storage
    {
        Serial.println("FAIL test storage could not start (run STORE STATUS)");
        storeTestEnd();
        attInit();
        return false;
    }

    // ---- save real state, switch to test mode ----
    Engine         savedEng   = eng;
    bool           savedWanted = wifiWanted;
    uint32_t       savedDup   = attGetDuplicateWindow();
    uint32_t       savedLastSync = health ? health->lastSyncTime : 0;   // M7 shows it

    mkRows = new String[MK_ROWS_MAX];
    mkRowCount = mkDupArrivals = mkPosts = mkBadKey = mkLastBatch = 0;
    mkMode = MK_NORMAL;
    mkHave = false;
    mkPullJson = "{\"ok\":true}";

    tp           = &mockTransport;
    useFakeClock = true;
    fakeNow      = 1000000;
    forceWifi    = 1;
    inSelfTest   = true;
    keyOverride  = nullptr;
    evCounter    = 0;
    resetEngine();

    uint32_t el = 0;
    bool ok;
    uint16_t rows0;

    // 1: a batch of 20 is accepted
    addEvents(20);
    ok = runUntilDrained(15000, el) && mkPosts == 1 && mkLastBatch == 20 && mkRowCount == 20;
    check(ok, "1: batch of 20 accepted in one POST");

    // 2: wrong key is rejected and nothing is acknowledged
    addEvents(20);
    rows0 = mkRowCount;
    keyOverride = "wrong-key";
    runFor(25000);
    ok = storePendingCount() == 20 && mkBadKey >= 2 && mkRowCount == rows0;
    keyOverride = nullptr;
    ok = ok && runUntilDrained(15000, el);                  // right key afterwards works
    check(ok, "2: wrong key rejected, no ack, events kept");

    // 3: timeout is handled (no crash, nothing lost, recovers)
    addEvents(20);
    mkMode = MK_TIMEOUT;
    uint16_t posts0 = mkPosts;
    runFor(25000);
    ok = storePendingCount() == 20 && eng.busy == BUSY_NONE && mkPosts == posts0 && eng.failStreak >= 2;
    mkMode = MK_NORMAL;
    ok = ok && runUntilDrained(15000, el);
    check(ok, "3: timeout handled, retried, nothing lost");

    // 4: Wi-Fi off keeps every loop pass under 200 ms
    addEvents(40);
    forceWifi = 0;
    posts0 = mkPosts;
    uint32_t worst = 0;

    for (int i = 0; i < 200; i++)
    {
        fakeNow += 250;
        uint32_t t0 = millis();
        syncUpdate();
        uint32_t d = millis() - t0;
        if (d > worst) worst = d;
    }

    ok = worst < 200 && mkPosts == posts0 && storePendingCount() == 40;
    Serial.printf("     worst pass %lu ms\n", (unsigned long)worst);
    check(ok, "4: Wi-Fi off, loop stays under 200 ms, queue kept");

    // 5: reconnect drains the queue in under 30 s
    addEvents(20);                                          // 60 waiting
    forceWifi = 1;
    ok = runUntilDrained(30000, el) && el < 30000;
    Serial.printf("     drained 60 events in %lu s\n", (unsigned long)(el / 1000));
    check(ok, "5: reconnect drains the queue in under 30 s");

    // 6: three lost replies (forced retries) create no duplicate rows
    addEvents(20);
    rows0 = mkRowCount;
    mkMode = MK_DROP_ACK;
    posts0 = mkPosts;
    runFor(35000);
    bool retried = (mkPosts - posts0) >= 3 && storePendingCount() == 20;
    mkMode = MK_NORMAL;
    ok = retried && runUntilDrained(15000, el) && (mkRowCount - rows0) == 20 && mkDupArrivals >= 40;
    check(ok, "6: 3 forced retries, 20 rows only (no duplicates)");

    // 7: roster pull updates the registry, creates a student the board does not know,
    //    and removes the old fingerprint of a slot that changes student.
    //    Uses free slots only: a real student's record or fingerprint is never touched.
    {
        uint16_t tSlot = 0, nSlot = 0;

        for (uint16_t s = MAX_STUDENTS; s >= 1 && !(tSlot && nSlot); s--)
        {
            if (!adminGetStudent(s) && !fpIsEnrolled(s)) { if (!tSlot) tSlot = s; else nSlot = s; }
        }

        char json[480];

        if (tSlot && nSlot)
        {
            StudentRecord t;
            t.slot = tSlot; t.uid = 900000001UL; t.group = "G9"; t.name = "Temp"; t.active = true; t.enrolled = false;
            adminPutStudent(t);
            storeSaveStudent(t);
#if SIMULATION
            fpSimRestoreTemplate(tSlot, 77);                      // an old finger sits in that slot
#endif
            snprintf(json, sizeof(json),
                "{\"ok\":true,\"roster\":["
                "{\"slot\":%u,\"uid\":123456789,\"group\":\"BAD,GROUP\",\"name\":\"Rejected\"},"
                "{\"slot\":%u,\"uid\":123456789,\"group\":\"G7\",\"name\":\"M6 Test Name\"},"
                "{\"slot\":%u,\"uid\":111111111,\"group\":\"G7\",\"name\":\"New From Sheet\"}],"
                "\"settings\":{\"duplicateWindowSec\":7}}",
                (unsigned)tSlot, (unsigned)tSlot, (unsigned)nSlot);
            mkPullJson = json;

            eng.pullNow = true;
            runFor(1000);

            const StudentRecord* now  = adminGetStudent(tSlot);
            const StudentRecord* made = adminGetStudent(nSlot);
            StudentRecord saved, savedNew;
            ok = now && now->uid == 123456789UL && now->group == "G7" && now->name == "M6 Test Name" &&
                 !now->enrolled && !fpIsEnrolled(tSlot) &&                               // old finger gone
                 storeReadStudent(tSlot, saved) && saved.name == "M6 Test Name" && saved.uid == 123456789UL &&
                 made && made->uid == 111111111UL && made->name == "New From Sheet" && !made->enrolled &&
                 storeReadStudent(nSlot, savedNew) && savedNew.uid == 111111111UL &&
                 eng.lastAdded == 1 && eng.lastRejected == 1 && attGetDuplicateWindow() == 7000;

            // put everything back
            adminClearStudent(tSlot); storeDeleteStudent(tSlot);
            adminClearStudent(nSlot); storeDeleteStudent(nSlot);
            if (fpIsEnrolled(tSlot)) fpDelete(tSlot);
        }
        else
        {
            // board full: update-only check on a real student, same college ID (no fingerprint change)
            uint16_t slot = 0;
            for (uint16_t s = 1; s <= MAX_STUDENTS && !slot; s++) if (adminGetStudent(s)) slot = s;
            StudentRecord orig = *adminGetStudent(slot);

            snprintf(json, sizeof(json),
                "{\"ok\":true,\"roster\":["
                "{\"slot\":%u,\"uid\":%lu,\"group\":\"BAD,GROUP\",\"name\":\"Rejected\"},"
                "{\"slot\":%u,\"uid\":%lu,\"group\":\"G7\",\"name\":\"M6 Test Name\"}],"
                "\"settings\":{\"duplicateWindowSec\":7}}",
                (unsigned)slot, (unsigned long)orig.uid, (unsigned)slot, (unsigned long)orig.uid);
            mkPullJson = json;

            bool fingerBefore = fpIsEnrolled(slot);
            eng.pullNow = true;
            runFor(1000);

            const StudentRecord* now = adminGetStudent(slot);
            ok = now && now->uid == orig.uid && now->name == "M6 Test Name" && now->group == "G7" &&
                 fpIsEnrolled(slot) == fingerBefore &&
                 eng.lastRejected == 1 && attGetDuplicateWindow() == 7000;

            adminPutStudent(orig);
            storeSaveStudent(orig);
            Serial.println("     (board full: the create part was not tested)");
        }

        check(ok, "7: roster pull updates + creates students, old finger of a changed slot removed");
    }

    // ---- restore real state ----
    attSetDuplicateWindow(savedDup);
    delete[] mkRows;
    mkRows = nullptr;
    tp           = &realTransport;
    useFakeClock = false;
    forceWifi    = -1;
    inSelfTest   = false;
    keyOverride  = nullptr;
    wifiWanted   = savedWanted;
    eng          = savedEng;
    if (health) health->lastSyncTime = savedLastSync;   // fake-clock value must not leak to the LCD
    storeTestEnd();
    attInit();

    Serial.printf("====== M6 RESULT: %u passed, %u failed ======\n", tPassed, tFailed);

    return tFailed == 0;
}
