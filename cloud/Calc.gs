/**
 * ======================================================
 * M9 - CALCULATION ENGINE   (course-Sheet edition, v2)      file: Calc.gs
 * ======================================================
 *
 * In this course Sheet the LIVE numbers come from Session View's formulas
 * (check-in/out, minutes, group average, required time, earned mark, grade).
 * M9 is the INDEPENDENT engine: it recalculates every session from the raw
 * scans with the same rules and proves Session View right (or shows where not).
 *
 *   READS  ScanLog A:D   EventID | SessionID | FingerprintID | ScannedAt   (rows 2..501)
 *          Students A:D  StudentID | FullName | GroupName | FingerprintID  (rows 2..21)
 *          Session View  B2 selected session, B3:I4 codes + Ready/Closed, F2 group, H4 demo threshold
 *          Settings!B2   TA threshold, e.g. "50% of average"
 *   WRITES ONLY its own tab "M9_Report".  Never Settings, Session View, ScanLog or Students.
 *
 * RULES (exactly Session View's formulas)
 *   Scan counts   ScanLog Check = OK: complete row, first copy of its EventID, session is
 *                 DEMO-01 or in Session View B3:F3, FingerprintID is in Students with group H2,
 *                 ScannedAt is a date.  Rows 500-501: OK if EventID is filled (the sheet's own rule).
 *   Direction     per session + fingerprint, OK scans in time order: 1st IN, 2nd OUT, 3rd IN ...
 *   Check-in      Yes if >= 1 IN, else No
 *   Check-out     No if no check-in; Pending if #IN > #OUT; else Yes
 *   Minutes       0 if no check-in; else  sum(OUT) - sum(IN) (+ last IN if Pending), ROUND 5
 *   Average       mean minutes of students of the group with Check-out = Yes
 *                 (none -> "Awaiting check-out")
 *   Required      ROUND(average x threshold, 0) minutes
 *   Threshold     leading number of Settings!B2 / 100   (DEMO-01: Session View H4)
 *   Earned Mark?  only when the session is Closed and Check-out is not Pending:
 *                 Yes if Check-out = Yes and minutes >= Required, else No.  Grade: Yes 1, No 0.
 *
 * PUBLIC
 *   M9_recalculate(session, group)  recompute (default: every session, group H2) -> M9_Report
 *   M9_checkSessionView()           compare with what Session View shows right now
 *   M9_fst9()                       FST-9 check after the TA changed the threshold live
 *   M9_selfTest()                   6 hand-calculated datasets (7 runs)
 *   M9_perfTest()                   20 students, <= 10 s
 *   M9_installTriggers()            optional: refresh M9_Report when the TA edits Settings/Session View
 * No doGet / doPost / onEdit here - nothing can clash with M8's Code.gs.
 * ======================================================
 */

var M9_CFG = {
  VERSION:        'M9-2.0-SessionView',
  TAB_SCAN:       'ScanLog',
  TAB_STUDENTS:   'Students',
  TAB_SESSION:    'Session View',
  TAB_SETTINGS:   'Settings',
  TAB_REPORT:     'M9_Report',
  SCAN_FIRST:     2,
  SCAN_LAST:      501,          // the sheet's formula ranges
  STUDENT_FIRST:  2,
  STUDENT_LAST:   21,           // Students!D2:D21
  VIEW_FIRST:     7,            // Session View rows 7..26
  GROUP:          'H2',         // the group the sheet's Check formula accepts
  DEMO:           'DEMO-01',
  SIM:            'SIM-01',
  REPORT_HEADER:  ['Session', 'Status', 'Group', 'FingerprintID', 'StudentID', 'Name',
                   'Check-in', 'Check-out', 'Minutes', 'Earned Mark?', 'Grade',
                   'Group average (min)', 'Required (min)', 'Threshold']
};


/* ======================================================
 * PURE ENGINE  (no Google services)
 * ====================================================== */

function M9_round_(x, d) {                       // Sheets ROUND: half away from zero
  var f = Math.pow(10, d), y = Math.abs(x) * f;
  var r = Math.floor(y + 0.5 + 1e-9) / f;
  return x < 0 ? -r : r;
}

function M9_thresholdOf_(text) {                 // "50% of average" -> 0.5   (like REGEXEXTRACT "^[0-9]+")
  var m = String(text === null || text === undefined ? '' : text).match(/^[0-9]+/);
  return m ? Number(m[0]) / 100 : null;
}

/**
 * ScanLog Check column for every row.  rows: [{row, id, session, fp, at}]  (at = date serial or '')
 * ctx: {validSessions:{code:true}, h2fp:{fp:count}}
 */
function M9_checks_(rows, ctx) {
  var seen = {};
  return rows.map(function (r) {
    var filled = [r.id, r.session, r.fp, r.at].filter(function (v) { return v !== '' && v !== null && v !== undefined; }).length;
    var res;
    if (r.row >= 500) res = (r.id !== '' && r.id !== null && r.id !== undefined) ? 'OK' : '';
    else if (filled === 0) res = '';
    else if (filled < 4) res = 'Incomplete';
    else if (seen[String(r.id)]) res = 'Duplicate';
    else {
      var sessOk = r.session === M9_CFG.DEMO || ctx.validSessions[r.session] === true;
      var fpOk = ctx.h2fp[String(r.fp)] === 1;
      res = (sessOk && fpOk && typeof r.at === 'number') ? 'OK' : 'Review';
    }
    if (r.id !== '' && r.id !== null && r.id !== undefined) seen[String(r.id)] = true;
    return res;
  });
}

/** Direction for OK rows: alternation per session + fingerprint in time order (ties: row order). */
function M9_directions_(rows, checks) {
  var groups = {}, dir = rows.map(function () { return ''; });
  rows.forEach(function (r, i) {
    if (checks[i] !== 'OK') return;
    var k = r.session + '|' + r.fp;
    (groups[k] = groups[k] || []).push(i);
  });
  Object.keys(groups).forEach(function (k) {
    groups[k].sort(function (a, b) { return (rows[a].at - rows[b].at) || (rows[a].row - rows[b].row); })
             .forEach(function (idx, n) { dir[idx] = (n % 2 === 0) ? 'IN' : 'OUT'; });
  });
  return dir;
}

/**
 * One session.  scans: [{session, fp, at, dir}] (OK rows only)
 * students: [{fp, id, name, group}] in Students order; opts: {group, threshold|null, closed}
 */
function M9_computeSession_(scans, students, session, opts) {
  var rows = students.map(function (s) {
    var mine = scans.filter(function (x) { return x.session === session && String(x.fp) === String(s.fp); });
    var ins = mine.filter(function (x) { return x.dir === 'IN'; });
    var outs = mine.filter(function (x) { return x.dir === 'OUT'; });
    var checkIn = ins.length > 0 ? 'Yes' : 'No';
    var checkOut = checkIn === 'No' ? 'No' : (ins.length > outs.length ? 'Pending' : 'Yes');
    var minutes = 0;
    if (checkIn === 'Yes') {
      var sum = 0;
      mine.forEach(function (x) { sum += (x.dir === 'IN' ? -1 : 1) * x.at * 1440; });
      if (checkOut === 'Pending') sum += Math.max.apply(null, ins.map(function (x) { return x.at; })) * 1440;
      minutes = M9_round_(sum, 5);
    }
    return { fp: s.fp, id: s.id, name: s.name, group: s.group, checkIn: checkIn, checkOut: checkOut, minutes: minutes };
  });

  var counted = rows.filter(function (r) { return r.group === opts.group && r.checkOut === 'Yes'; });
  var average = counted.length ? counted.reduce(function (a, r) { return a + r.minutes; }, 0) / counted.length : null;
  var required = (average !== null && opts.threshold !== null) ? M9_round_(average * opts.threshold, 0) : null;

  rows.forEach(function (r) {
    if (!opts.closed || r.group !== opts.group || r.checkOut === 'Pending') { r.earned = ''; r.grade = ''; return; }
    r.earned = (r.checkOut === 'Yes' && required !== null && r.minutes >= required) ? 'Yes' : 'No';
    r.grade = r.earned === 'Yes' ? 1 : 0;
  });
  return { session: session, group: opts.group, closed: opts.closed, threshold: opts.threshold,
           average: average, required: required, rows: rows };
}


/* ======================================================
 * READ THE SHEET  (read-only)
 * ====================================================== */

// date cell -> serial (days since 1899-12-30), exact, in the spreadsheet's time zone
function M9_serial_(v, tz) {
  if (typeof v === 'number') return v;
  if (v instanceof Date) {
    var t = Utilities.formatDate(v, tz, "yyyy-MM-dd'T'HH:mm:ss.SSS");
    var m = t.match(/^(\d+)-(\d+)-(\d+)T(\d+):(\d+):(\d+)\.(\d+)$/);
    var ms = Date.UTC(+m[1], +m[2] - 1, +m[3], +m[4], +m[5], +m[6], +m[7]);
    return ms / 86400000 + 25569;
  }
  return v === null || v === undefined ? '' : v;      // text / blank: kept so Check says Review/Incomplete
}

function M9_read_() {
  var ss = SpreadsheetApp.getActiveSpreadsheet(), tz = ss.getSpreadsheetTimeZone();
  var sv = ss.getSheetByName(M9_CFG.TAB_SESSION);

  var head = sv.getRange(3, 2, 2, 8).getValues();             // B3:I4
  var sessions = [], status = {}, validSessions = {};
  for (var c = 0; c < 8; c++) {
    var code = String(head[0][c]).trim(), st = String(head[1][c]).trim();
    if (!code || (st !== 'Ready' && st !== 'Closed')) continue;
    sessions.push(code); status[code] = st;
    if (c <= 4) validSessions[code] = true;                    // Check formula: 'Session View'!$B$3:$F$3
  }

  var st = ss.getSheetByName(M9_CFG.TAB_STUDENTS)
             .getRange(M9_CFG.STUDENT_FIRST, 1, M9_CFG.STUDENT_LAST - M9_CFG.STUDENT_FIRST + 1, 4).getValues();
  var students = [], h2fp = {};
  st.forEach(function (r) {
    var s = { id: String(r[0]).trim(), name: String(r[1]), group: String(r[2]).trim(), fp: r[3] };
    students.push(s);
    if (s.group === M9_CFG.GROUP && r[3] !== '') h2fp[String(r[3])] = (h2fp[String(r[3])] || 0) + 1;
  });

  var raw = ss.getSheetByName(M9_CFG.TAB_SCAN)
              .getRange(M9_CFG.SCAN_FIRST, 1, M9_CFG.SCAN_LAST - M9_CFG.SCAN_FIRST + 1, 4).getValues();
  var rows = raw.map(function (r, i) {
    return { row: M9_CFG.SCAN_FIRST + i, id: r[0], session: String(r[1]).trim(), fp: r[2], at: M9_serial_(r[3], tz) };
  });
  var checks = M9_checks_(rows, { validSessions: validSessions, h2fp: h2fp });
  var dirs = M9_directions_(rows, checks);
  var scans = [];
  rows.forEach(function (r, i) { if (checks[i] === 'OK') scans.push({ session: r.session, fp: r.fp, at: r.at, dir: dirs[i] }); });

  var settingsB2 = ss.getSheetByName(M9_CFG.TAB_SETTINGS).getRange(2, 2).getValue();
  var demoH4 = sv.getRange(4, 8).getValue();
  return { ss: ss, sv: sv, sessions: sessions, status: status, students: students, scans: scans,
           settingsB2: settingsB2, demoH4: demoH4, rows: rows, checks: checks, dirs: dirs };
}

function M9_optsFor_(d, session, group) {
  var closed = d.status[session] === 'Closed';           // SIM-01's status is in I4, read with B3:I4
  var thr = M9_thresholdOf_(session === M9_CFG.DEMO ? d.demoH4 : d.settingsB2);
  return { group: group || M9_CFG.GROUP, threshold: thr, closed: closed };
}


/* ======================================================
 * PUBLIC API
 * ====================================================== */

/** recalculate(session, group): default every session, group H2. Writes M9_Report only. */
// SECURITY (M11 review): a public function (name without a trailing "_") can be called by any visitor
// of a web-app page, so it returns only a short summary; the data stays in the "_" version.
function M9_recalculate(session, group) {
  var results = M9_recalculate_(session, group);
  return 'M9_Report: ' + results.length + ' session(s)';
}

function M9_recalculate_(session, group) {
  var d = M9_read_();
  var list = session ? [String(session)] : d.sessions;
  var results = list.map(function (s) { return M9_computeSession_(d.scans, d.students, s, M9_optsFor_(d, s, group)); });
  M9_writeReport_(d.ss, results);
  return results;
}

/** Compare M9 with what Session View shows now (for the session selected in its B2). */
function M9_checkSessionView() {
  var r = M9_checkSessionView_();
  return { session: r.session, match: r.match, diffs: r.diffs };     // FP numbers + values only, no names
}

function M9_checkSessionView_() {
  var d = M9_read_();
  var session = String(d.sv.getRange(2, 2).getValue()).trim();
  var group = String(d.sv.getRange(2, 6).getValue()).trim();
  var res = M9_computeSession_(d.scans, d.students, session, M9_optsFor_(d, session, group));
  var view = d.sv.getRange(M9_CFG.VIEW_FIRST, 4, res.rows.length, 5).getValues();   // D:H
  var top = d.sv.getRange(2, 8, 1, 3).getValues()[0];                               // H2, I2, J2
  var diffs = [];

  var avgView = top[0], reqView = top[2];
  var avgOk = res.average === null ? !(typeof avgView === 'number') : Math.abs(Number(avgView) - res.average) < 1e-6;
  var reqOk = res.required === null ? !(typeof reqView === 'number') : Number(reqView) === res.required;
  if (!avgOk) diffs.push('average: view ' + avgView + ' / M9 ' + res.average);
  if (!reqOk) diffs.push('required: view ' + reqView + ' / M9 ' + res.required);

  res.rows.forEach(function (r, i) {
    var v = view[i];
    var same = String(v[0]) === r.checkIn && String(v[1]) === r.checkOut &&
               Math.abs(Number(v[2]) - r.minutes) < 1e-4 && String(v[3]) === r.earned &&
               String(v[4]) === String(r.grade);
    if (!same) diffs.push('FP ' + r.fp + ': view ' + [v[0], v[1], v[2], v[3], v[4]].join('/') +
                          '  M9 ' + [r.checkIn, r.checkOut, r.minutes, r.earned, r.grade].join('/'));
  });
  var msg = 'M9 vs Session View (' + session + ', ' + group + ', threshold ' +
            (res.threshold === null ? '-' : Math.round(res.threshold * 100) + '%') + '): ' +
            (diffs.length ? diffs.length + ' difference(s)\n  ' + diffs.join('\n  ') : 'all ' + res.rows.length + ' students match');
  Logger.log(msg);
  return { session: session, match: diffs.length === 0, diffs: diffs, result: res };
}

/**
 * FST-9: the TA changes Settings!B2 (e.g. 50% -> 70%) with a CLOSED session selected in
 * Session View B2; then run this. Every status must follow the new threshold.
 */
function M9_fst9() {
  var r = M9_checkSessionView_();
  var yes = r.result.rows.filter(function (x) { return x.earned === 'Yes'; }).length;
  Logger.log('FST-9: ' + (r.match ? 'PASS' : 'FAIL') + ' - ' + yes + ' earned at required ' + r.result.required + ' min');
  M9_recalculate();
  return r.match;
}

function M9_writeReport_(ss, results) {
  var sh = ss.getSheetByName(M9_CFG.TAB_REPORT) || ss.insertSheet(M9_CFG.TAB_REPORT);
  var out = [];
  results.forEach(function (res) {
    res.rows.forEach(function (r) {
      out.push([res.session, res.closed ? 'Closed' : 'Ready', r.group, r.fp, r.id, r.name,
                r.checkIn, r.checkOut, r.minutes, r.earned, r.grade,
                res.average === null ? 'Awaiting check-out' : M9_round_(res.average, 2),
                res.required === null ? '—' : res.required,
                res.threshold === null ? '' : Math.round(res.threshold * 100) + '%']);
    });
  });
  sh.clearContents();
  sh.getRange(1, 1, 1, M9_CFG.REPORT_HEADER.length).setValues([M9_CFG.REPORT_HEADER]);
  if (out.length) sh.getRange(2, 1, out.length, M9_CFG.REPORT_HEADER.length).setValues(out);
  sh.setFrozenRows(1);
}

/** Optional: refresh M9_Report when the TA changes Settings!B2 or a session in Session View. */
function M9_onTaEdit(e) {
  if (!e || !e.range) return;
  var n = e.range.getSheet().getName();
  if (n === M9_CFG.TAB_SETTINGS || n === M9_CFG.TAB_SESSION) M9_recalculate();
}

function M9_installTriggers() {
  ScriptApp.getProjectTriggers().forEach(function (t) {
    if (t.getHandlerFunction() === 'M9_onTaEdit') ScriptApp.deleteTrigger(t);
  });
  ScriptApp.newTrigger('M9_onTaEdit').forSpreadsheet(SpreadsheetApp.getActive()).onEdit().create();
  return 'M9 trigger installed';
}


/* ======================================================
 * SELF-TEST: 6 hand-calculated datasets (pure engine, nothing written)
 * ====================================================== */

var M9_DAY = 46362;                                   // 2026-12-06 (date serial)
function M9_t_(hhmm) { var p = hhmm.split(':'); return M9_DAY + (+p[0] * 60 + +p[1]) / 1440; }

// scans in ScanLog order -> runs the sheet's Check + Direction rules first
function M9_dataset_(list) {
  var rows = list.map(function (x, i) { return { row: 2 + i, id: 'E' + i, session: x[0], fp: x[1], at: M9_t_(x[2]) }; });
  var ctx = { validSessions: { CAH2001: true, CAH2002: true }, h2fp: { '1': 1, '2': 1, '3': 1, '4': 1 } };
  var checks = M9_checks_(rows, ctx), dirs = M9_directions_(rows, checks), scans = [];
  rows.forEach(function (r, i) { if (checks[i] === 'OK') scans.push({ session: r.session, fp: r.fp, at: r.at, dir: dirs[i] }); });
  return scans;
}

function M9_selfTest() {
  var S = [1, 2, 3, 4].map(function (n) { return { fp: n, id: '69250000' + n, name: 'S' + n, group: 'H2' }; });
  var cases = [
    { name: '1 all valid (4 x 60 min, 50%)', thr: 0.5, students: S,
      scans: [['CAH2001', 1, '09:00'], ['CAH2001', 2, '09:00'], ['CAH2001', 3, '09:00'], ['CAH2001', 4, '09:00'],
              ['CAH2001', 1, '10:00'], ['CAH2001', 2, '10:00'], ['CAH2001', 3, '10:00'], ['CAH2001', 4, '10:00']],
      avg: 60, req: 30, minutes: [60, 60, 60, 60], out: ['Yes', 'Yes', 'Yes', 'Yes'], earned: ['Yes', 'Yes', 'Yes', 'Yes'] },
    { name: '2 one incomplete (IN 9:00 OUT 9:30 IN 9:40)', thr: 0.5, students: S.slice(0, 3),
      scans: [['CAH2001', 1, '09:00'], ['CAH2001', 1, '10:00'], ['CAH2001', 2, '09:00'], ['CAH2001', 2, '10:00'],
              ['CAH2001', 3, '09:00'], ['CAH2001', 3, '09:30'], ['CAH2001', 3, '09:40']],
      avg: 60, req: 30, minutes: [60, 60, 30], out: ['Yes', 'Yes', 'Pending'], earned: ['Yes', 'Yes', ''] },
    { name: '3 IN only + one with no scans', thr: 0.5, students: S.slice(0, 3),
      scans: [['CAH2001', 1, '09:00'], ['CAH2001', 1, '10:30'], ['CAH2001', 2, '09:05']],
      avg: 90, req: 45, minutes: [90, 0, 0], out: ['Yes', 'Pending', 'No'], earned: ['Yes', '', 'No'] },
    { name: '4 all invalid (IN only) -> no average', thr: 0.5, students: S.slice(0, 2),
      scans: [['CAH2001', 1, '09:00'], ['CAH2001', 2, '09:00'], ['XX-99', 1, '09:10'], ['CAH2001', 9, '09:20']],
      avg: null, req: null, minutes: [0, 0], out: ['Pending', 'Pending'], earned: ['', ''] },
    { name: '5 multiple pairs (30+30, 60, 20+10)', thr: 0.5, students: S.slice(0, 3),
      scans: [['CAH2001', 1, '09:00'], ['CAH2001', 1, '09:30'], ['CAH2001', 1, '09:40'], ['CAH2001', 1, '10:10'],
              ['CAH2001', 2, '09:00'], ['CAH2001', 2, '10:00'],
              ['CAH2001', 3, '09:00'], ['CAH2001', 3, '09:20'], ['CAH2001', 3, '09:30'], ['CAH2001', 3, '09:40'],
              ['CAH2002', 3, '11:00']],
      avg: 50, req: 25, minutes: [60, 60, 30], out: ['Yes', 'Yes', 'Yes'], earned: ['Yes', 'Yes', 'Yes'] },
    { name: '6a threshold 50% (90, 60, 36 min)', thr: 0.5, students: S.slice(0, 3),
      scans: [['CAH2001', 1, '09:00'], ['CAH2001', 1, '10:30'], ['CAH2001', 2, '09:00'], ['CAH2001', 2, '10:00'],
              ['CAH2001', 3, '09:00'], ['CAH2001', 3, '09:36']],
      avg: 62, req: 31, minutes: [90, 60, 36], out: ['Yes', 'Yes', 'Yes'], earned: ['Yes', 'Yes', 'Yes'] },
    { name: '6b same data, threshold 70%', thr: 0.7, students: S.slice(0, 3),
      scans: [['CAH2001', 1, '09:00'], ['CAH2001', 1, '10:30'], ['CAH2001', 2, '09:00'], ['CAH2001', 2, '10:00'],
              ['CAH2001', 3, '09:00'], ['CAH2001', 3, '09:36']],
      avg: 62, req: 43, minutes: [90, 60, 36], out: ['Yes', 'Yes', 'Yes'], earned: ['Yes', 'Yes', 'No'] }
  ];
  var ok = 0, log = ['====== M9 SELF-TEST (' + M9_CFG.VERSION + ') ======'];
  cases.forEach(function (c) {
    var res = M9_computeSession_(M9_dataset_(c.scans), c.students, 'CAH2001', { group: 'H2', threshold: c.thr, closed: true });
    var avg = res.average === null ? null : M9_round_(res.average, 6);
    var mins = res.rows.map(function (r) { return M9_round_(r.minutes, 3); });
    var pass = avg === c.avg && res.required === c.req &&
               JSON.stringify(mins) === JSON.stringify(c.minutes) &&
               JSON.stringify(res.rows.map(function (r) { return r.checkOut; })) === JSON.stringify(c.out) &&
               JSON.stringify(res.rows.map(function (r) { return r.earned; })) === JSON.stringify(c.earned);
    if (pass) ok++;
    log.push((pass ? 'PASS  ' : 'FAIL  ') + c.name + '   avg=' + avg + ' req=' + res.required +
             ' min=' + mins.join('/') + ' earned=' + res.rows.map(function (r) { return r.earned || '-'; }).join('/'));
  });
  log.push('====== M9 RESULT: ' + ok + ' / ' + cases.length + ' runs match (6 datasets; no. 6 at 50% and 70%) ======');
  Logger.log(log.join('\n'));
  return ok === cases.length;
}

/** 20 students x 3 pairs through the engine; must take <= 10 s. */
function M9_perfTest() {
  var S = [], list = [];
  for (var i = 1; i <= 20; i++) {
    S.push({ fp: i, id: String(692500000 + i), name: 'S' + i, group: 'H2' });
    for (var p = 0; p < 3; p++) {
      list.push({ session: 'CAH2001', fp: i, at: M9_t_('09:00') + (p * 40) / 1440, dir: 'IN' });
      list.push({ session: 'CAH2001', fp: i, at: M9_t_('09:00') + (p * 40 + 20 + i % 5) / 1440, dir: 'OUT' });
    }
  }
  var t0 = Date.now();
  var res = M9_computeSession_(list, S, 'CAH2001', { group: 'H2', threshold: 0.5, closed: true });
  var ms = Date.now() - t0;
  Logger.log('20-student recalculation: ' + ms + ' ms, ' + res.rows.length + ' students');
  return ms <= 10000 && res.rows.length === 20;
}
