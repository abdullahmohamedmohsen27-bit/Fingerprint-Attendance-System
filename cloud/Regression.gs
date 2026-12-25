/**
 * ======================================================
 * M13 - 20-STUDENT DATA, 25 SCENARIOS, ORACLE, FST-13      file: Regression.gs
 * ======================================================
 *
 * Everything here runs on a SEPARATE scratch spreadsheet in your Drive
 * ("M13_REGRESSION_scratch", made once, reused). Your course Sheet is never read or written.
 *
 *   students_20.csv  20 test students, 3 groups: H2 7 / H3 7 / H4 6  (M13_STUDENTS_CSV below = the same file)
 *   25 scenarios     normal, late arrival, early leave, forgotten check-out, re-entry, duplicates (on the board
 *                    and re-sent batches), unknown finger, offline, reboot, threshold change, multi-group,
 *                    no valid records ... (M13_scenarios_)
 *   Oracle sheet     tabs "Oracle" (one row per student per lecture) and "Oracle_Groups" (one row per group per
 *                    lecture). Their results are Google Sheets FORMULAS written from the INTENDED visits
 *                    (who came in / left when) - they share no code with M9 / M10 / M11.
 *   The system       the scans are made by a model of the board (M4's rules: IN/OUT per day, 10 s duplicate
 *                    window, unknown finger not logged), sent through the REAL M8 server code (handlePost_)
 *                    into the scratch ScanLog, then read back by the REAL M10 (Group_Report rows) and M11
 *                    (dashboard rows). Every number must equal the Oracle.
 *
 * RUN (Apps Script editor):
 *   M13_selfTest   6 cases (3 scenarios hand-calculated a second time, playback order, a 90-min lecture
 *                  replayed in < 60 s, the dataset imports into Students)
 *   M13_fst13      FST-13: all 25 scenarios -> "FST-13: 25 / 25 PASS". If Google's 6-minute limit comes
 *                  first it stops cleanly and says so: run M13_fst13 again, it continues where it stopped.
 *   M13_runScenario  edit the id inside (e.g. 'S05') to run one scenario only (for debugging)
 * The results are also written to the tab "M13_Report" of the scratch file.
 * ======================================================
 */

var M13 = {
  VERSION: 'M13-1.0',
  SCRATCH_PROP: 'M13_SCRATCH_ID',
  PROGRESS_PROP: 'M13_PROGRESS',
  SCRATCH_NAME: 'M13_REGRESSION_scratch',
  ORACLE: 'Oracle',
  ORACLE_G: 'Oracle_Groups',
  REPORT: 'M13_Report',
  DEVICE: 'M13-SIM',
  GROUPS: ['H2', 'H3', 'H4'],
  UPLOAD_EVERY: 300,        // the board's queue reaches the server in 5-minute steps (fewer calls, same code path)
  DUP_SEC: 10,              // config.h DUPLICATE_WINDOW_MS / 1000
  TIME_LIMIT_MS: 270000,    // stop before Google's 6-minute limit
  UNKNOWN_FINGER: 99
};

// students_20.csv  (StudentID, FullName, GroupName, FingerprintID) - fictional test students
var M13_STUDENTS_CSV =
  'StudentID,FullName,GroupName,FingerprintID\n' +
  '202613001,M13 Student 01,H2,1\n202613002,M13 Student 02,H2,2\n202613003,M13 Student 03,H2,3\n' +
  '202613004,M13 Student 04,H2,4\n202613005,M13 Student 05,H2,5\n202613006,M13 Student 06,H2,6\n' +
  '202613007,M13 Student 07,H2,7\n202613008,M13 Student 08,H3,8\n202613009,M13 Student 09,H3,9\n' +
  '202613010,M13 Student 10,H3,10\n202613011,M13 Student 11,H3,11\n202613012,M13 Student 12,H3,12\n' +
  '202613013,M13 Student 13,H3,13\n202613014,M13 Student 14,H3,14\n202613015,M13 Student 15,H4,15\n' +
  '202613016,M13 Student 16,H4,16\n202613017,M13 Student 17,H4,17\n202613018,M13 Student 18,H4,18\n' +
  '202613019,M13 Student 19,H4,19\n202613020,M13 Student 20,H4,20\n';

function M13_students_() {
  return M13_STUDENTS_CSV.trim().split('\n').slice(1).map(function (l) {
    var c = l.split(',');
    return { id: c[0], name: c[1], group: c[2], fp: Number(c[3]) };
  });
}


/* ======================================================
 * TIME HELPERS  (local time = UTC+2, like the firmware and M8)
 * ====================================================== */

function M13_sec_(hms) {                               // '09:05' or '09:05:20' -> seconds after midnight
  var p = String(hms).split(':');
  return Number(p[0]) * 3600 + Number(p[1]) * 60 + (p[2] ? Number(p[2]) : 0);
}
function M13_epoch_(date, sec) {                       // '2026-11-02', seconds -> UTC epoch
  var d = String(date).split('-');
  return Date.UTC(Number(d[0]), Number(d[1]) - 1, Number(d[2])) / 1000 + sec - 2 * 3600;
}
function M13_serial_(epoch) { return (epoch + 2 * 3600) / 86400 + 25569; }
function M13_date_(k) {                                // scenario k (1..25) -> its own day in Nov / Dec 2026
  var t = new Date(Date.UTC(2026, 10, 1 + k));
  return t.getUTCFullYear() + '-' + ('0' + (t.getUTCMonth() + 1)).slice(-2) + '-' + ('0' + t.getUTCDate()).slice(-2);
}


/* ======================================================
 * THE 25 SCENARIOS
 * visits: {fp: [[inSec, outSec|null], ...]}  = what really happened in the room (the Oracle uses these)
 * touches on the sensor = the visits + noise (double touches, unknown fingers, scans outside the session)
 * expect: {fp: visits} overrides the Oracle where a scan must NOT count (outside the grace time, no session)
 * ====================================================== */

function M13_normalIn_(fp)  { return M13_sec_('09:00') + (fp - 1) * 20; }   // 09:00:00, 09:00:20, ...
function M13_normalOut_(fp) { return M13_sec_('10:30') - (fp - 1) * 15; }   // 10:30:00, 10:29:45, ...

function M13_normal_(fps) {
  var v = {};
  fps.forEach(function (fp) { v[fp] = [[M13_normalIn_(fp), M13_normalOut_(fp)]]; });
  return v;
}
function M13_range_(a, b) { var o = []; for (var i = a; i <= b; i++) o.push(i); return o; }
var M13_ALL = M13_range_(1, 20);

// '09:00-10:30' | '09:00-' (no check-out) | '09:00-09:40,09:55-10:30'
function M13_pairs_(text) {
  return String(text).split(',').map(function (p) {
    var a = p.split('-');
    return [M13_sec_(a[0]), a[1] ? M13_sec_(a[1]) : null];
  });
}
function M13_with_(base, spec) {                      // copy of base, spec replaces some students ('' = absent)
  var v = {};
  Object.keys(base).forEach(function (k) { v[k] = base[k]; });
  Object.keys(spec).forEach(function (k) { if (spec[k] === '') delete v[k]; else v[k] = M13_pairs_(spec[k]); });
  return v;
}
function M13_minutes_(fpMin, start) {                 // {fp: minutes} -> visits in at `start`, out after m minutes
  var v = {};
  Object.keys(fpMin).forEach(function (fp) { var s = M13_sec_(start || '09:00'); v[fp] = [[s, s + fpMin[fp] * 60]]; });
  return v;
}

function M13_scenarios_() {
  var L = function (k, extra) {                       // the usual lecture of scenario k: Ready 08:55, Closed 10:35
    var o = { code: 'M13-A', date: M13_date_(k), ready: '08:55', closed: '10:35' };
    Object.keys(extra || {}).forEach(function (x) { o[x] = extra[x]; });
    return o;
  };
  var normal = M13_normal_(M13_ALL);
  var durs = [95, 90, 85, 80, 75, 70, 65, 60, 55, 50, 45, 40, 35, 30, 25, 95, 85, 75, 65, 55];
  var varied = {};
  M13_ALL.forEach(function (fp) { var s = M13_sec_('09:00') + (fp - 1) * 20; varied[fp] = [[s, s + durs[fp - 1] * 60]]; });
  var S = [];
  var add = function (id, name, thr, lectures, more) {
    var o = { id: id, name: name, thr: thr, lectures: lectures, noise: [], offline: [], resend: null };
    Object.keys(more || {}).forEach(function (x) { o[x] = more[x]; });
    S.push(o);
  };

  add('S01', 'normal lecture: all 20 in and out (90 min)', 50, [L(1, { visits: normal })]);
  add('S02', 'late arrival: 3 students come 65-75 min late', 50,
      [L(2, { visits: M13_with_(normal, { 3: '10:05-10:30', 10: '10:10-10:29', 17: '10:15-10:28' }) })]);
  add('S03', 'early leave: 3 students leave after 20-25 min', 50,
      [L(3, { visits: M13_with_(normal, { 2: '09:00:20-09:20', 9: '09:02:40-09:25', 16: '09:05-09:30' }) })]);
  add('S04', 'forgotten check-out: 4 students never scan out', 50,
      [L(4, { visits: M13_with_(normal, { 4: '09:01-', 11: '09:03:20-', 18: '09:05:40-', 20: '09:06:20-' }) })]);
  add('S05', 're-entry: students leave and come back', 50,
      [L(5, { visits: M13_with_(normal, { 1: '09:00-09:40,09:55-10:30', 8: '09:02:20-09:40,09:55-10:30',
                                          15: '09:04:40-09:40,09:55-10:30', 5: '09:00-09:20,09:25-09:30' }) })]);
  add('S06', 'duplicates on the board: double touches within 10 s are ignored', 50, [L(6, { visits: normal })], {
    noise: [{ type: 'touch', fp: 1, at: M13_normalIn_(1) + 3 }, { type: 'touch', fp: 8, at: M13_normalOut_(8) + 5 },
            { type: 'touch', fp: 15, at: M13_normalIn_(15) + 9 }, { type: 'touch', fp: 7, at: M13_normalOut_(7) + 2 }] });
  add('S07', 'duplicates on the server: every batch is sent twice', 50, [L(7, { visits: normal })], { resend: 'all' });
  add('S08', 'unknown finger: 3 touches of a finger nobody enrolled', 50, [L(8, { visits: normal })], {
    noise: [{ type: 'touch', fp: M13.UNKNOWN_FINGER, at: M13_sec_('09:05') },
            { type: 'touch', fp: M13.UNKNOWN_FINGER, at: M13_sec_('09:06:30') },
            { type: 'touch', fp: M13.UNKNOWN_FINGER, at: M13_sec_('10:20') }] });
  add('S09', 'offline: no Wi-Fi from 09:10, everything arrives at 12:00', 50, [L(9, { visits: normal })], {
    offline: [{ from: '09:10', to: '12:00' }] });
  add('S10', 'offline into the next lecture: lecture A arrives while B is Ready', 50, [
      L(10, { visits: normal }),
      { code: 'M13-B', date: M13_date_(10), ready: '10:55', closed: '12:35', visits: (function () {
          var v = {}; M13_range_(1, 10).forEach(function (fp) { v[fp] = [[M13_sec_('11:00') + fp * 20, M13_sec_('12:20') - fp * 10]]; }); return v; })() }],
    { offline: [{ from: '09:00', to: '11:10' }] });
  add('S11', 'reboot: the last batch is sent again after a restart', 50, [L(11, { visits: normal })], { resend: 'last' });
  add('S12', 'threshold 0 %', 0, [L(12, { visits: varied })]);
  add('S13', 'threshold 50 % (same scans as S12)', 50, [L(13, { visits: varied })]);
  add('S14', 'threshold 70 % (same scans as S12)', 70, [L(14, { visits: varied })]);
  add('S15', 'threshold 100 % (same scans as S12)', 100, [L(15, { visits: varied })]);
  add('S16', 'multi-group: H2 ~90 min, H3 ~60 min, H4 ~45 min', 50, [L(16, { visits: (function () {
      var v = {};
      M13_ALL.forEach(function (fp) {
        var base = fp <= 7 ? 90 : (fp <= 14 ? 60 : 45), s = M13_sec_('09:00') + (fp - 1) * 30;
        v[fp] = [[s, s + (base - (fp % 3) * 4) * 60]];
      });
      return v; })() })]);
  add('S17', 'multi-group: every H4 student forgot to check out', 50, [L(17, { visits: M13_with_(normal,
      { 15: '09:04:40-', 16: '09:05-', 17: '09:05:20-', 18: '09:05:40-', 19: '09:06-', 20: '09:06:20-' }) })]);
  add('S18', 'no valid records: nobody set the session to Ready', 50,
      [L(18, { visits: normal, noReady: true, expect: {} })]);
  add('S19', 'no valid records: lecture held, nobody scanned', 50, [L(19, { visits: {} })]);
  add('S20', 'half the class absent', 50, [L(20, { visits: M13_normal_(M13_range_(1, 10)) })]);
  add('S21', 'exact boundary: 40 min earns, 39 min does not (threshold 80 %)', 80, [L(21, {
      visits: M13_with_(M13_normal_(M13_range_(1, 14)), {}) })], { minutesH4: { 15: 61, 16: 40, 17: 39, 18: 60, 19: 50, 20: 50 } });
  add('S22', 'rounding: required 22.5 min rounds up to 23', 50, [L(22, {
      visits: M13_normal_(M13_range_(1, 7).concat(M13_range_(15, 20))) })], { minutesH3: { 8: 23, 9: 22, 10: 90, 11: 45, 12: 45, 13: 45, 14: 45 } });
  add('S23', 'two lectures the same day (A 09:00, B 11:00)', 50, [
      L(23, { visits: M13_with_(normal, { 6: '' }) }),
      { code: 'M13-B', date: M13_date_(23), ready: '10:55', closed: '12:35', visits: (function () {
          var v = {}; M13_ALL.forEach(function (fp) { if (fp !== 5) v[fp] = [[M13_sec_('11:00') + (fp - 1) * 20, M13_sec_('12:30') - (fp - 1) * 15]]; }); return v; })() }]);
  // Grace time (15 min). FP 1: scanned 08:47, the board was offline, it arrives after Ready -> counts.
  // FP 5: scanned 08:45:30 and sent at once, BEFORE Ready -> stored UNASSIGNED, then M8 v2.7 adopts it
  // when the TA sets Ready at 09:00 (14.5 min before) -> counts. FP 3: 20 min before Ready -> does not count,
  // so FP 3's 10:20 scan is an IN (pending). FP 2 out 12 min after Closed counts, FP 4 out 20 min after does not.
  add('S24', 'grace time: 13-15 min before Ready and 12 min after Closed count (also scans sent before Ready), 20 min not', 50, [
      L(24, { ready: '09:00', closed: '10:30',
              visits: M13_with_(normal, { 1: '08:47-10:20', 2: '09:05-10:42', 3: '08:40-10:20', 4: '09:10-10:50',
                                          5: '08:45:30-10:29' }),
              expect: { 3: '10:20-', 4: '09:10-' } })], { offline: [{ from: '08:46', to: '09:05' }] });
  add('S25', 'mixed: late, early, pending, re-entry, absent, double touch, unknown, offline, reboot (60 %)', 60, [
      L(25, { visits: M13_with_(normal, { 3: '10:00-10:30', 9: '09:02:40-09:30', 12: '09:03:40-',
                                          18: '09:05:40-09:40,10:00-10:25', 20: '' }) })], {
      noise: [{ type: 'touch', fp: 2, at: M13_normalIn_(2) + 4 }, { type: 'touch', fp: M13.UNKNOWN_FINGER, at: M13_sec_('09:30') }],
      offline: [{ from: '10:00', to: '10:25' }], resend: 'last' });

  // fixed-minute groups (S21: H4, S22: H3)
  S.forEach(function (sc) {
    ['minutesH4', 'minutesH3'].forEach(function (k) {
      if (!sc[k]) return;
      var add2 = M13_minutes_(sc[k], '09:00');
      Object.keys(add2).forEach(function (fp) { sc.lectures[0].visits[fp] = add2[fp]; });
    });
  });
  return S;
}

function M13_find_(id) {
  var all = M13_scenarios_();
  for (var i = 0; i < all.length; i++) if (all[i].id === id) return all[i];
  throw new Error('no scenario ' + id);
}


/* ======================================================
 * THE BOARD  (model of M2 + M4: one touch -> IN / OUT / DUPLICATE / UNKNOWN; only IN and OUT are sent)
 * ====================================================== */

function M13_touches_(sc) {                           // every touch on the sensor, in time order
  var t = [];
  sc.lectures.forEach(function (L) {
    Object.keys(L.visits).forEach(function (fp) {
      L.visits[fp].forEach(function (p) {
        t.push({ epoch: M13_epoch_(L.date, p[0]), fp: Number(fp) });
        if (p[1] !== null) t.push({ epoch: M13_epoch_(L.date, p[1]), fp: Number(fp) });
      });
    });
  });
  (sc.noise || []).forEach(function (n) { t.push({ epoch: M13_epoch_(sc.lectures[0].date, n.at), fp: n.fp }); });
  t.sort(function (a, b) { return a.epoch - b.epoch || a.fp - b.fp; });
  return t;
}

function M13_device_(touches) {                       // the same rules as attendance.cpp attProcessAt()
  var uid = {}, state = {};
  M13_students_().forEach(function (s) { uid[s.fp] = Number(s.id); });
  var out = { results: [], events: [] };
  touches.forEach(function (t) {
    var r = { epoch: t.epoch, fp: t.fp, status: '' };
    if (!(t.fp >= 1 && t.fp <= 20)) r.status = 'UNKNOWN';
    else {
      var st = state[t.fp], day = Math.floor((t.epoch + 2 * 3600) / 86400);
      if (st && t.epoch >= st.last && t.epoch - st.last < M13.DUP_SEC) r.status = 'DUPLICATE';
      else {
        r.status = (!st || st.day !== day || !st.inside) ? 'IN' : 'OUT';
        state[t.fp] = { inside: r.status === 'IN', last: t.epoch, day: day };
        out.events.push({ id: 'E' + t.epoch + '-' + t.fp, slot: t.fp, uid: uid[t.fp], epoch: t.epoch, status: r.status });
      }
    }
    out.results.push(r);
  });
  return out;
}

// when each event reaches the server: 5-minute steps, later while offline; batches of max 20 (like M6)
function M13_uploads_(sc, events) {
  var date = sc.lectures[0].date, byAt = {};
  var offline = (sc.offline || []).map(function (o) {
    return { from: M13_epoch_(date, M13_sec_(o.from)), to: M13_epoch_(date, M13_sec_(o.to)) };
  });
  events.forEach(function (e) {
    var at = Math.floor(e.epoch / M13.UPLOAD_EVERY) * M13.UPLOAD_EVERY + M13.UPLOAD_EVERY + 7;
    offline.forEach(function (o) { if (e.epoch >= o.from && e.epoch < o.to && at < o.to + 7) at = o.to + 7; });
    (byAt[at] = byAt[at] || []).push(e);
  });
  var ups = [];
  Object.keys(byAt).map(Number).sort(function (a, b) { return a - b; }).forEach(function (at) {
    var list = byAt[at];
    for (var i = 0; i < list.length; i += 20) ups.push({ at: at, events: list.slice(i, i + 20) });
  });
  var last = ups.length ? ups[ups.length - 1].at : 0;
  if (sc.resend === 'all') ups.slice().forEach(function (u, i) { ups.push({ at: last + 60 + i, events: u.events, resent: true }); });
  if (sc.resend === 'last' && ups.length) ups.push({ at: last + 120, events: ups[ups.length - 1].events, resent: true });
  return ups;
}


/* ======================================================
 * THE ORACLE  - formulas only (Google Sheets computes them)
 * ====================================================== */

var M13_ORACLE_HEADER = ['Scenario', 'Session', 'StudentID', 'FullName', 'Group', 'FingerprintID',
  'In 1', 'Out 1', 'In 2', 'Out 2', 'Threshold %', 'Closed', 'Check-in', 'Check-out', 'Minutes',
  'Group average', 'Required', 'Earned', 'Grade'];
var M13_ORACLE_G_HEADER = ['Scenario', 'Session', 'Group', 'Threshold %', 'Students', 'Checked in', 'Completed',
  'Pending', 'Group average', 'Required', 'Earned'];

function M13_expected_(L) {                           // the visits the Oracle counts
  if (!L.expect) return L.visits;
  var v = {};
  Object.keys(L.visits).forEach(function (k) { v[k] = L.visits[k]; });
  if (Object.keys(L.expect).length === 0) return {};
  Object.keys(L.expect).forEach(function (k) { v[k] = M13_pairs_(L.expect[k]); });
  return v;
}

function M13_oracleRows_() {
  var rows = [], grows = [], students = M13_students_();
  M13_scenarios_().forEach(function (sc) {
    sc.lectures.forEach(function (L) {
      var exp = M13_expected_(L);
      students.forEach(function (s) {
        var r = rows.length + 2, v = exp[s.fp] || [], t = [];
        for (var k = 0; k < 2; k++) {
          var p = v[k];
          t.push(p ? M13_serial_(M13_epoch_(L.date, p[0])) : '');
          t.push(p && p[1] !== null ? M13_serial_(M13_epoch_(L.date, p[1])) : '');
        }
        rows.push([sc.id, L.code, s.id, s.name, s.group, s.fp, t[0], t[1], t[2], t[3], sc.thr, 'Yes',
          '=IF(G' + r + '="","No","Yes")',
          '=IF(G' + r + '="","No",IF(OR(H' + r + '="",AND(I' + r + '<>"",J' + r + '="")),"Pending","Yes"))',
          '=IF(G' + r + '="",0,ROUND((IF(H' + r + '="",0,H' + r + '-G' + r + ')+IF(OR(I' + r + '="",J' + r + '=""),0,J' + r + '-I' + r + '))*1440,5))',
          '=IFERROR(AVERAGEIFS($O:$O,$A:$A,A' + r + ',$B:$B,B' + r + ',$E:$E,E' + r + ',$N:$N,"Yes"),"")',
          '=IF(P' + r + '="","",ROUND(P' + r + '*K' + r + '/100,0))',
          '=IF(OR(L' + r + '<>"Yes",N' + r + '="Pending"),"",IF(AND(N' + r + '="Yes",ISNUMBER(Q' + r + '),O' + r + '>=Q' + r + '),"Yes","No"))',
          '=IF(R' + r + '="Yes",1,IF(R' + r + '="No",0,""))']);
      });
      M13.GROUPS.forEach(function (g) {
        var r = grows.length + 2, crit = 'Oracle!$A:$A,$A' + r + ',Oracle!$B:$B,$B' + r + ',Oracle!$E:$E,$C' + r;
        grows.push([sc.id, L.code, g, sc.thr,
          '=COUNTIFS(' + crit + ')',
          '=COUNTIFS(' + crit + ',Oracle!$M:$M,"Yes")',
          '=COUNTIFS(' + crit + ',Oracle!$N:$N,"Yes")',
          '=COUNTIFS(' + crit + ',Oracle!$N:$N,"Pending")',
          '=IFERROR(ROUND(AVERAGEIFS(Oracle!$O:$O,' + crit + ',Oracle!$N:$N,"Yes"),2),"Awaiting check-out")',
          '=IFERROR(ROUND(AVERAGEIFS(Oracle!$O:$O,' + crit + ',Oracle!$N:$N,"Yes")*$D' + r + '/100,0),"—")',
          '=COUNTIFS(' + crit + ',Oracle!$R:$R,"Yes")']);
      });
    });
  });
  return { rows: rows, grows: grows };
}

function M13_writeOracle_(ss) {
  var o = M13_oracleRows_();
  [[M13.ORACLE, M13_ORACLE_HEADER, o.rows], [M13.ORACLE_G, M13_ORACLE_G_HEADER, o.grows]].forEach(function (t) {
    var sh = ss.getSheetByName(t[0]) || ss.insertSheet(t[0]);
    sh.clearContents();
    sh.getRange(1, 1, 1, t[1].length).setValues([t[1]]);
    sh.getRange(2, 1, t[2].length, t[1].length).setValues(t[2]);      // strings starting with "=" become formulas
    sh.setFrozenRows(1);
  });
  ss.getSheetByName(M13.ORACLE).getRange(2, 7, o.rows.length, 4).setNumberFormat('dd mmm yyyy HH:mm:ss');
  SpreadsheetApp.flush();
}

function M13_readOracle_(ss) {
  var st = {}, gr = {};
  var a = ss.getSheetByName(M13.ORACLE), b = ss.getSheetByName(M13.ORACLE_G);
  a.getRange(2, 1, a.getLastRow() - 1, 19).getValues().forEach(function (r) {
    st[r[0] + '|' + r[1] + '|' + r[5]] = { checkIn: r[12], checkOut: r[13], minutes: r[14], earned: r[17], grade: r[18] };
  });
  b.getRange(2, 1, b.getLastRow() - 1, 11).getValues().forEach(function (r) {
    gr[r[0] + '|' + r[1] + '|' + r[2]] = { n: r[4], cin: r[5], done: r[6], pend: r[7], avg: r[8], req: r[9], earned: r[10] };
  });
  return { st: st, gr: gr };
}


/* ======================================================
 * SCRATCH FILE
 * ====================================================== */

function M13_scratch_() {
  var props = PropertiesService.getScriptProperties(), id = props.getProperty(M13.SCRATCH_PROP), ss = null;
  if (id) { try { ss = SpreadsheetApp.openById(id); } catch (e) { ss = null; } }
  if (!ss) {
    ss = SpreadsheetApp.create(M13.SCRATCH_NAME);
    props.setProperty(M13.SCRATCH_PROP, ss.getId());
  }
  try { ss.setSpreadsheetTimeZone('Africa/Cairo'); } catch (e) { /* not essential */ }
  setupSpreadsheet(ss);                                         // M10: the course tabs (only what is missing)
  return ss;
}

// self-test case 6: students_20.csv -> Students (scratch file only)
function M13_importStudents_(ss) {
  var sh = ss.getSheetByName('Students'), rows = M13_students_().map(function (s) { return [s.id, s.name, s.group, s.fp]; });
  sh.getRange(2, 1, 20, 4).clearContent();
  sh.getRange(2, 1, rows.length, 4).setValues(rows);
  return rows.length;
}

// the REAL server code, pointed at the scratch file for this run only (other executions are not affected)
function M13_withScratch_(ss, fn) {
  var real = getSs_;
  getSs_ = function () { return ss; };
  try { return fn(); } finally { getSs_ = real; }
}

function M13_resetLecture_(ss, sc) {
  ss.getSheetByName('ScanLog').getRange(2, 1, 500, 8).clearContent();
  var sl = ss.getSheetByName('Session_Log');
  if (sl && sl.getLastRow() > 1) sl.getRange(2, 1, sl.getLastRow() - 1, 4).clearContent();   // Session_Log: 4 columns
  var sv = ss.getSheetByName('Session View'), codes = [], stat = [];
  for (var c = 0; c < 8; c++) {
    var L = sc.lectures[c];
    codes.push(L ? L.code : '');
    stat.push(L && L.noReady ? 'Closed' : '');
  }
  sv.getRange(3, 2, 2, 8).setValues([codes, stat]);
  ss.getSheetByName('Settings').getRange(2, 2).setValue(sc.thr + '% of average');
}


/* ======================================================
 * RUN ONE SCENARIO  -> {ok, diffs, ms, sent, stored}
 * ====================================================== */

function M13_play_(ss, sc) {
  M13_resetLecture_(ss, sc);
  var dev = M13_device_(M13_touches_(sc)), ups = M13_uploads_(sc, dev.events);
  var actions = [];
  sc.lectures.forEach(function (L, i) {
    if (L.noReady) return;
    actions.push({ at: M13_epoch_(L.date, M13_sec_(L.ready)), col: 2 + i, code: L.code, status: 'Ready' });
    actions.push({ at: M13_epoch_(L.date, M13_sec_(L.closed)), col: 2 + i, code: L.code, status: 'Closed' });
  });
  ups.forEach(function (u) { actions.push({ at: u.at, upload: u }); });
  actions.sort(function (a, b) { return a.at - b.at || (a.upload ? 1 : 0) - (b.upload ? 1 : 0); });

  var sv = ss.getSheetByName('Session View'), stored = 0, errors = [];
  M13_withScratch_(ss, function () {
    actions.forEach(function (a) {
      if (!a.upload) {                                   // the TA changes Ready / Closed (what onEdit records)
        sv.getRange(4, a.col).setValue(a.status);
        recordSession_(a.code, a.status, a.at);
        return;
      }
      var body = JSON.stringify({ key: getKey_(), device: M13.DEVICE, events: a.upload.events });
      var rep = handlePost_(body, { nowSec: a.at });
      if (!rep.ok) errors.push('upload at ' + a.at + ': ' + rep.error);
      else stored += rep.stored;
    });
  });
  SpreadsheetApp.flush();
  return { dev: dev, uploads: ups, stored: stored, errors: errors };
}

function M13_same_(a, b) {                            // numbers within 0.002; "" never equals 0
  var blank = function (x) { return x === '' || x === null || x === undefined; };
  if (blank(a) || blank(b)) return blank(a) && blank(b);
  if (typeof a === 'number' || typeof b === 'number') return isFinite(Number(a)) && isFinite(Number(b)) && Math.abs(Number(a) - Number(b)) < 0.002;
  return String(a) === String(b);
}

function M13_compare_(ss, sc, oracle) {
  var d = M10_read_(ss), rep = M10_build_(d), diffs = [];
  sc.lectures.forEach(function (L) {
    var anyIn = false;
    M13.GROUPS.forEach(function (g) {
      var o = oracle.gr[sc.id + '|' + L.code + '|' + g];
      if (!o) { diffs.push(L.code + ' ' + g + ': no Oracle row'); return; }
      if (Number(o.cin) > 0) anyIn = true;
      var row = rep.groupRows.filter(function (r) { return r[0] === L.code && r[2] === g; })[0];
      if (!row) { diffs.push(L.code + ' ' + g + ': no Group_Report row'); return; }
      var got = [row[3], row[4], row[5], row[6], row[7], row[8], row[10]];
      var want = [o.n, o.cin, o.done, o.pend, o.avg, o.req, o.earned];
      var names = ['students', 'checked in', 'completed', 'pending', 'average', 'required', 'earned'];
      for (var i = 0; i < got.length; i++) {
        if (!M13_same_(got[i], want[i])) diffs.push(L.code + ' ' + g + ' ' + names[i] + ': system ' + got[i] + ' / oracle ' + want[i]);
      }
    });
    M13.GROUPS.forEach(function (g) {
      var dash = M11_build_(d, L.date, g, L.code);
      var students = M13_students_().filter(function (s) { return s.group === g; });
      if (dash.session !== L.code) {                     // no valid scan at all: the dashboard shows no table
        if (anyIn) diffs.push(L.code + ' ' + g + ': dashboard did not find the lecture');
        return;
      }
      students.forEach(function (s) {
        var o = oracle.st[sc.id + '|' + L.code + '|' + s.fp];
        var r = dash.students.filter(function (x) { return Number(x.fp) === s.fp; })[0];
        if (!r) { diffs.push(L.code + ' FP ' + s.fp + ': not on the dashboard'); return; }
        var got = [r.checkIn, r.checkOut, r.minutes, r.earned, r.grade], want = [o.checkIn, o.checkOut, o.minutes, o.earned, o.grade];
        var names = ['check-in', 'check-out', 'minutes', 'earned', 'grade'];
        for (var i = 0; i < got.length; i++) {
          if (!M13_same_(got[i], want[i])) diffs.push(L.code + ' FP ' + s.fp + ' ' + names[i] + ': system ' + got[i] + ' / oracle ' + want[i]);
        }
      });
    });
  });
  return diffs;
}

function M13_runOne_(ss, sc, oracle) {
  var t0 = Date.now(), p = M13_play_(ss, sc);
  var diffs = p.errors.concat(M13_compare_(ss, sc, oracle));
  return { id: sc.id, name: sc.name, ok: diffs.length === 0, diffs: diffs, ms: Date.now() - t0,
           sent: p.dev.events.length, stored: p.stored };
}


/* ======================================================
 * FST-13  (all 25, continues after Google's time limit)
 * ====================================================== */

function M13_fst13() {
  var t0 = Date.now(), props = PropertiesService.getScriptProperties();
  var ss = M13_scratch_(), all = M13_scenarios_();
  var prog = null;
  try { prog = JSON.parse(props.getProperty(M13.PROGRESS_PROP) || 'null'); } catch (e) { prog = null; }
  if (!prog || prog.version !== M13.VERSION || prog.done.length >= all.length) {
    prog = { version: M13.VERSION, started: new Date().toISOString(), done: [] };
    M13_importStudents_(ss);
    M13_writeOracle_(ss);
  }
  var oracle = M13_readOracle_(ss);
  var doneIds = prog.done.map(function (r) { return r.id; });
  for (var i = 0; i < all.length; i++) {
    if (doneIds.indexOf(all[i].id) >= 0) continue;
    if (Date.now() - t0 > M13.TIME_LIMIT_MS) {
      props.setProperty(M13.PROGRESS_PROP, JSON.stringify(prog));
      var m = 'FST-13: ' + prog.done.length + ' / ' + all.length + ' done - Google time limit reached. Run M13_fst13 again to continue.';
      console.log(m); return m;
    }
    var r = M13_runOne_(ss, all[i], oracle);
    prog.done.push({ id: r.id, ok: r.ok, diffs: r.diffs.slice(0, 5), ms: r.ms, sent: r.sent, stored: r.stored });
    props.setProperty(M13.PROGRESS_PROP, JSON.stringify(prog));
    console.log((r.ok ? 'PASS  ' : 'FAIL  ') + r.id + '  ' + r.name + '  (' + r.sent + ' scans, ' + r.ms + ' ms)' +
                (r.ok ? '' : '\n      ' + r.diffs.slice(0, 5).join('\n      ')));
  }
  var passed = prog.done.filter(function (r) { return r.ok; }).length;
  M13_writeReport_(ss, prog, all);
  var msg = 'FST-13: ' + passed + ' / ' + all.length + (passed === all.length ? ' PASS' : ' - see the FAIL lines') +
            '   (report: tab ' + M13.REPORT + ' in ' + ss.getUrl() + ')';
  console.log(msg);
  return msg;
}

function M13_writeReport_(ss, prog, all) {
  var sh = ss.getSheetByName(M13.REPORT) || ss.insertSheet(M13.REPORT);
  sh.clearContents();
  var rows = [['Scenario', 'What it tests', 'Result', 'Scans sent', 'Rows stored', 'ms', 'Differences']];
  all.forEach(function (sc) {
    var r = prog.done.filter(function (x) { return x.id === sc.id; })[0];
    rows.push([sc.id, sc.name, r ? (r.ok ? 'PASS' : 'FAIL') : 'not run', r ? r.sent : '', r ? r.stored : '', r ? r.ms : '',
               r ? r.diffs.join(' | ') : '']);
  });
  var passed = prog.done.filter(function (r) { return r.ok; }).length;
  rows.push(['', '', '', '', '', '', '']);
  rows.push(['FST-13', M13.VERSION + ', started ' + prog.started, passed + ' / ' + all.length, '', '', '', '']);
  sh.getRange(1, 1, rows.length, 7).setValues(rows);
  sh.setFrozenRows(1);
}

/** Run one scenario (change the id). */
function M13_runScenario() {
  var id = 'S05';
  var ss = M13_scratch_();
  M13_importStudents_(ss);
  M13_writeOracle_(ss);
  var r = M13_runOne_(ss, M13_find_(id), M13_readOracle_(ss));
  var m = (r.ok ? 'PASS  ' : 'FAIL  ') + r.id + '  ' + r.name + (r.ok ? '' : '\n  ' + r.diffs.join('\n  '));
  console.log(m);
  return r.ok;
}


/* ======================================================
 * SELF-TEST  (6 cases of the M13 card)
 * ====================================================== */

function M13_selfTest() {
  var ss = M13_scratch_(), out = [], ok = 0;
  var check = function (cond, label, detail) { if (cond) ok++; out.push((cond ? 'PASS  ' : 'FAIL  ') + label + (cond || !detail ? '' : '   ' + detail)); };

  // 6 first: the dataset imports into Students (the other cases need it)
  var n = M13_importStudents_(ss);
  var back = ss.getSheetByName('Students').getRange(2, 1, 20, 4).getValues();
  var groups = {}, ids = {}, fps = {};
  back.forEach(function (r) { groups[r[2]] = (groups[r[2]] || 0) + 1; ids[String(r[0])] = 1; fps[Number(r[3])] = 1; });
  var idOk = Object.keys(ids).length === 20 && Object.keys(ids).every(function (k) { return /^\d{9}$/.test(k); });
  check(n === 20 && groups.H2 === 7 && groups.H3 === 7 && groups.H4 === 6 && idOk && Object.keys(fps).length === 20 && !fps[0],
        '6 students_20.csv imports into Students: 20 rows, groups 7/7/6, 9-digit IDs, FingerprintID 1-20');

  M13_writeOracle_(ss);
  var o = M13_readOracle_(ss);
  var near = function (a, b) { return Math.abs(Number(a) - Number(b)) < 0.002; };

  // 1-3: three scenarios calculated a second time BY HAND (the numbers below were worked out on paper)
  var g4 = o.gr['S04|M13-A|H2'], s4 = o.st['S04|M13-A|4'], s4b = o.st['S04|M13-A|1'];
  check(g4 && g4.done === 6 && g4.pend === 1 && near(g4.avg, 88.25) && g4.req === 44 && g4.earned === 6 &&
        s4.checkOut === 'Pending' && s4.earned === '' && near(s4b.minutes, 90) && s4b.earned === 'Yes',
        '1 S04 by hand: H2 6 completed + 1 pending, average 88.25, required 44, 6 earned, FP 4 pending',
        JSON.stringify([g4, s4, s4b]));
  var g5 = o.gr['S05|M13-A|H2'], a1 = o.st['S05|M13-A|1'], a5 = o.st['S05|M13-A|5'], a8 = o.st['S05|M13-A|8'];
  check(g5 && near(g5.avg, 77.15) && g5.req === 39 && near(a1.minutes, 75) && a1.earned === 'Yes' &&
        near(a5.minutes, 25) && a5.earned === 'No' && near(a8.minutes, 72.66667),
        '2 S05 by hand: re-entry 40+35 = 75 min, 20+5 = 25 min, average 77.15, required 39, FP 5 not earned',
        JSON.stringify([g5, a1, a5, a8]));
  var g22 = o.gr['S22|M13-A|H3'], b8 = o.st['S22|M13-A|8'], b9 = o.st['S22|M13-A|9'];
  check(g22 && near(g22.avg, 45) && g22.req === 23 && b8.earned === 'Yes' && b9.earned === 'No',
        '3 S22 by hand: H3 average 45 x 50 % = 22.5 -> required 23: 23 min earns, 22 min does not', JSON.stringify([g22, b8, b9]));

  // 4: playback order (S06): touches replayed in time order, duplicates dropped, IN/OUT alternate
  var dev = M13_device_(M13_touches_(M13_find_('S06')));
  var sorted = dev.results.every(function (r, i) { return i === 0 || dev.results[i - 1].epoch <= r.epoch; });
  var seq = function (fp) { return dev.results.filter(function (r) { return r.fp === fp; }).map(function (r) { return r.status; }).join(','); };
  check(sorted && dev.results.length === 44 && dev.events.length === 40 &&
        seq(1) === 'IN,DUPLICATE,OUT' && seq(8) === 'IN,OUT,DUPLICATE' && seq(15) === 'IN,DUPLICATE,OUT' && seq(2) === 'IN,OUT',
        '4 playback order: 44 touches in time order, 4 double touches dropped, 40 scans sent, IN/OUT alternate',
        [seq(1), seq(8), seq(15), dev.results.length, dev.events.length].join(' '));

  // 5: instant mode - a 90-minute lecture (S01, 40 scans) through the real server, M10 and M11 in < 60 s
  var r1 = M13_runOne_(ss, M13_find_('S01'), o);
  check(r1.ok && r1.ms < 60000 && r1.stored === 40, '5 instant mode: S01 90-min lecture replayed in ' + (r1.ms / 1000).toFixed(1) +
        ' s (< 60 s), 40 scans stored, every result equals the Oracle', r1.diffs.slice(0, 3).join(' | '));

  out.unshift('====== M13 SELF-TEST (' + M13.VERSION + ') on ' + ss.getUrl() + ' ======');
  out.push('====== M13 RESULT: ' + ok + ' / 6 ======');
  console.log(out.join('\n'));
  return ok === 6;
}
