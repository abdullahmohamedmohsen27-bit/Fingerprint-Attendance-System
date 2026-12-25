/**
 * ======================================================
 * M8 - APPS SCRIPT API   (ScanLog edition, v2)
 * ======================================================
 *
 * Bound to the course spreadsheet
 *   "Computer Architecture | H2 Attendance & Five-Week Gradebook".
 * The ESP32 (M6 sync client) posts scans here; this script writes them
 * into ScanLog, where the sheet's own formulas (Check, Direction,
 * Signed minutes -> Session View -> Approved / Weekly Marks) do the rest.
 *
 * WHAT THIS SCRIPT WRITES                (nothing else in the sheet is touched)
 *   ScanLog      A EventID | B SessionID | C FingerprintID | D ScannedAt | H note
 *                (E, F, G are the sheet's formulas, already filled to row 501)
 *   Session_Log  when a session code was set to Ready / Closed (tab is created)
 *   Device_Log   WIFI HELLO and server problems (tab is created)
 *
 * WHICH SESSION A SCAN BELONGS TO
 *   Set the session's status to "Ready" in Session View row 4 when the lecture
 *   starts and back to "Closed" when it ends. onEdit() writes the time of each
 *   change to Session_Log. A scan gets the session whose Ready..Closed window
 *   contains the scan time (15 min grace on both sides; a session still on Ready
 *   counts as open for up to 6 h), so scans that arrive
 *   LATE (Wi-Fi was down) still land in the right session. No match ->
 *   SessionID "UNASSIGNED" + a note; the sheet's Check column shows "Review".
 *   Missed pressing Ready? Add the two rows to Session_Log by hand.
 *
 * CONTRACT WITH THE FIRMWARE (top of main/sync.cpp)
 *   POST {"key","device","events":[{"id":"E<epoch>-<slot>","slot","uid","epoch","status"}]}
 *     -> {"ok":true,"ack":[ids...]}   (ids already in ScanLog are acked too)
 *     -> {"ok":false,"error":".."}    (never an "ack": the device keeps and retries)
 *   POST {"key","device","hello":true}          -> {"ok":true}   (row in Device_Log)
 *   GET  ?action=pull&key=..&device=..          -> roster from Students + settings
 *   GET  ?action=ping                           -> {"ok":true,"pong":true}
 *   GET  (no action)                            -> status page (names only with ?key=)
 *   GET  ?action=dashboard&key=..               -> M11 dashboard page      (DashboardServer.gs + Dashboard.html)
 *   GET  ?action=dashboard_data&key=..          -> M11 dashboard data JSON (DashboardServer.gs)
 *
 * v6 (all subjects, 2 boards): once "Subjects" + "Lectures" exist (Subjects.gs) scans, pulls and lecture changes
 *   go there first; the board is known from its DEVICE_ID (...-01 = board 1, ...-02 = board 2).
 * v5 (all groups): once the "Lecture Control" tab exists (menu Weekly attendance: set up), scans go to the
 *   Scans tab by the student's group (Weekly.gs) and the pull comes in pages (?from=&max=). Until then: as below.
 *
 * Script Properties:  SYNC_KEY    (must equal SYNC_KEY in main/sync_config.h)
 *                     WEBAPP_URL  (optional, your .../exec link - only for selfTest case 5)
 * ======================================================
 */

var M8 = {
  VERSION:          'M8-6.0-AllSubjects',

  SHEET_SCAN:       'ScanLog',
  SHEET_STUDENTS:   'Students',
  SHEET_SESSION:    'Session View',
  SHEET_SETTINGS:   'Settings',
  SHEET_SESSIONLOG: 'Session_Log',
  SHEET_DEVICELOG:  'Device_Log',
  SHEET_SELFTEST:   'M8_SELFTEST',

  // ---- the sheet's layout ----
  SCAN_FIRST_ROW:   2,
  SCAN_LAST_ROW:    501,           // ScanLog / Session View formulas stop at row 501
  SCAN_NOTE_COL:    8,             // H = Correction note
  SESSION_ROW_CODE: 3,             // Session View row 3: session codes
  SESSION_ROW_STAT: 4,             // Session View row 4: Ready / Closed
  SESSION_COL_FROM: 2,             // B
  SESSION_COL_TO:   9,             // I
  READY:            'Ready',
  CLOSED:           'Closed',
  UNASSIGNED:       'UNASSIGNED',
  GRACE_SEC:        15 * 60,       // scans a little before Ready / after Closed still count
  FALLBACK_SEC:     12 * 3600,     // "currently Ready" is only trusted for recent scans
  MAX_SESSION_SEC:  6 * 3600,      // a session left on Ready ends 6 h after it started
  DATE_FORMAT:      'dd mmm yyyy HH:mm:ss',

  // ---- must equal the firmware (checked by tests/verify_link.js) ----
  MAX_STUDENTS:     999,           // config.h        MAX_STUDENTS (v5: was 20)
  UID_MAX:          999999999,     // admin.h         ADMIN_UID_MAX
  GROUP_MAX:        15,            // admin.h         ADMIN_GROUP_MAX  (bytes)
  NAME_MAX:         31,            // admin.h         ADMIN_NAME_MAX   (bytes)
  TZ_OFFSET_HOURS:  2,             // config.h        TIMEZONE_OFFSET_HOURS (the LCD shows UTC+2)
  DEFAULT_DUP_SEC:  10,            // config.h        DUPLICATE_WINDOW_MS / 1000
  DUP_MIN_SEC:      1,             // sync.cpp        pull accepts 1..3600
  DUP_MAX_SEC:      3600,
  DEFAULT_KEY:      'change-me',   // sync_config.h   SYNC_KEY

  // ---- server limits ----
  MAX_BATCH:        100,           // M6 sends <= 20 per POST
  LOCK_WAIT_MS:     5000,          // less than M6's 8 s HTTP timeout
  EPOCH_MIN:        946684800,     // 2000-01-01
  EPOCH_MAX:        4294967295     // uint32
};

var SESSIONLOG_HEADERS = ['changed_at', 'session', 'status', 'epoch'];
var DEVICELOG_HEADERS  = ['time', 'device', 'event', 'detail'];
var EVENT_ID_RE = /^E[0-9]{1,10}-[0-9]{1,3}$/;     // v5: slot up to 999


// ======================================================
// WEB APP ENTRY POINTS
// ======================================================

function doPost(e) {
  var reply;
  try {
    var raw = (e && e.postData && typeof e.postData.contents === 'string') ? e.postData.contents : '';
    reply = handlePost_(raw);
  } catch (err) {
    console.error('doPost failed: ' + err);
    reply = { ok: false, error: 'server error' };
  }
  return json_(reply);
}

function doGet(e) {
  var p = (e && e.parameter) ? e.parameter : {};
  var action = String(p.action || '').toLowerCase();

  if (action === 'dashboard') {                       // M11 (DashboardServer.gs): the instructor's live page
    try { return M11_page_(p); }
    catch (err) { console.error('dashboard failed: ' + err); return json_({ ok: false, error: 'server error' }); }
  }

  if (action === '') {
    try {
      return HtmlService.createHtmlOutput(statusPageHtml_(p)).setTitle('Attendance server');
    } catch (err) {
      console.error('status page failed: ' + err);
      return json_({ ok: false, error: 'server error' });
    }
  }

  var reply;
  try { reply = handleGet_(action, p); }
  catch (err) { console.error('doGet failed: ' + err); reply = { ok: false, error: 'server error' }; }
  return json_(reply);
}

function json_(obj) {
  return ContentService.createTextOutput(JSON.stringify(obj)).setMimeType(ContentService.MimeType.JSON);
}


// ======================================================
// POST
// ======================================================

// opts (self-test only): { sheetName, nowSec }
function handlePost_(raw, opts) {
  opts = opts || {};
  var body;
  try { body = JSON.parse(raw); } catch (err) { return { ok: false, error: 'bad json' }; }
  if (body === null || typeof body !== 'object' || Array.isArray(body)) return { ok: false, error: 'bad json' };

  // 1) key first
  if (typeof body.key !== 'string' || !safeEqual_(body.key, getKey_())) return { ok: false, error: 'bad key' };

  var device = (typeof body.device === 'string' && /^[A-Za-z0-9_-]{1,32}$/.test(body.device)) ? body.device : 'unknown';

  // 2) hello
  if (body.hello === true && body.events === undefined) {
    return withLock_(function () {
      deviceLog_(device, 'HELLO', 'board reached the server');
      return { ok: true };
    });
  }

  // 3) validate EVERYTHING first; one bad event rejects the batch (nothing written)
  if (!Array.isArray(body.events))        return { ok: false, error: 'events must be an array' };
  if (body.events.length < 1)             return { ok: false, error: 'events is empty' };
  if (body.events.length > M8.MAX_BATCH)  return { ok: false, error: 'too many events (max ' + M8.MAX_BATCH + ')' };

  for (var i = 0; i < body.events.length; i++) {
    var why = validateEvent_(body.events[i]);
    if (why) return { ok: false, error: 'bad event #' + i + ': ' + why };
  }

  // self-test traffic (also the parallel fetchAll case) goes to the scratch tab only
  var sheetName = opts.sheetName || M8.SHEET_SCAN;
  if (body.test === true) {
    if (!getSs_().getSheetByName(M8.SHEET_SELFTEST)) return { ok: false, error: 'no self-test running' };
    sheetName = M8.SHEET_SELFTEST;
  }

  // 4) store under the lock, then acknowledge
  return withLock_(function () {
    return storeEvents_(body.events, sheetName, opts.nowSec, device);
  });
}

function storeEvents_(events, sheetName, nowSec, device) {
  var ss  = getSs_();
  // v6: all subjects (Subjects.gs) - the scan joins a lecture of one of the student's groups, any subject
  if (sheetName === M8.SHEET_SCAN && typeof SJ_on_ === 'function' && SJ_on_(ss)) {
    return SJ_storeEvents_(ss, events, nowSec || Math.floor(Date.now() / 1000), device);
  }
  // v5: once "Lecture Control" exists, scans go to the Scans tab, by the student's group (Weekly.gs)
  if (sheetName === M8.SHEET_SCAN && typeof WK_on_ === 'function' && WK_on_(ss)) {
    return WK_storeEvents_(ss, events, nowSec || Math.floor(Date.now() / 1000), device);
  }
  var sh  = ss.getSheetByName(sheetName);
  if (!sh) return { ok: false, error: sheetName + ' tab not found' };

  var now = nowSec || Math.floor(Date.now() / 1000);
  var rowsTotal = M8.SCAN_LAST_ROW - M8.SCAN_FIRST_ROW + 1;
  var colA = sh.getRange(M8.SCAN_FIRST_ROW, 1, rowsTotal, 1).getValues();

  // last used row = last non-empty EventID (E:G hold formulas down to 501, so getLastRow() is useless here)
  var known = {}, lastIdx = -1;
  for (var r = 0; r < colA.length; r++) {
    var id = String(colA[r][0]).trim();
    if (id !== '') { known[id] = true; lastIdx = r; }
  }

  var windows = sessionWindows_(ss, now);
  var readyNow = readySessions_(ss);
  var ad = [], notes = [], ack = [], dups = 0, unassigned = 0;

  for (var k = 0; k < events.length; k++) {
    var ev = events[k];
    ack.push(ev.id);                                   // known ids are acknowledged too
    if (known[ev.id]) { dups++; continue; }
    known[ev.id] = true;

    var session = sessionFor_(ev.epoch, windows, readyNow, now);
    var note = '';
    if (session === M8.UNASSIGNED) {
      unassigned++;
      note = 'auto: no session was Ready at this time - type the SessionID in column B';
    }
    ad.push([ev.id, session, ev.slot, toSheetDate_(ev.epoch)]);
    notes.push([note]);
  }

  if (ad.length) {
    var start = M8.SCAN_FIRST_ROW + lastIdx + 1;
    if (start + ad.length - 1 > M8.SCAN_LAST_ROW) {
      deviceLog_(device, 'FULL', 'ScanLog has no room for ' + ad.length + ' more rows (formulas end at row ' + M8.SCAN_LAST_ROW + ')');
      return { ok: false, error: 'ScanLog full: extend its formulas below row ' + M8.SCAN_LAST_ROW };
    }
    sh.getRange(start, 1, ad.length, 4).setValues(ad);
    if (unassigned) sh.getRange(start, M8.SCAN_NOTE_COL, ad.length, 1).setValues(notes);
    SpreadsheetApp.flush();                             // rows are saved BEFORE anything else / the ack
    formatDates_(sh, start, ad.length);                 // cosmetic only; can never lose a scan
  }

  return { ok: true, ack: ack, stored: ad.length, duplicates: dups, unassigned: unassigned };
}

// ScanLog is a Google Sheets TABLE: inside it, column D is typed DATE_TIME and Sheets
// refuses setNumberFormat there ("You can't set the number format of cells in a typed
// column"). Apps Script reports that error LATE (at the next flush), so try/catch around
// the call is not enough. Therefore: only format cells that do not show a date yet
// (rows below the table), and flush inside the try so any refusal is caught here.
function formatDates_(sh, start, count) {
  try {
    var fmts = sh.getRange(start, 4, count, 1).getNumberFormats();
    for (var i = 0; i < count; i++) {
      var f = String(fmts[i][0] || '');
      if (/[dy]/i.test(f) && /h/i.test(f)) continue;              // already a date-time (typed table cell)
      sh.getRange(start + i, 4).setNumberFormat(M8.DATE_FORMAT);
    }
    SpreadsheetApp.flush();
  } catch (err) {
    console.log('date format skipped: ' + err);                   // values are already saved
  }
}

function validateEvent_(o) {
  if (o === null || typeof o !== 'object' || Array.isArray(o))     return 'not an object';
  if (typeof o.id !== 'string' || !EVENT_ID_RE.test(o.id))         return 'bad id';
  if (!isInt_(o.slot) || o.slot < 1 || o.slot > M8.MAX_STUDENTS)   return 'bad slot';
  if (!isInt_(o.uid)  || o.uid < 0  || o.uid > M8.UID_MAX)         return 'bad uid';
  if (!isInt_(o.epoch) || o.epoch < M8.EPOCH_MIN || o.epoch > M8.EPOCH_MAX) return 'bad epoch';
  if (o.status !== 'IN' && o.status !== 'OUT')                     return 'bad status';
  if (o.id !== 'E' + o.epoch + '-' + o.slot)                       return 'id does not match epoch/slot';
  return null;
}

function isInt_(v) { return typeof v === 'number' && isFinite(v) && Math.floor(v) === v; }

function safeEqual_(a, b) {
  var diff = a.length ^ b.length, n = Math.max(a.length, b.length);
  for (var i = 0; i < n; i++) diff |= (a.charCodeAt(i) || 0) ^ (b.charCodeAt(i) || 0);
  return diff === 0;
}

function withLock_(fn) {
  var lock = LockService.getScriptLock();
  if (!lock.tryLock(M8.LOCK_WAIT_MS)) return { ok: false, error: 'busy, retry' };
  try { return fn(); } finally { lock.releaseLock(); }
}


// ======================================================
// SESSIONS
// ======================================================

// Session View B3:I4 -> [{code, status}] for real session columns
function sessionColumns_(ss) {
  var sh = ss.getSheetByName(M8.SHEET_SESSION);
  if (!sh) return [];
  var n = M8.SESSION_COL_TO - M8.SESSION_COL_FROM + 1;
  var v = sh.getRange(M8.SESSION_ROW_CODE, M8.SESSION_COL_FROM, 2, n).getValues();
  var out = [];
  for (var c = 0; c < n; c++) {
    var code = String(v[0][c]).trim(), st = String(v[1][c]).trim();
    if (code && (st === M8.READY || st === M8.CLOSED)) out.push({ code: code, status: st });
  }
  return out;
}

function readySessions_(ss) {
  return sessionColumns_(ss).filter(function (s) { return s.status === M8.READY; })
                            .map(function (s) { return s.code; });
}

// Session_Log -> [{code, start, end|null}]
function sessionWindows_(ss, nowSec) {
  var sh = ss.getSheetByName(M8.SHEET_SESSIONLOG);
  if (!sh || sh.getLastRow() < 2) return [];
  var rows = sh.getRange(2, 1, sh.getLastRow() - 1, 4).getValues()
               .map(function (r) { return { code: String(r[1]).trim(), status: String(r[2]).trim(), t: Number(r[3]) }; })
               .filter(function (x) { return x.code && isFinite(x.t) && x.t > 0; })
               .sort(function (a, b) { return a.t - b.t; });
  var open = {}, out = [];
  rows.forEach(function (x) {
    if (x.status === M8.READY && !open[x.code]) { open[x.code] = { code: x.code, start: x.t, end: null }; out.push(open[x.code]); }
    else if (x.status === M8.CLOSED && open[x.code]) { open[x.code].end = x.t; delete open[x.code]; }
  });
  return out;
}

// pure: which session does a scan at `epoch` belong to?
function sessionFor_(epoch, windows, readyNow, nowSec) {
  var best = null, bestDist = Infinity;
  windows.forEach(function (w) {
    var end = (w.end === null) ? w.start + M8.MAX_SESSION_SEC : w.end;   // still Ready: open (6 h cap)
    var dist = epoch < w.start ? w.start - epoch : (epoch > end ? epoch - end : 0);
    if (dist <= M8.GRACE_SEC && (dist < bestDist || (dist === bestDist && best && w.start > best.start))) {
      best = w; bestDist = dist;
    }
  });
  if (best) return best.code;

  // Ready was set before this script was installed (no window in Session_Log):
  // trust "Ready right now" only for recent scans
  var recorded = windows.some(function (w) { return readyNow.length === 1 && w.code === readyNow[0]; });
  if (readyNow.length === 1 && !recorded && epoch >= nowSec - M8.FALLBACK_SEC && epoch <= nowSec + M8.GRACE_SEC) return readyNow[0];
  return M8.UNASSIGNED;
}

function recordSession_(code, status, epoch) {
  var ss = getSs_();
  var sh = getSheet_(ss, M8.SHEET_SESSIONLOG, SESSIONLOG_HEADERS);
  var row = Math.max(sh.getLastRow(), 1) + 1;
  sh.getRange(row, 1, 1, 4).setValues([[toSheetDate_(epoch), code, status, epoch]]);
  sh.getRange(row, 1).setNumberFormat(M8.DATE_FORMAT);
  if (status === M8.READY) {
    try {
      if (typeof SJ_parse_ === 'function' && SJ_parse_(code) && SJ_on_(ss)) SJ_adoptEarly_(ss, code, epoch);   // v6 "CA H2-W3"
      else if (typeof WK_parse_ === 'function' && WK_parse_(code)) WK_adoptEarly_(ss, code, epoch);   // v5 lecture "A1-W3"
      else adoptEarlyScans_(ss, code, epoch);
    } catch (err) { console.error('adoptEarlyScans_: ' + err); }
  }
}

// v2.7 (M13 finding S24): a scan made a little BEFORE the TA sets Ready reaches the server while no
// session is open, so it is stored UNASSIGNED. When Ready is set, the scans made within GRACE_SEC
// before it join the session - only rows the system marked itself (note "auto: ..."), never a row
// the TA already corrected by hand.
function adoptEarlyScans_(ss, code, epoch) {
  var sh = ss.getSheetByName(M8.SHEET_SCAN);
  if (!sh) return 0;
  var last = Math.min(sh.getLastRow(), M8.SCAN_LAST_ROW), first = M8.SCAN_FIRST_ROW;
  if (last < first) return 0;
  var n = last - first + 1;
  var b = sh.getRange(first, 2, n, 1).getValues();
  var d = sh.getRange(first, 4, n, 1).getValues();
  var h = sh.getRange(first, M8.SCAN_NOTE_COL, n, 1).getValues();
  var adopted = 0;
  for (var i = 0; i < n; i++) {
    if (String(b[i][0]).trim() !== M8.UNASSIGNED || String(h[i][0]).indexOf('auto:') !== 0) continue;
    var t = sheetEpoch_(d[i][0]);
    if (t === null || t < epoch - M8.GRACE_SEC || t > epoch) continue;
    sh.getRange(first + i, 2).setValue(code);
    sh.getRange(first + i, M8.SCAN_NOTE_COL).setValue('auto: scanned ' + Math.max(1, Math.round((epoch - t) / 60)) +
                                                      ' min before Ready - joined ' + code);
    adopted++;
  }
  if (adopted) SpreadsheetApp.flush();
  return adopted;
}

// ScanLog D (a Date, or a date serial) -> UTC epoch seconds; null if it is not a date
function sheetEpoch_(v) {
  if (v instanceof Date) return Math.round(v.getTime() / 1000);
  if (typeof v === 'number' && v > 40000) return Math.round((v - 25569) * 86400) - M8.TZ_OFFSET_HOURS * 3600;
  return null;
}

// Simple trigger: the TA changes a session status in Session View row 4
function onEdit(e) {
  try {
    if (!e || !e.range) return;
    if (typeof SJ_onEdit_ === 'function' && SJ_onEdit_(e)) return;        // v6: Lectures / Lecture View
    if (typeof WK_onEdit_ === 'function' && WK_onEdit_(e)) return;        // v5: Lecture Control / Group View
    var sh = e.range.getSheet();
    if (sh.getName() !== M8.SHEET_SESSION || e.range.getRow() !== M8.SESSION_ROW_STAT || e.range.getNumRows() !== 1) return;
    var c0 = e.range.getColumn(), n = e.range.getNumColumns(), now = Math.floor(Date.now() / 1000);
    for (var c = c0; c < c0 + n; c++) {
      if (c < M8.SESSION_COL_FROM || c > M8.SESSION_COL_TO) continue;
      var code = String(sh.getRange(M8.SESSION_ROW_CODE, c).getValue()).trim();
      var st   = String(sh.getRange(M8.SESSION_ROW_STAT, c).getValue()).trim();
      if (code && (st === M8.READY || st === M8.CLOSED)) recordSession_(code, st, now);
    }
  } catch (err) { console.error('onEdit: ' + err); }
}


// ======================================================
// GET
// ======================================================

function handleGet_(action, p) {
  if (action === 'ping') return { ok: true, pong: true, version: M8.VERSION, time: Math.floor(Date.now() / 1000) };

  if (action === 'dashboard_data') return M11_dataReply_(p);        // M11 (DashboardServer.gs): same data as the page, JSON

  if (action === 'pull' || action === 'roster') {
    if (typeof p.key !== 'string' || !safeEqual_(p.key, getKey_())) return { ok: false, error: 'bad key' };
    var ss = getSs_();
    var all;
    if (typeof SJ_on_ === 'function' && SJ_on_(ss)) {                   // v6: the people of THIS board (DEVICE_ID ...-01 / ...-02)
      var board = SJ_boardOf_(p.device);
      if (!board) return { ok: false, error: 'unknown board: DEVICE_ID must end with 01 or 02' };
      all = SJ_roster_(ss, board);
    } else {
      all = parseStudents_(readStudentRows_(ss)).roster;
    }
    var out = { ok: true, settings: { duplicateWindowSec: getDupSec_(ss) }, total: all.length };
    // v5: a big class in pages: ?from=<slot>&max=<n> -> roster from that slot on, "next" = first slot of the next page (0 = done)
    var max = toInt_(p.max), from = toInt_(p.from);
    if (max >= 1) {
      max = Math.min(max, 100);
      var rest = all.filter(function (r) { return r.slot >= (from >= 1 ? from : 1); });
      out.roster = rest.slice(0, max);
      out.next = rest.length > max ? rest[max].slot : 0;
    } else {
      out.roster = all;                                                   // v4 boards: everything at once
    }
    return out;
  }
  return { ok: false, error: 'unknown action' };
}


// ======================================================
// STUDENTS  (Students tab: StudentID | FullName | GroupName | FingerprintID)
// ======================================================

function utf8Len_(cp) { return cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4; }

// Same rules as M6: no control chars, no comma, no quote; length in BYTES (firmware uses strlen)
function cleanText_(value, maxBytes) {
  var s = String(value === null || value === undefined ? '' : value)
            .replace(/[\u0000-\u001f\u007f,"]/g, ' ').replace(/\s+/g, ' ').trim();
  var out = '', bytes = 0, chars = Array.from(s);
  for (var i = 0; i < chars.length; i++) {
    var b = utf8Len_(chars[i].codePointAt(0));
    if (bytes + b > maxBytes) break;
    out += chars[i]; bytes += b;
  }
  return out.trim();
}

function toInt_(v) {
  if (typeof v === 'number') return isInt_(v) ? v : NaN;
  var s = String(v === null || v === undefined ? '' : v).trim();
  return /^[0-9]{1,10}$/.test(s) ? parseInt(s, 10) : NaN;
}

// rows = [[slot, uid, group, name], ...]
function parseStudents_(rows) {
  var roster = [], skipped = [], seenSlot = {}, seenUid = {};
  for (var i = 0; i < rows.length; i++) {
    var r = rows[i];
    if (r.every(function (c) { return String(c === null || c === undefined ? '' : c).trim() === ''; })) continue;
    var slot = toInt_(r[0]), uid = toInt_(r[1]);
    var group = cleanText_(r[2], M8.GROUP_MAX), name = cleanText_(r[3], M8.NAME_MAX);
    var why = null;
    if (!(slot >= 1 && slot <= M8.MAX_STUDENTS)) why = 'FingerprintID must be 1..' + M8.MAX_STUDENTS;
    else if (!(uid >= 1 && uid <= M8.UID_MAX))   why = 'StudentID must be 1..999999999';
    else if (!group)                             why = 'GroupName is empty';
    else if (!name)                              why = 'FullName is empty';
    else if (seenSlot[slot])                     why = 'FingerprintID repeated';
    else if (seenUid[uid])                       why = 'StudentID repeated';
    if (why) { skipped.push({ row: i + 2, reason: why }); continue; }
    seenSlot[slot] = true; seenUid[uid] = true;
    roster.push({ slot: slot, uid: uid, group: group, name: name });
  }
  roster.sort(function (a, b) { return a.slot - b.slot; });
  return { roster: roster, skipped: skipped };
}

// Students tab -> [[slot, uid, group, name]]
function readStudentRows_(ss) {
  var sh = ss.getSheetByName(M8.SHEET_STUDENTS);
  if (!sh || sh.getLastRow() < 2) return [];
  return sh.getRange(2, 1, sh.getLastRow() - 1, 4).getValues()
           .map(function (r) { return [r[3], r[0], r[2], r[1]]; });
}

// optional: a row "duplicateWindowSec | <seconds>" anywhere in Settings column A/B
function getDupSec_(ss) {
  var sh = ss.getSheetByName(M8.SHEET_SETTINGS), v = NaN;
  if (sh && sh.getLastRow() >= 1) {
    var rows = sh.getRange(1, 1, sh.getLastRow(), 2).getValues();
    for (var i = 0; i < rows.length; i++) {
      if (String(rows[i][0]).trim() === 'duplicateWindowSec') { v = toInt_(rows[i][1]); break; }
    }
  }
  return (v >= M8.DUP_MIN_SEC && v <= M8.DUP_MAX_SEC) ? v : M8.DEFAULT_DUP_SEC;
}


// ======================================================
// HELPERS
// ======================================================

// UTC epoch -> spreadsheet date number in fixed UTC+2 (exactly what the device LCD shows)
function toSheetDate_(epoch) { return (epoch + M8.TZ_OFFSET_HOURS * 3600) / 86400 + 25569; }

function pad2_(n) { return (n < 10 ? '0' : '') + n; }
function localText_(epoch) {
  var d = new Date((epoch + M8.TZ_OFFSET_HOURS * 3600) * 1000);
  return d.getUTCFullYear() + '-' + pad2_(d.getUTCMonth() + 1) + '-' + pad2_(d.getUTCDate()) + ' ' +
         pad2_(d.getUTCHours()) + ':' + pad2_(d.getUTCMinutes()) + ':' + pad2_(d.getUTCSeconds());
}

function getKey_() {
  var k = PropertiesService.getScriptProperties().getProperty('SYNC_KEY');
  return k ? k : M8.DEFAULT_KEY;
}

function getSs_() {
  var ss = SpreadsheetApp.getActiveSpreadsheet();
  if (ss) return ss;
  var id = PropertiesService.getScriptProperties().getProperty('SHEET_ID');
  if (!id) throw new Error('Script is not bound to a spreadsheet and SHEET_ID is not set');
  return SpreadsheetApp.openById(id);
}

// creates a tab only if it is missing (never rewrites an existing one)
function getSheet_(ss, name, headers) {
  var sh = ss.getSheetByName(name);
  if (!sh) sh = ss.insertSheet(name);
  if (sh.getLastRow() === 0) { sh.getRange(1, 1, 1, headers.length).setValues([headers]); sh.setFrozenRows(1); }
  return sh;
}

function deviceLog_(device, event, detail) {
  try {
    var sh = getSheet_(getSs_(), M8.SHEET_DEVICELOG, DEVICELOG_HEADERS);
    var now = Math.floor(Date.now() / 1000);
    var row = Math.max(sh.getLastRow(), 1) + 1;
    sh.getRange(row, 1, 1, 4).setValues([[toSheetDate_(now), device, event, detail]]);
    sh.getRange(row, 1).setNumberFormat(M8.DATE_FORMAT);
  } catch (err) { console.error('deviceLog: ' + err); }
}

function esc_(s) {
  return String(s).replace(/[&<>"']/g, function (c) { return { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]; });
}

// Without the key: no names. With ?key=...: today's scans.
function statusPageHtml_(p) {
  var ss = getSs_(), now = Math.floor(Date.now() / 1000);
  var ready = readySessions_(ss);
  var h = '<div style="font-family:Arial,sans-serif;max-width:720px;margin:16px auto;padding:0 12px">' +
          '<h2>Attendance server</h2><p>' + esc_(M8.VERSION) + ' &middot; session Ready now: ' +
          esc_(ready.length ? ready.join(', ') : 'none') + '</p>';
  if (typeof p.key === 'string' && safeEqual_(p.key, getKey_())) {
    var sh = ss.getSheetByName(M8.SHEET_SCAN);
    var vals = sh.getRange(M8.SCAN_FIRST_ROW, 1, M8.SCAN_LAST_ROW - 1, 6).getDisplayValues();
    var names = {};
    parseStudents_(readStudentRows_(ss)).roster.forEach(function (s) { names[s.slot] = s.name; });
    var today = localText_(now).slice(0, 10), list = '';
    vals.forEach(function (r) {
      if (!r[0] || !/^E\d+-\d+$/.test(r[0])) return;
      var ep = Number(r[0].slice(1, r[0].indexOf('-')));
      if (localText_(ep).slice(0, 10) !== today) return;
      list += '<li>' + esc_(localText_(ep).slice(11)) + ' &middot; ' + esc_(names[r[2]] || ('#' + r[2])) +
              ' &middot; ' + esc_(r[1]) + ' &middot; ' + esc_(r[5] || r[4]) + '</li>';
    });
    h += '<h3>Today</h3><ul>' + (list || '<li>no scans today</li>') + '</ul>';
  } else {
    h += '<p>Open the Google Sheet (Session View) for attendance.</p>';
  }
  return h + '</div>';
}


// ======================================================
// SETUP + MENU
// ======================================================

// Run once from the editor. Checks the tabs, creates Session_Log + Device_Log, sets the key.
function setup() {
  var ss = getSs_(), missing = [];
  [M8.SHEET_SCAN, M8.SHEET_STUDENTS, M8.SHEET_SESSION].forEach(function (n) { if (!ss.getSheetByName(n)) missing.push(n); });
  if (missing.length) throw new Error('This is not the course sheet - missing tab(s): ' + missing.join(', '));
  getSheet_(ss, M8.SHEET_SESSIONLOG, SESSIONLOG_HEADERS);
  getSheet_(ss, M8.SHEET_DEVICELOG, DEVICELOG_HEADERS);
  var props = PropertiesService.getScriptProperties();
  if (!props.getProperty('SYNC_KEY')) props.setProperty('SYNC_KEY', M8.DEFAULT_KEY);
  var skipped = parseStudents_(readStudentRows_(ss)).skipped;
  skipped.forEach(function (s) { console.log('Students row ' + s.row + ' not sent to the device: ' + s.reason); });
  console.log('M8 setup done. Key is "' + getKey_() + '" - change it in Project Settings > Script Properties AND in sync_config.h.');
}

function onOpen() {
  try {
    SpreadsheetApp.getUi().createMenu('M8 Attendance')
      .addItem('Set up', 'setup')
      .addItem('Run self-test', 'selfTest')
      .addSeparator()
      .addItem('Import class list (Excel / CSV)...', 'M10_openImportDialog')     // Import.gs
      .addItem('Import from the "Import" tab', 'M10_importFromTab')
      .addSeparator()
      .addItem('Weekly attendance: set up / update tabs', 'WK_setup')          // Weekly.gs (v5, all groups)
      .addItem('Weekly attendance: update marks now', 'WK_updateMarks')
      .addItem('Weekly attendance: refresh Group View', 'WK_refreshView')
      .addSeparator()
      .addItem('All subjects: set up', 'SJ_setup')                            // Subjects.gs (v6)
      .addItem('All subjects: update marks now', 'SJ_updateMarks')
      .addItem('All subjects: update boards (after changing a Board cell)', 'SJ_updateBoards')
      .addItem('All subjects: refresh Lecture View', 'SJ_refreshView')
      .addToUi();
  } catch (err) { /* no UI */ }
}


// ======================================================
// SELF-TEST  (7 cases)  -  runs on a scratch COPY of ScanLog, deleted afterwards
// ======================================================

function selfTest() {
  var results = [];
  function check(ok, label) { results.push({ ok: !!ok, label: label }); console.log((ok ? 'PASS ' : 'FAIL ') + label); }

  var ss = getSs_(), key = getKey_();
  var old = ss.getSheetByName(M8.SHEET_SELFTEST);
  if (old) ss.deleteSheet(old);
  var t = ss.getSheetByName(M8.SHEET_SCAN).copyTo(ss).setName(M8.SHEET_SELFTEST);
  t.getRange(M8.SCAN_FIRST_ROW, 1, M8.SCAN_LAST_ROW - 1, 4).clearContent();
  t.getRange(M8.SCAN_FIRST_ROW, M8.SCAN_NOTE_COL, M8.SCAN_LAST_ROW - 1, 1).clearContent();

  function rowsNow() {
    return t.getRange(M8.SCAN_FIRST_ROW, 1, M8.SCAN_LAST_ROW - 1, 1).getValues()
            .filter(function (r) { return String(r[0]).trim() !== ''; }).length;
  }
  var base = 4000000000, counter = 0;                 // year 2096: cannot collide with real scans
  function makeEvents(n) {
    var out = [];
    for (var i = 0; i < n; i++, counter++) {
      var slot = 1 + (counter % M8.MAX_STUDENTS), epoch = base + counter * 11;
      out.push({ id: 'E' + epoch + '-' + slot, slot: slot, uid: 900000000 + slot, epoch: epoch,
                 status: (Math.floor(counter / M8.MAX_STUDENTS) % 2) ? 'OUT' : 'IN' });
    }
    return out;
  }
  function body(events, k) { return JSON.stringify({ key: k === undefined ? key : k, device: 'SELFTEST', test: true, events: events }); }

  console.log('====== M8 SELF-TEST (7 cases, scratch tab ' + M8.SHEET_SELFTEST + ') ======');
  try {
    var fifty = makeEvents(50), allAcked = true;
    [[0, 20], [20, 40], [40, 50]].forEach(function (r) {
      var res = handlePost_(body(fifty.slice(r[0], r[1])));
      if (!res.ok || res.ack.length !== r[1] - r[0]) allAcked = false;
    });
    check(allAcked && rowsNow() === 50, '1: 50 events give 50 rows');

    allAcked = true;
    [[0, 20], [20, 40], [40, 50]].forEach(function (r) {
      var res = handlePost_(body(fifty.slice(r[0], r[1])));
      if (!res.ok || res.ack.length !== r[1] - r[0] || res.stored !== 0) allAcked = false;
    });
    check(allAcked && rowsNow() === 50, '2: resend still 50 rows (duplicates skipped, still acknowledged)');

    var good = makeEvents(1)[0];
    function withEv(patch) { var o = JSON.parse(JSON.stringify(good)); for (var f in patch) o[f] = patch[f]; return o; }
    var bad = ['', 'not json {', '[]', JSON.stringify({ key: key }), JSON.stringify({ key: key, events: 'x' }),
               JSON.stringify({ key: key, events: [] }), body([withEv({ id: 'X1-1' })]), body([withEv({ status: 'MAYBE' })]),
               body([withEv({ slot: 99 })]), body([withEv({ epoch: 'abc' })])];
    var before = rowsNow(), allRejected = true;
    bad.forEach(function (pl) { var res = handlePost_(pl); if (res.ok !== false || !res.error || res.ack !== undefined) allRejected = false; });
    check(allRejected && rowsNow() === before, '3: 10 malformed payloads give an error reply and no rows');

    before = rowsNow();
    var wk = handlePost_(body(makeEvents(3), 'wrong-key'));
    check(wk.ok === false && wk.ack === undefined && rowsNow() === before, '4: wrong key rejected, no ack, no rows');

    // The real /exec link. getService().getUrl() can return the editor-only /dev link,
    // which answers anonymous requests with an HTML error page -> use WEBAPP_URL if set.
    var url = PropertiesService.getScriptProperties().getProperty('WEBAPP_URL') || ScriptApp.getService().getUrl(), okParallel = false;
    console.log('     case 5 uses: ...' + String(url).slice(-12));
    if (url && !/\/exec$/.test(url)) {
      console.log('     that is not the /exec link: add Script Property WEBAPP_URL = your Web app URL (ending in /exec), run again');
    } else if (url) {
      var a = makeEvents(20), b = makeEvents(20);
      before = rowsNow();
      var opt = function (evs) {
        // no Authorization header: the web app is open to "Anyone" (like the ESP32); a token
        // without the Drive scope makes Google answer with an HTML error page instead
        return { url: url, method: 'post', contentType: 'application/json', payload: body(evs),
                 muteHttpExceptions: true, followRedirects: false };
      };
      var rs = UrlFetchApp.fetchAll([opt(a), opt(b)]);
      // Like the ESP32: Apps Script answers a POST with 302 -> fetch the reply with a GET.
      // (UrlFetchApp's own followRedirects re-POSTs and gets an HTML error page.)
      var texts = rs.map(function (r) {
        var code = r.getResponseCode ? r.getResponseCode() : 200;
        if (code === 301 || code === 302 || code === 303) {
          var h = r.getHeaders(), loc = h.Location || h.location;
          return loc ? UrlFetchApp.fetch(loc, { muteHttpExceptions: true }).getContentText() : '';
        }
        return r.getContentText();
      });
      var parsed = texts.map(function (t) { try { return JSON.parse(t); } catch (e) { return null; } });
      SpreadsheetApp.flush();                    // see the rows the two web-app executions wrote
      var after = rowsNow();
      var stored = parsed.map(function (p) { return p ? p.stored : '?'; });
      console.log('     rows before ' + before + ', after ' + after + ' | stored by the two calls: ' + stored.join(' + '));
      okParallel = parsed[0] && parsed[1] && parsed[0].ok && parsed[1].ok && parsed[0].ack.length === 20 &&
                   parsed[1].ack.length === 20 && parsed[0].stored + parsed[1].stored === 40 && after === before + 40;
      if (!okParallel) console.log('     HTTP ' + rs.map(function (r) { return r.getResponseCode ? r.getResponseCode() : '?'; }).join(',') +
                                   ' | replies: ' + texts.map(function (t) { return String(t).slice(0, 80); }).join(' | '));
    } else {
      console.log('     no web-app URL yet: deploy first, then run again');
    }
    check(okParallel, '5: two parallel posts (UrlFetchApp.fetchAll) lose nothing');

    var t0 = Date.now(), r20 = handlePost_(body(makeEvents(20))), ms = Date.now() - t0;
    console.log('     20-event reply took ' + ms + ' ms');
    check(r20.ok && r20.ack.length === 20 && ms <= 3000, '6: 20-event reply in <= 3 s');

    var fixture = parseStudents_([[1, 202600001, 'H2', 'Ali'], ['2', '000000002', 'H2', 'Mona, "Z"'],
                                  [3, 202600001, 'H2', 'Dup uid'], [1000, 5, 'H2', 'Bad slot'], [4, 0, 'H2', 'Bad uid'],
                                  [5, 123456789, '', 'No group'], ['', '', '', '']]);
    var fixOk = fixture.roster.length === 2 && fixture.roster[1].uid === 2 &&
                fixture.roster[1].name.indexOf(',') < 0 && fixture.skipped.length === 4;
    var live = handleGet_('pull', { key: key });
    var liveOk = live.ok === true && JSON.stringify(live.roster) === JSON.stringify(parseStudents_(readStudentRows_(ss)).roster);
    var noKey = handleGet_('pull', { key: 'nope' });
    check(fixOk && liveOk && noKey.ok === false && noKey.roster === undefined, '7: roster JSON matches the Students tab');
  } catch (err) {
    check(false, 'self-test crashed: ' + err);
  }

  ss.deleteSheet(t);
  var passed = results.filter(function (r) { return r.ok; }).length;
  console.log('====== M8 RESULT: ' + passed + ' passed, ' + (results.length - passed) + ' failed ======');
  return { passed: passed, failed: results.length - passed, results: results };
}
