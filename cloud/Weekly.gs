/* ======================================================
 * v5  WEEKLY ATTENDANCE FOR ALL GROUPS            file: Weekly.gs
 * ======================================================
 * One device, one Sheet, every group (A1 .. O3), lectures W1 .. W12.
 *
 * TURN IT ON   menu "M8 Attendance" > "Weekly attendance: set up / update tabs"
 *              (after importing the class list). It makes four tabs:
 *   Lecture Control     one row per group, one column per week (W1..W12).
 *                       When group A1 starts its week-3 lecture pick "Ready" in row A1 / column W3,
 *                       pick "Closed" when it ends. The time of each change goes to Session_Log
 *                       as lecture "A1-W3" (same rules as before: 15 min grace, 6 h cap).
 *   Scans               every scan: EventID | Lecture | FingerprintID | Time | StudentID | Group | Name | Note
 *                       A scan joins the open lecture of THE STUDENT'S OWN GROUP. No open lecture ->
 *                       "UNASSIGNED" + a note: type the lecture (e.g. A1-W3) in column B to fix it.
 *   Attendance Section  the TA's layout: Group | Name | ID | W1..W12 (1 / 0), groups in order A1, A2, ...
 *                       1 = checked in AND out AND stayed at least X% of the group's average
 *                       (X = Settings!B2, e.g. "50% of average"); 0 = not (once the lecture is Closed);
 *                       blank = the lecture was not held yet. Weeks the system did not run keep the
 *                       values of the TA's own Excel (saved at import in Imported_Marks).
 *                       Rebuilt every time a lecture is Closed, or with "Weekly attendance: update marks now".
 *   Group View          pick a group (B1) and a week (D1): who came, check-in / check-out, minutes, marks.
 *
 * While the Lecture Control tab does not exist, nothing here runs and the H2 sheet works exactly as in v4
 * (ScanLog, Session View, Weekly Marks). Once it exists, new scans go to the Scans tab (ScanLog is limited
 * to 500 rows by its formulas; 900 students x 2 scans x 12 weeks is about 21 600 rows).
 * The calculation is M9's (Calc.gs M9_computeSession_), run for each lecture with that group's students.
 * ====================================================== */

var WK = {
  VERSION:      'WK-5.0',
  TAB_CONTROL:  'Lecture Control',
  TAB_SCANS:    'Scans',
  TAB_OUT:      'Attendance Section',
  TAB_VIEW:     'Group View',
  TAB_IMPORTED: 'Imported_Marks',
  WEEKS:        12,
  CODE_RE:      /^\s*(.+?)\s*-\s*W\s*(1[0-2]|[1-9])\s*$/i,
  SCAN_HEADERS: ['EventID', 'Lecture', 'FingerprintID', 'Time', 'StudentID', 'Group', 'Name', 'Note'],
  VIEW_FIRST:   5                                   // Group View: student rows start here
};


/* ---------------- small pure helpers ---------------- */

function WK_on_(ss) { return !!(ss || getSs_()).getSheetByName(WK.TAB_CONTROL); }
function WK_gkey_(g) { return String(g === null || g === undefined ? '' : g).trim().toUpperCase(); }
function WK_code_(group, week) { return String(group).trim() + '-W' + week; }
function WK_parse_(code) {
  var m = String(code === null || code === undefined ? '' : code).match(WK.CODE_RE);
  return m ? { group: m[1], week: Number(m[2]) } : null;
}
function WK_weeks_() { var w = []; for (var i = 1; i <= WK.WEEKS; i++) w.push('W' + i); return w; }

// natural order: A1, A2, A10, B1 ...
function WK_groupCmp_(a, b) {
  var x = String(a).toUpperCase().match(/\d+|\D+/g) || [], y = String(b).toUpperCase().match(/\d+|\D+/g) || [];
  for (var i = 0; i < Math.min(x.length, y.length); i++) {
    if (x[i] === y[i]) continue;
    var nx = /^\d/.test(x[i]), ny = /^\d/.test(y[i]);
    if (nx && ny) return Number(x[i]) - Number(y[i]);
    return x[i] < y[i] ? -1 : 1;
  }
  return x.length - y.length;
}

function WK_try_(fn) { try { fn(); } catch (e) { /* cosmetic only */ } }

function WK_cellText_(v) { return String(v === null || v === undefined ? '' : v).trim(); }


/* ---------------- reading the sheet ---------------- */

// Students tab -> [{row, id, name, group, fp}] (rows with ID, group and a FingerprintID 1..999)
function WK_students_(ss) {
  var sh = ss.getSheetByName(M8.SHEET_STUDENTS);
  if (!sh || sh.getLastRow() < 2) return [];
  var out = [];
  sh.getRange(2, 1, sh.getLastRow() - 1, 4).getValues().forEach(function (r, i) {
    var id = WK_cellText_(r[0]), group = WK_cellText_(r[2]), fp = toInt_(r[3]);
    if (!id || !group || !(fp >= 1 && fp <= M8.MAX_STUDENTS)) return;
    out.push({ row: i + 2, id: id.replace(/\.0+$/, ''), name: WK_cellText_(r[1]), group: group, fp: fp });
  });
  return out;
}

// the groups, in natural order, each with the exact spelling used in Students
function WK_groups_(students) {
  var seen = {}, out = [];
  students.forEach(function (s) { var k = WK_gkey_(s.group); if (!seen[k]) { seen[k] = true; out.push(s.group); } });
  return out.sort(WK_groupCmp_);
}

// Lecture Control grid -> {group, rows:[{row, group, cells:[12 status]}]}
function WK_grid_(ss) {
  var sh = ss.getSheetByName(WK.TAB_CONTROL);
  if (!sh || sh.getLastRow() < 2) return [];
  return sh.getRange(2, 1, sh.getLastRow() - 1, 1 + WK.WEEKS).getValues().map(function (r, i) {
    return { row: i + 2, group: WK_cellText_(r[0]), cells: r.slice(1).map(WK_cellText_) };
  }).filter(function (x) { return x.group; });
}

function WK_readyCodes_(ss) {
  var out = [];
  WK_grid_(ss).forEach(function (g) {
    g.cells.forEach(function (st, w) { if (st === M8.READY) out.push(WK_code_(g.group, w + 1)); });
  });
  return out;
}

// status of every lecture: the Lecture Control cell, else the last Session_Log change
function WK_status_(ss) {
  var status = {}, sh = ss.getSheetByName(M8.SHEET_SESSIONLOG);
  if (sh && sh.getLastRow() >= 2) {
    sh.getRange(2, 1, sh.getLastRow() - 1, 4).getValues()
      .map(function (r) { return { code: WK_cellText_(r[1]), st: WK_cellText_(r[2]), t: Number(r[3]) }; })
      .filter(function (x) { return WK_parse_(x.code) && (x.st === M8.READY || x.st === M8.CLOSED); })
      .sort(function (a, b) { return a.t - b.t; })
      .forEach(function (x) { status[WK_canon_(x.code)] = x.st; });
  }
  WK_grid_(ss).forEach(function (g) {
    g.cells.forEach(function (st, w) { if (st === M8.READY || st === M8.CLOSED) status[WK_code_(g.group, w + 1)] = st; });
  });
  return status;
}

// "a1 - w3" -> "A1-W3" (group spelled as in Lecture Control / Students when known)
var WK_groupNames_ = null;
function WK_canon_(code) {
  var p = WK_parse_(code);
  if (!p) return WK_cellText_(code);
  var g = p.group;
  if (WK_groupNames_ && WK_groupNames_[WK_gkey_(g)]) g = WK_groupNames_[WK_gkey_(g)];
  return WK_code_(g, p.week);
}

function WK_scansTab_(ss) {
  var sh = ss.getSheetByName(WK.TAB_SCANS);
  if (!sh) {
    sh = ss.insertSheet(WK.TAB_SCANS);
    sh.getRange(1, 1, 1, WK.SCAN_HEADERS.length).setValues([WK.SCAN_HEADERS]);
    WK_try_(function () { sh.setFrozenRows(1); });
  }
  return sh;
}

/**
 * Everything the calculation needs, in the same shape as M10_read_ (so M11's dashboard can use it):
 * {sessions:[codes], status:{code:'Ready'|'Closed'}, students:[{id,name,group,fp}], scans:[{session,fp,at,dir}],
 *  settingsB2, demoH4:'', groups:[...]}
 */
function WK_read_(ss) {
  var tz = ss.getSpreadsheetTimeZone();
  var students = WK_students_(ss);
  var groups = WK_groups_(students);
  WK_groupNames_ = {};
  groups.forEach(function (g) { WK_groupNames_[WK_gkey_(g)] = g; });
  WK_grid_(ss).forEach(function (g) { if (!WK_groupNames_[WK_gkey_(g.group)]) WK_groupNames_[WK_gkey_(g.group)] = g.group; });

  students.forEach(function (s) { s.group = WK_groupNames_[WK_gkey_(s.group)]; });   // one spelling per group
  var status = WK_status_(ss);
  var groupOfFp = {};
  students.forEach(function (s) { groupOfFp[s.fp] = WK_gkey_(s.group); });

  var rows = [], sh = ss.getSheetByName(WK.TAB_SCANS);
  if (sh && sh.getLastRow() >= 2) {
    var seen = {};
    sh.getRange(2, 1, sh.getLastRow() - 1, 4).getValues().forEach(function (r, i) {
      var id = WK_cellText_(r[0]);
      if (!id || seen[id]) return;                                  // empty / the same scan twice
      seen[id] = true;
      var code = WK_canon_(r[1]), p = WK_parse_(code), fp = toInt_(r[2]), at = M9_serial_(r[3], tz);
      if (!p || !status[code] || typeof at !== 'number' || !groupOfFp[fp]) return;   // not a lecture / unknown student
      if (groupOfFp[fp] !== WK_gkey_(p.group)) return;              // a scan of another group's student
      rows.push({ row: i + 2, session: code, fp: fp, at: at });
    });
  }

  // IN / OUT alternate per lecture + student in time order (M9's rule)
  var by = {};
  rows.forEach(function (r) { (by[r.session + '|' + r.fp] = by[r.session + '|' + r.fp] || []).push(r); });
  var scans = [];
  Object.keys(by).forEach(function (k) {
    by[k].sort(function (a, b) { return (a.at - b.at) || (a.row - b.row); })
         .forEach(function (r, n) { scans.push({ session: r.session, fp: r.fp, at: r.at, dir: n % 2 === 0 ? 'IN' : 'OUT' }); });
  });

  var sessions = Object.keys(status).sort(function (a, b) {
    var x = WK_parse_(a), y = WK_parse_(b);
    return WK_groupCmp_(x.group, y.group) || (x.week - y.week);
  });
  var se = ss.getSheetByName(M8.SHEET_SETTINGS);
  return { sessions: sessions, status: status, students: students.map(function (s) { return { id: s.id, name: s.name, group: s.group, fp: s.fp }; }),
           scans: scans, settingsB2: se ? se.getRange(2, 2).getValue() : '', demoH4: '', groups: groups };
}


/* ---------------- the calculation (pure) ---------------- */

/**
 * d from WK_read_, imported = {studentId: [12 values]}.
 * -> {lectures: {code: {group, week, status, held, average, required, threshold, rows}}, marks: {studentId: [12]}}
 */
function WK_compute_(d, imported) {
  var bySession = {};
  d.scans.forEach(function (x) { (bySession[x.session] = bySession[x.session] || []).push(x); });
  var byGroup = {};
  d.students.forEach(function (s) { (byGroup[WK_gkey_(s.group)] = byGroup[WK_gkey_(s.group)] || []).push(s); });

  var lectures = {}, marks = {};
  d.students.forEach(function (s) {
    var imp = (imported && imported[s.id]) || [];
    marks[s.id] = [];
    for (var w = 0; w < WK.WEEKS; w++) marks[s.id].push(imp[w] === 0 || imp[w] === 1 ? imp[w] : '');
  });

  d.sessions.forEach(function (code) {
    var p = WK_parse_(code), list = byGroup[WK_gkey_(p.group)] || [];
    if (!list.length) return;
    var opts = M10_opts_(d, code, list[0].group);                    // Settings threshold, Closed?, > 100 % = none
    var mine = bySession[code] || [];
    var res = M9_computeSession_(mine, list, code, opts);
    var held = mine.length > 0;                                      // Closed without one scan = not held (M10 rule)
    lectures[code] = { group: list[0].group, week: p.week, status: d.status[code], held: held,
                       average: res.average, required: res.required, threshold: res.threshold, rows: res.rows };
    if (d.status[code] !== M8.CLOSED || !held) return;
    res.rows.forEach(function (r) { marks[r.id][p.week - 1] = r.earned === 'Yes' ? 1 : 0; });   // forgot to check out = 0
  });
  return { lectures: lectures, marks: marks };
}

// the "Attendance Section" rows: header (2 rows), then per group a group row and its students
function WK_sectionRows_(d, result) {
  var head1 = ['Group', 'Name', 'ID', 'Attendance Section'], head2 = ['', '', ''];
  for (var i = 1; i < WK.WEEKS; i++) head1.push('');
  head2 = head2.concat(WK_weeks_());
  var rows = [head1, head2];
  WK_groups_(d.students).forEach(function (g) {
    var sep = [g, '', '']; for (var w = 0; w < WK.WEEKS; w++) sep.push('');
    rows.push(sep);
    d.students.filter(function (s) { return WK_gkey_(s.group) === WK_gkey_(g); }).forEach(function (s) {
      rows.push([s.group, s.name, s.id].concat(result.marks[s.id]));
    });
  });
  return rows;
}


/* ---------------- writing ---------------- */

function WK_imported_(ss) {
  var sh = ss.getSheetByName(WK.TAB_IMPORTED), out = {};
  if (!sh || sh.getLastRow() < 2) return out;
  sh.getRange(2, 1, sh.getLastRow() - 1, 2 + WK.WEEKS).getValues().forEach(function (r) {
    var id = WK_cellText_(r[0]).replace(/\.0+$/, '');
    if (id) out[id] = r.slice(2).map(function (v) { return v === 1 || v === '1' ? 1 : (v === 0 || v === '0' ? 0 : ''); });
  });
  return out;
}

/** Rebuilds "Attendance Section" (+ Group View). Returns a short text. */
function WK_build_(ssOpt) {
  var ss = ssOpt || getSs_();
  var d = WK_read_(ss);
  var result = WK_compute_(d, WK_imported_(ss));
  var rows = WK_sectionRows_(d, result);

  var sh = ss.getSheetByName(WK.TAB_OUT) || ss.insertSheet(WK.TAB_OUT);
  sh.clearContents();
  WK_try_(function () { sh.getRange(1, 3, rows.length, 1).setNumberFormat('@'); });     // IDs stay as typed
  sh.getRange(1, 1, rows.length, 3 + WK.WEEKS).setValues(rows);
  WK_try_(function () { sh.getRange(1, 4, 1, WK.WEEKS).merge(); });
  WK_try_(function () { sh.setFrozenRows(2); });

  WK_try_(function () { WK_refreshView_(ss, d, result); });
  var held = Object.keys(result.lectures).filter(function (k) { return result.lectures[k].held && result.lectures[k].status === M8.CLOSED; }).length;
  return 'Attendance Section: ' + d.students.length + ' students, ' + WK_groups_(d.students).length + ' groups, ' + held + ' closed lecture(s)';
}

/** Menu: Lecture Control + Scans + Attendance Section + Group View (safe to run again after a new import). */
function WK_setup() {
  var ss = getSs_();
  var msg = WK_setup_(ss);
  try { SpreadsheetApp.getUi().alert('Weekly attendance', msg, SpreadsheetApp.getUi().ButtonSet.OK); } catch (e) { console.log(msg); }
  return msg;
}

function WK_setup_(ss) {
  getSheet_(ss, M8.SHEET_SESSIONLOG, SESSIONLOG_HEADERS);
  var students = WK_students_(ss), groups = WK_groups_(students);
  if (!groups.length) return 'No students with a group and a FingerprintID yet: import the class list first.';

  // Lecture Control: keep what is already there, add the new groups, keep the natural order
  var sh = ss.getSheetByName(WK.TAB_CONTROL), old = {};
  if (sh) WK_grid_(ss).forEach(function (g) { old[WK_gkey_(g.group)] = g.cells; });
  else sh = ss.insertSheet(WK.TAB_CONTROL);
  var all = groups.slice();
  Object.keys(old).forEach(function (k) {                               // a group no longer in Students keeps its row
    if (!all.some(function (g) { return WK_gkey_(g) === k; })) {
      var keep = WK_grid_(ss).filter(function (g) { return WK_gkey_(g.group) === k; })[0];
      if (keep && keep.cells.some(function (c) { return c; })) all.push(keep.group);
    }
  });
  all.sort(WK_groupCmp_);
  var count = {};
  students.forEach(function (s) { count[WK_gkey_(s.group)] = (count[WK_gkey_(s.group)] || 0) + 1; });
  var body = all.map(function (g) {
    var cells = old[WK_gkey_(g)] || [];
    var r = [g]; for (var w = 0; w < WK.WEEKS; w++) r.push(cells[w] || '');
    r.push(count[WK_gkey_(g)] || 0);
    return r;
  });
  var prevLast = sh.getLastRow();
  if (prevLast > all.length + 1) sh.getRange(all.length + 2, 1, prevLast - all.length - 1, 2 + WK.WEEKS).clearContent();
  sh.getRange(1, 1, 1, 2 + WK.WEEKS).setValues([['Group'].concat(WK_weeks_()).concat(['Students'])]);
  sh.getRange(2, 1, body.length, 2 + WK.WEEKS).setValues(body);
  sh.getRange(1, 3 + WK.WEEKS).setValue('Lecture starts: pick Ready in the row of the group, column of the week. Lecture ends: pick Closed.');
  var rule = SpreadsheetApp.newDataValidation().requireValueInList([M8.READY, M8.CLOSED], true).setAllowInvalid(false).build();
  sh.getRange(2, 2, body.length, WK.WEEKS).setDataValidation(rule);
  WK_try_(function () { sh.setFrozenRows(1); });
  WK_try_(function () { sh.setFrozenColumns(1); });
  WK_try_(function () {
    var rng = sh.getRange(2, 2, body.length, WK.WEEKS);
    var green = SpreadsheetApp.newConditionalFormatRule().whenTextEqualTo(M8.READY).setBackground('#b7e1cd').setRanges([rng]).build();
    var grey  = SpreadsheetApp.newConditionalFormatRule().whenTextEqualTo(M8.CLOSED).setBackground('#e0e0e0').setRanges([rng]).build();
    sh.setConditionalFormatRules([green, grey]);
  });

  WK_scansTab_(ss);
  WK_viewSetup_(ss, all);
  var built = WK_build_(ss);
  return 'Ready: ' + all.length + ' groups x ' + WK.WEEKS + ' weeks in "' + WK.TAB_CONTROL + '". ' + built + '.';
}

/** Menu: rebuild the marks now. */
function WK_updateMarks() {
  var msg = WK_build_(getSs_());
  try { SpreadsheetApp.getActiveSpreadsheet().toast(msg, 'Weekly attendance', 8); } catch (e) { console.log(msg); }
  return msg;
}


/* ---------------- Group View ---------------- */

function WK_viewSetup_(ss, groups) {
  var sh = ss.getSheetByName(WK.TAB_VIEW) || ss.insertSheet(WK.TAB_VIEW);
  var g = WK_cellText_(sh.getRange(1, 2).getValue()) || groups[0];
  var w = WK_cellText_(sh.getRange(1, 4).getValue()) || 'W1';
  sh.getRange(1, 1, 1, 6).setValues([['Group', g, 'Week', w, 'Status', '']]);
  sh.getRange(1, 2).setDataValidation(SpreadsheetApp.newDataValidation().requireValueInList(groups, true).setAllowInvalid(false).build());
  sh.getRange(1, 4).setDataValidation(SpreadsheetApp.newDataValidation().requireValueInList(WK_weeks_(), true).setAllowInvalid(false).build());
  WK_try_(function () { sh.setFrozenRows(WK.VIEW_FIRST - 1); });
}

function WK_refreshView() {
  var ss = getSs_();
  WK_refreshView_(ss);
  return 'Group View updated';
}

function WK_refreshView_(ss, d, result) {
  var sh = ss.getSheetByName(WK.TAB_VIEW);
  if (!sh) return;
  d = d || WK_read_(ss);
  result = result || WK_compute_(d, WK_imported_(ss));
  var group = WK_cellText_(sh.getRange(1, 2).getValue()), wk = WK_cellText_(sh.getRange(1, 4).getValue()).toUpperCase();
  var week = Number(wk.replace(/^W/, '')) || 1;
  var list = d.students.filter(function (s) { return WK_gkey_(s.group) === WK_gkey_(group); });
  var code = list.length ? WK_code_(list[0].group, week) : WK_code_(group, week);
  var lec = result.lectures[code];

  var last = Math.max(sh.getLastRow(), WK.VIEW_FIRST);
  sh.getRange(2, 1, last - 1, 7 + WK.WEEKS).clearContent();
  var st = !lec || !lec.status ? 'not started' : (lec.status === M8.READY ? 'Ready (lecture running)' : (lec.held ? 'Closed' : 'Closed (no scans)'));
  sh.getRange(1, 6).setValue(st);
  var count = function (f) { return lec ? lec.rows.filter(f).length : 0; };
  sh.getRange(2, 1, 1, 10).setValues([[
    'Threshold', lec && lec.threshold !== null ? Math.round(lec.threshold * 100) + '%' : '',
    'Average (min)', lec && lec.average !== null ? M9_round_(lec.average, 2) : '',
    'Required (min)', lec && lec.required !== null ? lec.required : '',
    'Checked in', count(function (r) { return r.checkIn === 'Yes'; }),
    'Completed', count(function (r) { return r.checkOut === 'Yes'; })]]);

  var tz = ss.getSpreadsheetTimeZone(), timeOf = {};
  d.scans.forEach(function (x) {
    if (x.session !== code) return;
    var t = timeOf[x.fp] || (timeOf[x.fp] = { inAt: null, outAt: null });
    if (x.dir === 'IN' && (t.inAt === null || x.at < t.inAt)) t.inAt = x.at;
    if (x.dir === 'OUT' && (t.outAt === null || x.at > t.outAt)) t.outAt = x.at;
  });
  var hhmm = function (v) { if (v === null || v === undefined) return ''; var m = Math.round((v - Math.floor(v)) * 1440); return pad2_(Math.floor(m / 60) % 24) + ':' + pad2_(m % 60); };

  var head = ['FingerprintID', 'StudentID', 'Name', 'Check-in', 'Check-out', 'Minutes', 'Mark ' + 'W' + week].concat(WK_weeks_());
  var rows = [head];
  list.forEach(function (s, i) {
    var r = lec ? lec.rows[i] : null, t = timeOf[s.fp] || {};
    rows.push([s.fp, s.id, s.name, hhmm(t.inAt), hhmm(t.outAt), r && r.checkIn === 'Yes' ? M9_round_(r.minutes, 2) : '',
               result.marks[s.id][week - 1]].concat(result.marks[s.id]));
  });
  WK_try_(function () { sh.getRange(WK.VIEW_FIRST - 1, 2, rows.length, 1).setNumberFormat('@'); });
  sh.getRange(WK.VIEW_FIRST - 1, 1, rows.length, head.length).setValues(rows);
}


/* ---------------- server side: scans + lecture changes ---------------- */

// slot -> student (exact Students spelling)
function WK_bySlot_(ss) {
  var out = {};
  WK_students_(ss).forEach(function (s) { out[s.fp] = s; });
  return out;
}

// M8 storeEvents_ hands over here once Lecture Control exists
function WK_storeEvents_(ss, events, now, device) {
  var sh = WK_scansTab_(ss);
  var last = sh.getLastRow(), known = {};
  if (last >= 2) sh.getRange(2, 1, last - 1, 1).getValues().forEach(function (r) { var id = WK_cellText_(r[0]); if (id) known[id] = true; });

  var bySlot = WK_bySlot_(ss);
  var windows = sessionWindows_(ss, now).filter(function (w) { return WK_parse_(w.code); });
  var ready = WK_readyCodes_(ss);
  var out = [], ack = [], dups = 0, unassigned = 0;

  events.forEach(function (ev) {
    ack.push(ev.id);
    if (known[ev.id]) { dups++; return; }
    known[ev.id] = true;
    var s = bySlot[ev.slot], session = M8.UNASSIGNED, note = '';
    if (!s) {
      note = 'auto: FingerprintID ' + ev.slot + ' is not in Students';
    } else {
      var g = WK_gkey_(s.group);
      var mine = windows.filter(function (w) { return WK_gkey_(WK_parse_(w.code).group) === g; });
      var rn = ready.filter(function (c) { return WK_gkey_(WK_parse_(c).group) === g; });
      session = sessionFor_(ev.epoch, mine, rn, now);
      if (session !== M8.UNASSIGNED) session = WK_code_(s.group, WK_parse_(session).week);
      else note = 'auto: no lecture of group ' + s.group + ' was Ready at this time - type it in column B (e.g. ' + WK_code_(s.group, 1) + ')';
    }
    if (session === M8.UNASSIGNED) unassigned++;
    out.push([ev.id, session, ev.slot, toSheetDate_(ev.epoch), s ? String(s.id) : '', s ? s.group : '', s ? s.name : '', note]);
  });

  if (out.length) {
    var start = Math.max(last, 1) + 1;
    WK_try_(function () { sh.getRange(start, 5, out.length, 1).setNumberFormat('@'); });
    sh.getRange(start, 1, out.length, WK.SCAN_HEADERS.length).setValues(out);
    SpreadsheetApp.flush();                                           // saved BEFORE the ack
    WK_try_(function () { sh.getRange(start, 4, out.length, 1).setNumberFormat(M8.DATE_FORMAT); SpreadsheetApp.flush(); });
  }
  return { ok: true, ack: ack, stored: out.length, duplicates: dups, unassigned: unassigned };
}

// Ready set: scans of THAT group made up to 15 min before join the lecture (rows the system marked only)
function WK_adoptEarly_(ss, code, epoch) {
  var p = WK_parse_(code), sh = ss.getSheetByName(WK.TAB_SCANS);
  if (!p || !sh || sh.getLastRow() < 2) return 0;
  var n = sh.getLastRow() - 1, v = sh.getRange(2, 1, n, 8).getValues(), adopted = 0;
  for (var i = 0; i < n; i++) {
    if (WK_cellText_(v[i][1]) !== M8.UNASSIGNED || String(v[i][7]).indexOf('auto:') !== 0) continue;
    if (WK_gkey_(v[i][5]) !== WK_gkey_(p.group)) continue;
    var t = sheetEpoch_(v[i][3]);
    if (t === null || t < epoch - M8.GRACE_SEC || t > epoch) continue;
    sh.getRange(2 + i, 2).setValue(code);
    sh.getRange(2 + i, 8).setValue('auto: scanned ' + Math.max(1, Math.round((epoch - t) / 60)) + ' min before Ready - joined ' + code);
    adopted++;
  }
  if (adopted) SpreadsheetApp.flush();
  return adopted;
}

// onEdit hands over here (Code.gs): a status picked in Lecture Control, or a group / week picked in Group View
function WK_onEdit_(e) {
  var sh = e.range.getSheet(), name = sh.getName(), ss = getSs_();
  if (name === WK.TAB_VIEW) {
    var cA = e.range.getColumn(), cB = cA + e.range.getNumColumns() - 1;
    if (e.range.getRow() === 1 && cA <= 4 && cB >= 2) WK_refreshView_(ss);
    return true;
  }
  if (name !== WK.TAB_CONTROL) return false;
  var now = Math.floor(Date.now() / 1000), closed = false;
  var r0 = e.range.getRow(), c0 = e.range.getColumn();
  for (var r = r0; r < r0 + e.range.getNumRows(); r++) {
    if (r < 2) continue;
    var group = WK_cellText_(sh.getRange(r, 1).getValue());
    if (!group) continue;
    for (var c = c0; c < c0 + e.range.getNumColumns(); c++) {
      if (c < 2 || c > 1 + WK.WEEKS) continue;
      var st = WK_cellText_(sh.getRange(r, c).getValue());
      if (st !== M8.READY && st !== M8.CLOSED) continue;
      var code = WK_code_(group, c - 1);
      recordSession_(code, st, now);
      if (st === M8.CLOSED) closed = true;
    }
  }
  if (closed) WK_build_(ss);
  return true;
}


/* ---------------- import hook ---------------- */

// Import.gs: weeks W1..W12 found in the TA's file -> Imported_Marks (by StudentID); other students stay
function WK_saveImported_(ss, list) {
  if (!list || !list.length) return 0;
  var sh = ss.getSheetByName(WK.TAB_IMPORTED);
  if (!sh) {
    sh = ss.insertSheet(WK.TAB_IMPORTED);
    sh.getRange(1, 1, 1, 2 + WK.WEEKS).setValues([['StudentID', 'Group'].concat(WK_weeks_())]);
  }
  var rows = sh.getLastRow() >= 2 ? sh.getRange(2, 1, sh.getLastRow() - 1, 2 + WK.WEEKS).getValues() : [];
  var at = {};
  rows.forEach(function (r, i) { at[WK_cellText_(r[0]).replace(/\.0+$/, '')] = i; });
  list.forEach(function (x) {
    var row = [String(x.id), x.group].concat(x.weeks);
    if (at[String(x.id)] !== undefined) rows[at[String(x.id)]] = row;
    else { at[String(x.id)] = rows.length; rows.push(row); }
  });
  WK_try_(function () { sh.getRange(2, 1, rows.length, 1).setNumberFormat('@'); });
  sh.getRange(2, 1, rows.length, 2 + WK.WEEKS).setValues(rows);
  return list.length;
}
