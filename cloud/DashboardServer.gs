/**
 * ======================================================
 * M11 - JAVASCRIPT DASHBOARD (server side)   file: DashboardServer.gs      M11-1.0-Dashboard
 * ======================================================
 *
 * The instructor opens   <web-app /exec URL>?action=dashboard&key=<DASHBOARD_KEY>   (link: run M11_setupDashboardKey)
 * and sees who is in the room.  The page is Dashboard.html (plain JavaScript, no framework);
 * it calls getDashboardData(date, group) every 30 s.
 *
 * WHERE THE NUMBERS COME FROM  (nothing is calculated twice, nothing is written)
 *   M8  Code.gs   scans are written into ScanLog A:D (+ Session_Log).  Code.gs routes the two
 *                 GET actions below to this file and uses getKey_() / safeEqual_() / localText_().
 *   M9  Calc.gs   M9_computeSession_ / M9_optsFor_ / M9_round_  = the rules of Session View
 *   M10 Stats.gs  M10_read_ / M10_opts_  = ScanLog + Students + Session View + Settings, ALL groups
 *   => for group H2 every number equals Session View / M9_Report; for every group it equals Group_Report.
 *
 * READS   ScanLog A:D, Students A:D, Session View B3:I4 + H4, Settings!B2     (through M10_read_)
 * WRITES  nothing at all.
 *
 * PUBLIC (callable from the page through google.script.run)
 *   getDashboardData(date, group[, opts])   opts = { key, session }   -> plain object, see M11_build_
 *       date   'YYYY-MM-DD' (spreadsheet time zone) or '' = the latest day that has scans
 *       group  a GroupName from Students, or '' = H2 if it exists, else the first group
 *       opts.key      must equal Script Property DASHBOARD_KEY (NOT the ESP32's SYNC_KEY) - M11_setupDashboardKey
 *       opts.session  optional; when a day has several sessions, which one (default: the last one)
 *   M11_selfTest()  / M11_fst11()   run from the editor
 *
 * ROUTES (added to Code.gs, 2 lines each)
 *   GET ?action=dashboard&key=<DASHBOARD_KEY>   the page   (wrong / missing key -> a page without any names)
 *   GET ?action=dashboard_data&key=..&date=..&group=..&session=..    the same data as JSON
 *
 * Every helper is named M11_...  so nothing can clash with M8 / M9 / M10.
 * ======================================================
 */

var M11_CFG = {
  VERSION:     'M11-1.0-Dashboard',
  REFRESH_MS:  30000,                    // FST-11: a scan must show within 30 s of syncing
  DATE_RE:     /^[0-9]{4}-[0-9]{2}-[0-9]{2}$/,
  AWAITING:    'Awaiting check-out'
};


/* ======================================================
 * PURE HELPERS  (no Google services)
 * ====================================================== */

// date serial (days since 1899-12-30, spreadsheet time zone) -> 'YYYY-MM-DD'
function M11_dateStr_(serial) {
  var d = new Date((Math.floor(serial + 1e-9) - 25569) * 86400000);
  return d.getUTCFullYear() + '-' + pad2_(d.getUTCMonth() + 1) + '-' + pad2_(d.getUTCDate());
}

// date serial -> 'HH:MM:SS'
function M11_timeStr_(serial) {
  var s = Math.round((serial - Math.floor(serial + 1e-9)) * 86400);
  if (s >= 86400) s = 86399;
  return pad2_(Math.floor(s / 3600)) + ':' + pad2_(Math.floor(s / 60) % 60) + ':' + pad2_(s % 60);
}

function M11_num_(v) { return (typeof v === 'number' && isFinite(v)) ? v : null; }

// {code: {date, first, last}} from the valid scans (a session belongs to the day of its first scan)
function M11_sessionInfo_(d) {
  var info = {};
  d.scans.forEach(function (x) {
    var i = info[x.session] || (info[x.session] = { first: x.at, last: x.at, n: 0 });
    if (x.at < i.first) i.first = x.at;
    if (x.at > i.last) i.last = x.at;
    i.n++;
  });
  Object.keys(info).forEach(function (k) { info[k].date = M11_dateStr_(info[k].first); });
  return info;
}

function M11_pickGroup_(groups, wanted) {
  if (wanted && groups.indexOf(wanted) >= 0) return wanted;
  if (groups.indexOf(M9_CFG.GROUP) >= 0) return M9_CFG.GROUP;
  return groups.length ? groups[0] : '';
}

/**
 * d = M10_read_ result {sessions, status, students, scans, settingsB2, demoH4}.
 * Returns the whole payload for one (date, group[, session]).  Never throws for odd filters.
 */
function M11_build_(d, date, group, session) {
  var info = M11_sessionInfo_(d);
  var groups = [];
  d.students.forEach(function (s) { if (groups.indexOf(s.group) < 0) groups.push(s.group); });

  var dates = [];
  Object.keys(info).forEach(function (k) { if (dates.indexOf(info[k].date) < 0) dates.push(info[k].date); });
  dates.sort().reverse();

  var wantDate = date ? String(date) : (dates.length ? dates[0] : '');
  var useGroup = M11_pickGroup_(groups, group ? String(group) : '');

  // sessions of that day, earliest first scan first (v5/v6: only lectures this group's students scanned in, when there are any)
  var daySessions = Object.keys(info).filter(function (k) { return info[k].date === wantDate; })
    .sort(function (a, b) { return info[a].first - info[b].first; });
  var gfp = {}; d.students.forEach(function (s) { if (s.group === useGroup) gfp[String(s.fp)] = true; });
  var ofGroup = daySessions.filter(function (k) { return d.scans.some(function (x) { return x.session === k && gfp[String(x.fp)]; }); });
  var allDay = daySessions;
  if (ofGroup.length) daySessions = ofGroup;
  var chosen = (session && allDay.indexOf(String(session)) >= 0) ? String(session)       // asked for by name: always honoured
             : (daySessions.length ? daySessions[daySessions.length - 1] : '');
  if (chosen && daySessions.indexOf(chosen) < 0) daySessions = allDay;

  var out = {
    ok: true, version: M11_CFG.VERSION, refreshMs: M11_CFG.REFRESH_MS,
    date: wantDate, group: useGroup, groups: groups, dates: dates.slice(0, 31),
    sessions: daySessions.map(function (k) { return { code: k, status: d.status[k] || '' }; }),
    session: chosen, status: chosen ? (d.status[chosen] || '') : '',
    empty: true, emptyReason: '', threshold: '', thresholdPct: null, required: null, average: null, averageLabel: '',
    cards: { enrolled: 0, checkedIn: 0, completed: 0, pending: 0, average: null },
    scanCount: 0, lastScan: '', students: []
  };

  var groupStudents = d.students.filter(function (s) { return s.group === useGroup; });
  out.cards.enrolled = groupStudents.length;

  if (!groups.length) { out.emptyReason = 'No students in the Students tab yet.'; return out; }
  if (!chosen)        { out.emptyReason = 'No scans on ' + (wantDate || 'any day') + '.'; return out; }

  var res = M9_computeSession_(d.scans, groupStudents, chosen, M10_opts_(d, chosen, useGroup));
  out.thresholdPct = res.threshold === null ? null : Math.round(res.threshold * 100);
  out.threshold = out.thresholdPct === null ? '' : out.thresholdPct + '%';
  out.required = res.required;
  out.average = res.average === null ? null : M9_round_(res.average, 2);
  out.averageLabel = res.average === null ? M11_CFG.AWAITING : String(out.average);

  var mineAll = d.scans.filter(function (x) {
    return x.session === chosen && groupStudents.some(function (s) { return String(s.fp) === String(x.fp); });
  });
  out.scanCount = mineAll.length;
  if (mineAll.length) out.lastScan = M11_timeStr_(Math.max.apply(null, mineAll.map(function (x) { return x.at; })));

  res.rows.forEach(function (r) {
    var mine = mineAll.filter(function (x) { return String(x.fp) === String(r.fp); });
    var ins = mine.filter(function (x) { return x.dir === 'IN'; }).map(function (x) { return x.at; });
    var outs = mine.filter(function (x) { return x.dir === 'OUT'; }).map(function (x) { return x.at; });
    var inAt = ins.length ? Math.min.apply(null, ins) : null;
    var outAt = outs.length ? Math.max.apply(null, outs) : null;
    out.students.push({
      fp: r.fp, id: r.id, name: r.name, group: r.group,
      checkIn: r.checkIn, checkOut: r.checkOut, minutes: M11_num_(r.minutes),
      earned: r.earned, grade: r.grade === '' ? '' : r.grade,
      state: r.checkIn === 'No' ? 'Absent' : (r.checkOut === 'Pending' ? 'Pending' : 'Completed'),
      inAt: inAt, outAt: outAt,
      inText: inAt === null ? '' : M11_timeStr_(inAt), outText: outAt === null ? '' : M11_timeStr_(outAt)
    });
    if (r.checkIn === 'Yes') out.cards.checkedIn++;
    if (r.checkOut === 'Yes') out.cards.completed++;
    if (r.checkOut === 'Pending') out.cards.pending++;
  });
  out.cards.average = out.average;
  out.empty = out.scanCount === 0;
  if (out.empty) out.emptyReason = 'No scans for group ' + useGroup + ' on ' + wantDate + '.';
  return out;
}


/* ======================================================
 * SHEET + PUBLIC ENTRY POINTS
 * ====================================================== */

function M11_error_(msg) {
  return { ok: false, version: M11_CFG.VERSION, error: String(msg) };
}

// reads the sheet (read-only) and builds the payload; no key check - callers do that
function M11_data_(date, group, session) {
  var t0 = Date.now();
  if (date && !M11_CFG.DATE_RE.test(String(date))) return M11_error_('Date must look like 2026-12-06');
  var ss = getSs_();
  var d;
  if (typeof SJ_on_ === 'function' && SJ_on_(ss)) {                     // v6: groups are "CA H2", "MATH3 A1" ...
    d = SJ_read_(ss);
    var gl = []; d.students.forEach(function (s) { if (gl.indexOf(s.group) < 0) gl.push(s.group); });
    var use = (group && gl.indexOf(String(group)) >= 0) ? String(group) : (gl[0] || '');
    var subj = use.split(' ')[0];
    if (d.thresholds[subj] !== undefined) d.settingsB2 = d.thresholds[subj];
    group = use;
  } else {
    d = (typeof WK_on_ === 'function' && WK_on_(ss)) ? WK_read_(ss) : M10_read_(ss);   // v5: all groups, lectures A1-W1 ...
  }
  var out = M11_build_(d, date, group, session);
  out.generatedAt = Math.floor(Date.now() / 1000);
  out.generatedText = localText_(out.generatedAt).slice(11);
  out.ms = Date.now() - t0;
  return out;
}

// FIX (M11 review): the dashboard has its OWN key (Script Property DASHBOARD_KEY), never the ESP32's
// SYNC_KEY, so the instructor's link cannot be used to send scans.  Not set (or equal to SYNC_KEY) -> closed.
function M11_dashKey_() {
  var k = PropertiesService.getScriptProperties().getProperty('DASHBOARD_KEY');
  k = k ? String(k).trim() : '';
  return (k !== '' && k !== getKey_()) ? k : '';
}

function M11_keyOk_(key) {
  var k = M11_dashKey_();
  return k !== '' && typeof key === 'string' && key !== '' && safeEqual_(key, k);
}

// The web-app link (Script Property WEBAPP_URL, set during M8 setup) or the current deployment's URL
function M11_appUrl_() {
  var u = PropertiesService.getScriptProperties().getProperty('WEBAPP_URL');
  if (!u) { try { u = ScriptApp.getService().getUrl(); } catch (e) { u = ''; } }
  return String(u || '').trim();
}

/**
 * Run once in the editor: creates the dashboard key (only if there is none) and logs the instructor's link.
 * To make a new key later: delete Script Property DASHBOARD_KEY, then run this again (the old link stops working).
 * Returns nothing (any web visitor could call it; the key and the link go only to YOUR execution log).
 */
function M11_setupDashboardKey() {
  var props = PropertiesService.getScriptProperties(), k = M11_dashKey_();
  if (!k) {
    k = 'dash-' + Utilities.getUuid().replace(/-/g, '').slice(0, 20);
    props.setProperty('DASHBOARD_KEY', k);
    console.log('New dashboard key created.');
  }
  var url = M11_appUrl_();
  console.log('Instructor dashboard link (keep it private):\n' +
              (url ? url : '<your /exec URL>') + '?action=dashboard&key=' + encodeURIComponent(k));
}

/** Called by Dashboard.html through google.script.run.  Never throws: errors come back as {ok:false}. */
function getDashboardData(date, group, opts) {
  try {
    var o = opts || {};
    if (!M11_keyOk_(o.key)) return M11_error_('bad key');
    return M11_data_(date ? String(date) : '', group ? String(group) : '', o.session ? String(o.session) : '');
  } catch (err) {
    console.error('getDashboardData failed: ' + err);
    return M11_error_(err && err.message ? err.message : err);
  }
}

// GET ?action=dashboard_data   (called from Code.gs handleGet_)
function M11_dataReply_(p) {
  p = p || {};
  return getDashboardData(p.date || '', p.group || '', { key: p.key, session: p.session || '' });
}

// "</script>" or "<!--" inside the key must never end the script block of the page
function M11_jsonForHtml_(obj) {
  return JSON.stringify(obj).replace(/</g, '\\u003c').replace(/>/g, '\\u003e').replace(/&/g, '\\u0026')
                            .replace(/\u2028/g, '\\u2028').replace(/\u2029/g, '\\u2029');
}

// GET ?action=dashboard   (called from Code.gs doGet).  Without the right key: a page with no names in it.
function M11_page_(p) {
  p = p || {};
  if (!M11_keyOk_(p.key)) {
    return HtmlService.createHtmlOutput(
      '<div style="font-family:Arial,sans-serif;max-width:520px;margin:24px auto;padding:0 12px">' +
      '<h2>Attendance dashboard</h2><p>This page needs the dashboard key. Open the link that ' +
      '<code>M11_setupDashboardKey</code> writes in the Apps Script Execution log.</p></div>')
      .setTitle('Attendance dashboard')
      .addMetaTag('viewport', 'width=device-width, initial-scale=1');
  }
  var t = HtmlService.createTemplateFromFile('Dashboard');
  t.cfgJson = M11_jsonForHtml_({ key: p.key, refreshMs: M11_CFG.REFRESH_MS, version: M11_CFG.VERSION,
                                 dataUrl: ScriptApp.getService().getUrl() || '' });
  return t.evaluate().setTitle('Attendance dashboard')
          .addMetaTag('viewport', 'width=device-width, initial-scale=1');
}


/* ======================================================
 * LINK CHECKS  (run from the editor; read-only)
 * ====================================================== */

/**
 * FST-11 helper.  Step 1: run it, note the number.  Step 2: scan a finger on the board and wait for the sync
 * (or add a row to ScanLog).  Step 3: run it again - the number must go up.  Then open the dashboard:
 * the same scan must show there within 30 s.
 */
function M11_fst11() {
  var out = M11_data_('', '', '');
  var msg = 'M11 FST-11: ' + (out.ok ? (out.scanCount + ' valid scan(s) for group ' + out.group + ' on ' + out.date +
            ' (session ' + (out.session || '-') + '), last scan ' + (out.lastScan || '-') + ', read in ' + out.ms + ' ms') : out.error);
  console.log(msg);
  return msg;                                   // a summary only: no names (any web visitor could call this)
}

/** The dashboard must show exactly what M9 (= Session View rules) computes.  Writes nothing. */
function M11_crossCheckM9() {
  var d = M10_read_(getSs_()), info = M11_sessionInfo_(d), diffs = [], n = 0;
  Object.keys(info).forEach(function (code) {
    var out = M11_build_(d, info[code].date, M9_CFG.GROUP, code);
    var groupStudents = d.students.filter(function (s) { return s.group === M9_CFG.GROUP; });
    var res = M9_computeSession_(d.scans, groupStudents, code, M10_opts_(d, code, M9_CFG.GROUP));
    res.rows.forEach(function (r, i) {
      var s = out.students[i]; n++;
      if (!s || s.checkIn !== r.checkIn || s.checkOut !== r.checkOut || s.minutes !== r.minutes || s.earned !== r.earned) {
        diffs.push(code + ' FP ' + r.fp);
      }
    });
  });
  console.log('M11 cross-check vs M9: ' + (diffs.length ? diffs.length + ' difference(s): ' + diffs.join(', ') : 'all ' + n + ' student rows match'));
  return diffs.length === 0;
}

/**
 * 7 cases on hand-made data (no sheet needed, nothing written).
 * Day 2026-12-06 = serial 46362.  Times are minutes after 00:00.
 */
function M11_selfTest() {
  var D = 46362, T = function (h, m) { return D + (h * 60 + m) / 1440; };
  var students = [
    { id: '1', name: 'Ali',  group: 'H2', fp: 1 }, { id: '2', name: 'Mona', group: 'H2', fp: 2 },
    { id: '3', name: 'Omar', group: 'H2', fp: 3 }, { id: '4', name: 'Sara', group: 'H3', fp: 4 }
  ];
  var scans = [
    { session: 'CAH2001', fp: 1, at: T(9, 0),  dir: 'IN' }, { session: 'CAH2001', fp: 1, at: T(10, 40), dir: 'OUT' },   // 100
    { session: 'CAH2001', fp: 2, at: T(9, 5),  dir: 'IN' }, { session: 'CAH2001', fp: 2, at: T(9, 45),  dir: 'OUT' },   // 40
    { session: 'CAH2001', fp: 3, at: T(9, 10), dir: 'IN' },                                                              // pending
    { session: 'CAH2001', fp: 4, at: T(9, 0),  dir: 'IN' }, { session: 'CAH2001', fp: 4, at: T(9, 30),  dir: 'OUT' },   // H3: 30
    { session: 'CAH2002', fp: 1, at: T(9, 0) + 1, dir: 'IN' }                                                            // next day
  ];
  var base = { sessions: ['CAH2001', 'CAH2002'], status: { CAH2001: 'Closed', CAH2002: 'Ready' }, students: students,
               scans: scans, settingsB2: '50% of average', demoH4: '0% of average' };
  var fails = [], pass = 0;
  function check(c, label) { if (c) pass++; else fails.push(label); }

  var a = M11_build_(base, '2026-12-06', 'H2', '');
  check(a.ok && a.session === 'CAH2001' && a.group === 'H2' && !a.empty, '1 data for the day and group');
  check(a.cards.enrolled === 3 && a.cards.checkedIn === 3 && a.cards.completed === 2 && a.cards.pending === 1, '2 summary cards');
  check(a.average === 70 && a.required === 35 && a.threshold === '50%', '3 average 70, required 35 at 50%');
  var byName = {}; a.students.forEach(function (s) { byName[s.name] = s; });
  check(byName.Ali.minutes === 100 && byName.Ali.earned === 'Yes' && byName.Mona.minutes === 40 && byName.Mona.earned === 'Yes' &&
        byName.Omar.state === 'Pending' && byName.Omar.earned === '', '4 minutes, earned, pending');
  check(byName.Ali.inText === '09:00:00' && byName.Ali.outText === '10:40:00', '5 check-in / check-out times');
  var b = M11_build_(base, '2026-12-06', 'H3', '');
  check(b.cards.enrolled === 1 && b.cards.completed === 1 && b.average === 30, '6 another group');
  var c = M11_build_(base, '2026-01-01', 'H2', '');
  check(c.ok && c.empty && c.students.length === 0 && c.emptyReason.indexOf('2026-01-01') >= 0, '7 a day without scans is the empty state');

  console.log('M11 selfTest: ' + pass + ' passed, ' + fails.length + ' failed' + (fails.length ? '  -> ' + fails.join('; ') : ''));
  return fails.length === 0;
}
