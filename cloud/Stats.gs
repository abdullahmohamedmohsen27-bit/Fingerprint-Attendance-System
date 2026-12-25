/**
 * ======================================================
 * M10 - GROUP REPORT + STUDENT SUMMARY   (Stats.gs)            M10-1.0
 * ======================================================
 *
 * buildGroupReport([ss])  recomputes everything from the raw scans with M9's OWN engine
 *                         (M9_checks_, M9_directions_, M9_computeSession_, M9_optsFor_, M9_round_)
 *                         and writes ONLY the two tabs  Group_Report  and  Student_Summary.
 *                         Safe to run any time / many times (each tab is rebuilt from scratch).
 *
 * WHAT IS READ (never written): ScanLog A:D, Students A:D, Session View B2:I4, Settings!B2.
 *
 * ONE DIFFERENCE FROM M9 (on purpose): the sheet's Check formula only accepts fingerprints of
 * group H2.  M10 reports on EVERY group in Students, so a scan is valid when its FingerprintID
 * belongs to exactly one student (any group).  For group H2 the numbers are identical to M9
 * (M10_crossCheckM9 proves it).
 *
 * DEFINITIONS (one place - change here only)
 *   Students        students of the group (rows of Students with a group and a FingerprintID)
 *   Checked in      Check-in = Yes (at least one valid IN)
 *   Completed       Check-out = Yes        Pending   Check-out = Pending
 *   Group average   mean minutes of the students with Check-out = Yes   (none -> "Awaiting check-out")
 *   Required        ROUND(average x threshold, 0)       (threshold: Settings!B2, DEMO-01: Session View!H4)
 *   Earned          Earned Mark? = Yes (only in a Closed session)
 *   Attendance rate Checked in / Students           Earned rate   Earned / Students (Closed sessions only)
 *   ALL LECTURES    per group, over the Closed lecture sessions (DEMO-01 and SIM-01 are not lectures):
 *                   sums of the above; average = mean minutes of every Completed student-session;
 *                   rates = sum / (Students x number of lectures)
 *   Student_Summary one row per student over the Closed lecture sessions + one grade column per lecture
 *                   (1 earned, 0 not earned, blank = Pending)
 * ======================================================
 */

function M10_statsCfg_() {
  return { GROUP_TAB: 'Group_Report', SUMMARY_TAB: 'Student_Summary',
           NOT_LECTURE: ['DEMO-01', 'SIM-01'], AWAITING: 'Awaiting check-out', DASH: '—' };
}

var M10_GROUP_HEADER = ['Session', 'Status', 'Group', 'Students', 'Checked in', 'Completed', 'Pending',
                        'Group average (min)', 'Required (min)', 'Threshold', 'Earned', 'Attendance rate', 'Earned rate'];
var M10_SUMMARY_BASE = ['StudentID', 'FullName', 'GroupName', 'FingerprintID', 'Lectures', 'Attended', 'Earned',
                        'Total minutes', 'Attendance rate', 'Earned rate'];


/* ======================================================
 * READ  (read-only; same cells as M9_read_)
 * ====================================================== */

// list = [[session, fp, 'HH:MM'|serial, ...]] is handled by tests; here rows come from ScanLog.
// rows: [{row,id,session,fp,at}], ctx: {validSessions, allfp}  ->  OK scans with direction
function M10_scansFrom_(rows, ctx) {
  var checks = M9_checks_(rows, { validSessions: ctx.validSessions, h2fp: ctx.allfp });   // M9's rule, fingerprints of ALL groups
  var dirs = M9_directions_(rows, checks), scans = [];
  rows.forEach(function (r, i) { if (checks[i] === 'OK') scans.push({ session: r.session, fp: r.fp, at: r.at, dir: dirs[i] }); });
  return scans;
}

function M10_read_(ss) {
  var C = M9_CFG, tz = ss.getSpreadsheetTimeZone();
  var sv = ss.getSheetByName(C.TAB_SESSION), stSh = ss.getSheetByName(C.TAB_STUDENTS);
  var scSh = ss.getSheetByName(C.TAB_SCAN), seSh = ss.getSheetByName(C.TAB_SETTINGS);
  if (!sv || !stSh || !scSh || !seSh) throw new Error('M10: run setupSpreadsheet first - a course tab is missing');

  var head = sv.getRange(3, 2, 2, 8).getValues();                       // B3:I4
  var sessions = [], status = {}, validSessions = {};
  for (var c = 0; c < 8; c++) {
    var code = String(head[0][c]).trim(), st = String(head[1][c]).trim();
    if (!code || (st !== 'Ready' && st !== 'Closed')) continue;
    sessions.push(code); status[code] = st;
    if (c <= 4) validSessions[code] = true;                              // Check formula: B3:F3
  }

  var sRows = stSh.getRange(C.STUDENT_FIRST, 1, C.STUDENT_LAST - C.STUDENT_FIRST + 1, 4).getValues();
  var students = [], allfp = {};
  sRows.forEach(function (r) {
    var s = { id: String(r[0]).trim(), name: String(r[1]), group: String(r[2]).trim(), fp: r[3] };
    if (s.group === '' || s.fp === '' || s.fp === null) return;           // empty / unfinished row
    students.push(s);
    allfp[String(s.fp)] = (allfp[String(s.fp)] || 0) + 1;
  });

  var raw = scSh.getRange(C.SCAN_FIRST, 1, C.SCAN_LAST - C.SCAN_FIRST + 1, 4).getValues();
  var rows = raw.map(function (r, i) { return { row: C.SCAN_FIRST + i, id: r[0], session: String(r[1]).trim(), fp: r[2], at: M9_serial_(r[3], tz) }; });

  return { sessions: sessions, status: status, students: students,
           scans: M10_scansFrom_(rows, { validSessions: validSessions, allfp: allfp }),
           settingsB2: seSh.getRange(2, 2).getValue(), demoH4: sv.getRange(4, 8).getValue() };
}


/* ======================================================
 * PURE BUILD  (no Google services)
 * d = {sessions, status, students:[{id,name,group,fp}], scans:[{session,fp,at,dir}], settingsB2, demoH4}
 * ====================================================== */

function M10_groups_(students) {
  var out = [];
  students.forEach(function (s) { if (out.indexOf(s.group) < 0) out.push(s.group); });
  return out;
}

// FIX 3: a lecture counts only when it is Closed AND has at least one valid scan
// (Closed sessions that never took place are not counted as absences).
function M10_lectures_(d) {
  var no = M10_statsCfg_().NOT_LECTURE, held = {};
  d.scans.forEach(function (x) { held[x.session] = true; });
  return d.sessions.filter(function (s) { return d.status[s] === 'Closed' && no.indexOf(s) < 0 && held[s] === true; });
}

function M10_opts_(d, session, group) {
  var o = M9_optsFor_(d, session, group);
  if (o.threshold !== null && o.threshold > 1) o.threshold = null;       // > 100 % can never be valid (setup blocks it)
  return o;
}

function M10_pct_(num, den) { return den > 0 ? M9_round_(num / den, 4) : ''; }

function M10_build_(d) {
  var K = M10_statsCfg_();
  var groups = M10_groups_(d.students), lectures = M10_lectures_(d);
  var byGroup = {}, gRes = {};                                           // gRes[group][session] = M9 result
  groups.forEach(function (g) {
    byGroup[g] = d.students.filter(function (s) { return s.group === g; });
    gRes[g] = {};
    d.sessions.forEach(function (sess) { gRes[g][sess] = M9_computeSession_(d.scans, byGroup[g], sess, M10_opts_(d, sess, g)); });
  });

  var groupRows = [];
  d.sessions.forEach(function (sess) {
    groups.forEach(function (g) {
      var res = gRes[g][sess], n = res.rows.length, closed = res.closed;
      var cin = res.rows.filter(function (r) { return r.checkIn === 'Yes'; }).length;
      var done = res.rows.filter(function (r) { return r.checkOut === 'Yes'; }).length;
      var pend = res.rows.filter(function (r) { return r.checkOut === 'Pending'; }).length;
      var earned = res.rows.filter(function (r) { return r.earned === 'Yes'; }).length;
      groupRows.push([sess, closed ? 'Closed' : 'Ready', g, n, cin, done, pend,
                      res.average === null ? K.AWAITING : M9_round_(res.average, 2),
                      res.required === null ? K.DASH : res.required,
                      res.threshold === null ? '' : Math.round(res.threshold * 100) + '%',
                      closed ? earned : '', M10_pct_(cin, n), closed ? M10_pct_(earned, n) : '']);
    });
  });

  groups.forEach(function (g) {                                          // ALL LECTURES per group
    var n = byGroup[g].length, cin = 0, done = 0, pend = 0, earned = 0, sumMin = 0, nDone = 0;
    lectures.forEach(function (sess) {
      gRes[g][sess].rows.forEach(function (r) {
        if (r.checkIn === 'Yes') cin++;
        if (r.checkOut === 'Yes') { done++; nDone++; sumMin += r.minutes; }
        if (r.checkOut === 'Pending') pend++;
        if (r.earned === 'Yes') earned++;
      });
    });
    var slots = n * lectures.length;
    groupRows.push(['ALL LECTURES', '', g, n, cin, done, pend,
                    nDone ? M9_round_(sumMin / nDone, 2) : K.AWAITING, K.DASH, '', earned,
                    M10_pct_(cin, slots), M10_pct_(earned, slots)]);
  });

  var summaryHeader = M10_SUMMARY_BASE.concat(lectures), summaryRows = [];
  groups.forEach(function (g) {
    byGroup[g].forEach(function (s, k) {
      var att = 0, earned = 0, mins = 0, grades = [];
      lectures.forEach(function (sess) {
        var r = gRes[g][sess].rows[k];
        if (r.checkIn === 'Yes') att++;
        if (r.earned === 'Yes') earned++;
        mins += r.minutes;
        grades.push(r.grade === '' || r.grade === undefined ? '' : r.grade);
      });
      s.__row = [s.id, s.name, g, s.fp, lectures.length, att, earned, M9_round_(mins, 5),
                 M10_pct_(att, lectures.length), M10_pct_(earned, lectures.length)].concat(grades);
    });
  });
  d.students.forEach(function (s) { summaryRows.push(s.__row); delete s.__row; });   // Students-tab order

  return { groups: groups, lectures: lectures, groupHeader: M10_GROUP_HEADER, groupRows: groupRows,
           summaryHeader: summaryHeader, summaryRows: summaryRows };
}


/* ======================================================
 * WRITE
 * ====================================================== */

function M10_writeTab_(ss, name, header, rows, pctCols) {
  var sh = ss.getSheetByName(name) || ss.insertSheet(name);
  sh.clearContents();
  sh.getRange(1, 1, 1, header.length).setValues([header]);
  if (rows.length) {
    sh.getRange(2, 1, rows.length, header.length).setValues(rows);
    (pctCols || []).forEach(function (c) { sh.getRange(2, c, rows.length, 1).setNumberFormat('0.0%'); });
  }
  sh.setFrozenRows(1);
  return sh;
}

/** Rebuilds Group_Report + Student_Summary.  ss optional (default: this spreadsheet). */
// SECURITY (M11 review): public -> returns only the log line; the data is in M10_buildGroupReport_.
function buildGroupReport(ssOpt) {
  return M10_buildGroupReport_(ssOpt).message;
}

function M10_buildGroupReport_(ssOpt) {
  var t0 = Date.now(), ss = ssOpt || getSs_();
  var b = M10_build_(M10_read_(ss));
  M10_writeTab_(ss, M10_statsCfg_().GROUP_TAB, b.groupHeader, b.groupRows, [12, 13]);
  M10_writeTab_(ss, M10_statsCfg_().SUMMARY_TAB, b.summaryHeader, b.summaryRows, [9, 10]);
  var msg = 'M10 buildGroupReport: ' + b.groups.length + ' group(s), ' + b.lectures.length + ' lecture(s), ' +
            b.groupRows.length + ' Group_Report rows, ' + b.summaryRows.length + ' students, ' + (Date.now() - t0) + ' ms';
  console.log(msg);
  b.message = msg;
  return b;
}


/* ======================================================
 * LINK CHECKS  (read-only)
 * ====================================================== */

/** Group H2 numbers of M10 must equal M9 (M9_computeSession_ on M9's own read). Writes nothing. */
function M10_crossCheckM9() {
  var m9 = M9_read_(), m10 = M10_build_(M10_read_(SpreadsheetApp.getActiveSpreadsheet()));
  var diffs = [];
  m9.sessions.forEach(function (sess) {
    var res = M9_computeSession_(m9.scans, m9.students.filter(function (s) { return s.group === M9_CFG.GROUP && s.fp !== ''; }),
                                 sess, M10_opts_(m9, sess, M9_CFG.GROUP));
    var row = m10.groupRows.filter(function (r) { return r[0] === sess && r[2] === M9_CFG.GROUP; })[0];
    if (!row) return;
    var cin = res.rows.filter(function (r) { return r.checkIn === 'Yes'; }).length;
    var avg = res.average === null ? M10_statsCfg_().AWAITING : M9_round_(res.average, 2);
    if (row[4] !== cin || row[7] !== avg) diffs.push(sess + ': M10 ' + row[4] + '/' + row[7] + '  M9 ' + cin + '/' + avg);
  });
  Logger.log('M10 vs M9 (group ' + M9_CFG.GROUP + '): ' + (diffs.length ? diffs.join('\n  ') : 'identical'));
  return { match: diffs.length === 0, diffs: diffs };
}

/** FST-10: build, then check the report is consistent with M9 and with itself. */
function M10_fst10() {
  var b = M10_buildGroupReport_(), x = M10_crossCheckM9();
  var bad = b.groupRows.filter(function (r) { return r[3] < 0 || (r[11] !== '' && (r[11] < 0 || r[11] > 1)); }).length;
  var total = 0; b.groups.forEach(function (g) { total += b.groupRows.filter(function (r) { return r[0] === 'ALL LECTURES' && r[2] === g; })[0][3]; });
  var ok = x.match && bad === 0 && total === b.summaryRows.length;
  Logger.log('FST-10: ' + (ok ? 'PASS' : 'FAIL') + ' - ' + b.groups.length + ' group(s) [' + b.groups.join(', ') + '], ' + total + ' students');
  return ok;
}


/* ======================================================
 * HAND-CALCULATED DATASETS  (used by M10_selfTest cases 4 and 5; pure)
 * ====================================================== */

function M10_dataset_(list) {            // [[session, fp, serial], ...] in ScanLog order, all fingerprints valid
  var rows = list.map(function (x, i) { return { row: 2 + i, id: 'E' + i, session: x[0], fp: x[1], at: x[2] }; });
  var all = {}; for (var f = 1; f <= 20; f++) all[String(f)] = 1;
  return M10_scansFrom_(rows, { validSessions: { CAH2001: true, CAH2002: true, CAH2003: true }, allfp: all });
}
function M10_t_(hhmm) { var p = hhmm.split(':'); return 46362 + (+p[0] * 60 + +p[1]) / 1440; }
function M10_S_(session, fp, hhmm) { return [session, fp, M10_t_(hhmm)]; }

function M10_handCheckGroups_() {
  var S = function (fp, g) { return { id: '6925000' + fp, name: 'S' + fp, group: g, fp: fp }; };
  var d = { sessions: ['CAH2001'], status: { CAH2001: 'Closed' }, settingsB2: '50% of average', demoH4: '0% of average',
            students: [S(1, 'G1'), S(2, 'G1'), S(3, 'G1'), S(4, 'G2'), S(5, 'G2'), S(6, 'G3'), S(7, 'G3')],
            scans: M10_dataset_([M10_S_('CAH2001', 1, '09:00'), M10_S_('CAH2001', 2, '09:00'), M10_S_('CAH2001', 4, '09:00'),
                                 M10_S_('CAH2001', 5, '09:00'), M10_S_('CAH2001', 1, '10:00'), M10_S_('CAH2001', 2, '09:40'),
                                 M10_S_('CAH2001', 5, '09:30')]) };
  var b = M10_build_(d), row = function (g) { return b.groupRows.filter(function (r) { return r[0] === 'CAH2001' && r[2] === g; })[0]; };
  // [Students, Checked in, Completed, Pending, average, required, threshold, earned, attendance, earned rate]
  var want = { G1: [3, 2, 2, 0, 50, 25, '50%', 2, 0.6667, 0.6667], G2: [2, 2, 1, 1, 30, 15, '50%', 1, 1, 0.5],
               G3: [2, 0, 0, 0, 'Awaiting check-out', '—', '50%', 0, 0, 0] };
  var bad = [];
  Object.keys(want).forEach(function (g) {
    var r = row(g), got = [r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12]];
    if (JSON.stringify(got) !== JSON.stringify(want[g])) bad.push(g + ' got ' + JSON.stringify(got));
  });
  return { ok: bad.length === 0 && b.groups.length === 3, note: bad.join(' | ') };
}

function M10_handCheckLectures_() {
  var S = function (fp) { return { id: '6925000' + fp, name: 'S' + fp, group: 'H2', fp: fp }; };
  var q = M10_S_;
  var d = { sessions: ['CAH2001', 'CAH2002', 'CAH2003'], status: { CAH2001: 'Closed', CAH2002: 'Closed', CAH2003: 'Closed' },
            settingsB2: '50% of average', demoH4: '0% of average', students: [S(1), S(2)],
            scans: M10_dataset_([q('CAH2001', 1, '09:00'), q('CAH2001', 2, '09:00'), q('CAH2001', 1, '10:00'), q('CAH2001', 2, '10:00'),
                                 q('CAH2002', 1, '09:00'), q('CAH2002', 2, '09:00'), q('CAH2002', 1, '10:00'), q('CAH2002', 2, '09:20'),
                                 q('CAH2003', 2, '09:00'), q('CAH2003', 2, '10:30')]) };
  var b = M10_build_(d), s = b.summaryRows;
  // base: [id,name,group,fp,lectures,attended,earned,totalMin,attRate,earnedRate, g1,g2,g3]
  var ok = b.lectures.length === 3 &&
           JSON.stringify(s[0].slice(4)) === JSON.stringify([3, 2, 2, 120, 0.6667, 0.6667, 1, 1, 0]) &&
           JSON.stringify(s[1].slice(4)) === JSON.stringify([3, 3, 3, 170, 1, 1, 1, 1, 1]);
  return { ok: ok, note: ok ? '' : JSON.stringify(s) };
}
