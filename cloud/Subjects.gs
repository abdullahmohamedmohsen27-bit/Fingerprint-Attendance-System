/* ======================================================
 * v6  ALL SUBJECTS, 2 BOARDS                     file: Subjects.gs
 * ======================================================
 * One Sheet for every subject (Math 3, Computer Architecture, AI, ...). Every TA imports his own
 * subject's list; the lists may differ (repeaters from level 3 / 4, other groups ...).
 * A student is ONE person (his ID) with ONE fingerprint per board, and one group PER SUBJECT.
 *
 * TURN IT ON   menu "M8 Attendance" > "All subjects: set up" (or simply import a list and name its subject).
 * TABS
 *   Subjects            Code | Name | Threshold | Students | Groups     (Code = short name used in lectures: MATH3, CA, AI ...)
 *   People              StudentID | FullName | Slot B1 | Slot B2 | Subjects
 *                       a person gets a slot (fingerprint number) on each board he needs; slots never move
 *   Enrollments         Subject | StudentID | Group | FullName       (one row per student per subject)
 *   Lectures            Subject | Group | Board | W1..W12 | Students
 *                       lecture starts: pick Ready in the row of the subject + group, column of the week; ends: Closed.
 *                       Board = which board is in that room (1 or 2). A new group gets the board its name already
 *                       has in another subject, else board 1 while it has room (999), else board 2.
 *   Attendance Scans    EventID | Lecture | Board | FingerprintID | Time | StudentID | Name | Note
 *   Att <Code>          one per subject, the TA's layout: Group | Name | ID | W1..W12 (1 / 0), groups in order
 *   Lecture View        pick subject (B1), group (D1), week (F1)
 *
 * A LECTURE is "<Code> <Group>-W<n>", e.g. "CA H2-W3". A scan joins the open lecture of ONE OF THE STUDENT'S
 * OWN groups (any subject). Back to back lectures: a student who checked in to lecture X and scans within
 * X's time (+15 min) is checking OUT of X, even if his next lecture has just started.
 * BOARDS   the board is known from its DEVICE_ID (sync_config.h): ESP32-01 = board 1, ESP32-02 = board 2.
 *          Each board pulls only the people who have a slot on it.
 * The marks: M9's engine (Calc.gs M9_computeSession_) per lecture, with that subject's threshold
 * (Subjects column C, e.g. "50% of average"; empty = Settings!B2).
 * ====================================================== */

var SJ = {
  VERSION:     'SJ-6.0',
  TAB_SUBJ:    'Subjects',
  TAB_PEOPLE:  'People',
  TAB_ENR:     'Enrollments',
  TAB_LEC:     'Lectures',
  TAB_SCANS:   'Attendance Scans',
  TAB_VIEW:    'Lecture View',
  TAB_WEEKS:   'Imported_Weeks',
  ATT_PREFIX:  'Att ',
  BOARDS:      2,
  WEEKS:       12,
  LEC_W0:      4,                       // Lectures: W1 is column D
  TAIL_ROWS:   5000,                    // a POST looks back this many scan rows (repeats, open check-ins)
  CODE_RE:     /^\s*([A-Za-z0-9]{1,8})\s+(\S+?)\s*-\s*W\s*(1[0-2]|[1-9])\s*$/i,
  SCAN_HEADERS: ['EventID', 'Lecture', 'Board', 'FingerprintID', 'Time', 'StudentID', 'Name', 'Note'],
  DEFAULT_THRESHOLD: '50% of average'
};


/* ---------------- helpers ---------------- */

function SJ_on_(ss) { ss = ss || getSs_(); return !!(ss.getSheetByName(SJ.TAB_SUBJ) && ss.getSheetByName(SJ.TAB_LEC)); }
function SJ_t_(v) { return String(v === null || v === undefined ? '' : v).trim(); }
function SJ_id_(v) { var s = SJ_t_(v).replace(/\.0+$/, ''); return /^\d{1,9}$/.test(s) ? String(Number(s)) : ''; }
function SJ_gk_(g) { return SJ_t_(g).toUpperCase(); }
function SJ_code_(subj, group, week) { return SJ_t_(subj).toUpperCase() + ' ' + SJ_t_(group) + '-W' + week; }
function SJ_parse_(code) {
  var m = SJ_t_(code).match(SJ.CODE_RE);
  return m ? { subj: m[1].toUpperCase(), group: m[2], week: Number(m[3]) } : null;
}
function SJ_weeks_() { var w = []; for (var i = 1; i <= SJ.WEEKS; i++) w.push('W' + i); return w; }
function SJ_try_(fn) { try { fn(); } catch (e) { /* cosmetic only */ } }
function SJ_cmp_(a, b) {                     // natural order A1, A2, A10, B1
  return (typeof WK_groupCmp_ === 'function') ? WK_groupCmp_(a, b) : (String(a) < String(b) ? -1 : String(a) > String(b) ? 1 : 0);
}
// "Computer Architecture" -> "CA", "Math 3" -> "MATH3", "AI" -> "AI"
function SJ_codeFor_(name) {
  var w = SJ_t_(name).replace(/[^A-Za-z0-9 ]/g, ' ').split(/\s+/).filter(function (x) { return x; });
  if (!w.length) return '';
  if (w.length === 1) return w[0].toUpperCase().slice(0, 8);
  if (w.length === 2 && /^\d+$/.test(w[1])) return (w[0].slice(0, 6) + w[1]).toUpperCase().slice(0, 8);
  return w.map(function (x) { return /^\d+$/.test(x) ? x : x[0]; }).join('').toUpperCase().slice(0, 8);
}
// device id -> board number: "ESP32-01" = 1, "ESP32-02" = 2
function SJ_boardOf_(device) {
  var m = SJ_t_(device).match(/(\d+)\s*$/);
  var n = m ? Number(m[1]) : 1;
  return (n >= 1 && n <= SJ.BOARDS) ? n : null;
}
function SJ_rows_(sh, ncol) { return (sh && sh.getLastRow() >= 2) ? sh.getRange(2, 1, sh.getLastRow() - 1, ncol).getValues() : []; }
function SJ_tab_(ss, name, header) {
  var sh = ss.getSheetByName(name);
  if (!sh) {
    sh = ss.insertSheet(name);
    sh.getRange(1, 1, 1, header.length).setValues([header]);
    SJ_try_(function () { sh.setFrozenRows(1); });
  }
  return sh;
}
// rewrite a whole tab body (row 2 down), keeping the header
function SJ_write_(sh, rows, ncol, textCols) {
  var last = sh.getLastRow();
  if (last >= 2) sh.getRange(2, 1, last - 1, ncol).clearContent();
  if (!rows.length) return;
  (textCols || []).forEach(function (c) { SJ_try_(function () { sh.getRange(2, c, rows.length, 1).setNumberFormat('@'); }); });
  sh.getRange(2, 1, rows.length, ncol).setValues(rows);
}


/* ---------------- reading the tabs ---------------- */

function SJ_subjects_(ss) {
  return SJ_rows_(ss.getSheetByName(SJ.TAB_SUBJ), 3).map(function (r) {
    return { code: SJ_t_(r[0]).toUpperCase(), name: SJ_t_(r[1]), threshold: SJ_t_(r[2]) };
  }).filter(function (s) { return s.code; });
}
function SJ_people_(ss) {
  return SJ_rows_(ss.getSheetByName(SJ.TAB_PEOPLE), 4).map(function (r) {
    return { id: SJ_id_(r[0]), name: SJ_t_(r[1]), slot: { 1: toInt_(r[2]) || 0, 2: toInt_(r[3]) || 0 } };
  }).filter(function (p) { return p.id; });
}
function SJ_enrolls_(ss) {
  return SJ_rows_(ss.getSheetByName(SJ.TAB_ENR), 4).map(function (r) {
    return { subj: SJ_t_(r[0]).toUpperCase(), id: SJ_id_(r[1]), group: SJ_t_(r[2]), name: SJ_t_(r[3]) };
  }).filter(function (e) { return e.subj && e.id && e.group; });
}
function SJ_lectures_(ss) {
  return SJ_rows_(ss.getSheetByName(SJ.TAB_LEC), 3 + SJ.WEEKS).map(function (r) {
    return { subj: SJ_t_(r[0]).toUpperCase(), group: SJ_t_(r[1]), board: toInt_(r[2]) || 0, cells: r.slice(3).map(SJ_t_) };
  }).filter(function (l) { return l.subj && l.group; });
}


/* ---------------- boards + slots (pure) ---------------- */

/**
 * enrolls [{subj,id,group}], lecs [{subj,group,board,cells}], people [{id,name,slot:{1,2}}], order = subject codes
 * -> {lecs (sorted, new groups added with a board), need:{1:[ids],2:[ids]}, overflow:{1:[ids],2:[ids]}}  (people slots filled in place)
 */
function SJ_plan_(enrolls, lecs, people, order) {
  var key = function (s, g) { return s + '|' + SJ_gk_(g); };
  var byKey = {}, groupBoard = {};
  lecs.forEach(function (l) { byKey[key(l.subj, l.group)] = l; if (l.board && !groupBoard[SJ_gk_(l.group)]) groupBoard[SJ_gk_(l.group)] = l.board; });
  var members = {};
  enrolls.forEach(function (e) { (members[key(e.subj, e.group)] = members[key(e.subj, e.group)] || { subj: e.subj, group: e.group, ids: [] }).ids.push(e.id); });

  var need = { 1: {}, 2: {} };
  var mark = function (l) { (members[key(l.subj, l.group)] || { ids: [] }).ids.forEach(function (id) { need[l.board][id] = true; }); };
  lecs.forEach(function (l) { if (l.board !== 1 && l.board !== 2) l.board = 0; if (l.board) mark(l); });

  var pos = function (s) { var i = order.indexOf(s); return i < 0 ? 999 : i; };
  var fresh = Object.keys(members).filter(function (k) { return !byKey[k] || !byKey[k].board; }).map(function (k) { return members[k]; })
    .sort(function (a, b) { return (pos(a.subj) - pos(b.subj)) || SJ_cmp_(a.group, b.group); });
  // A new group: the board its name already has in another subject; else the board where most of its students
  // already have a slot (fewer fingers to take twice); else (nobody has a slot yet, e.g. the first list) fill
  // board 1 with whole groups up to HALF of everybody, the rest on board 2 - each board keeps room for repeaters
  // and for students whose groups differ between subjects. Never above 999 when the other board has room.
  var n = function (b) { return Object.keys(need[b]).length; };
  var nobody = {}; fresh.forEach(function (m) { m.ids.forEach(function (id) { if (!need[1][id] && !need[2][id]) nobody[id] = true; }); });
  var target1 = Math.ceil((n(1) + n(2) + Object.keys(nobody).length) / 2);
  fresh.forEach(function (m) {
    var b = groupBoard[SJ_gk_(m.group)];
    if (!b) {
      var c1 = m.ids.filter(function (id) { return need[1][id]; }).length, c2 = m.ids.filter(function (id) { return need[2][id]; }).length;
      var add1 = m.ids.length - c1, add2 = m.ids.length - c2;
      if (c1 !== c2) b = c1 > c2 ? 1 : 2;
      else b = (n(1) + add1 <= target1) ? 1 : 2;
      if (b === 1 && n(1) + add1 > M8.MAX_STUDENTS && n(2) + add2 <= M8.MAX_STUDENTS) b = 2;
      if (b === 2 && n(2) + add2 > M8.MAX_STUDENTS && n(1) + add1 <= M8.MAX_STUDENTS) b = 1;
      groupBoard[SJ_gk_(m.group)] = b;
    }
    var l = byKey[key(m.subj, m.group)];
    if (!l) { l = { subj: m.subj, group: m.group, board: b, cells: [] }; lecs.push(l); byKey[key(m.subj, m.group)] = l; }
    else l.board = b;
    mark(l);
  });
  lecs.sort(function (a, b) { return (pos(a.subj) - pos(b.subj)) || SJ_cmp_(a.group, b.group); });

  var byId = {}; people.forEach(function (p) { byId[p.id] = p; });
  var overflow = { 1: [], 2: [] }, out = { 1: [], 2: [] };
  [1, 2].forEach(function (b) {
    var used = {}; people.forEach(function (p) { if (p.slot[b]) used[p.slot[b]] = true; });
    var next = 1;
    people.forEach(function (p) {                                       // People order = the order they were imported
      if (!need[b][p.id]) return;
      out[b].push(p.id);
      if (p.slot[b]) return;
      while (next <= M8.MAX_STUDENTS && used[next]) next++;
      if (next > M8.MAX_STUDENTS) { overflow[b].push(p.id); return; }
      p.slot[b] = next; used[next] = true;
    });
  });
  return { lecs: lecs, need: out, overflow: overflow };
}


/* ---------------- set up ---------------- */

function SJ_setup() {
  var msg = SJ_setup_(getSs_());
  try { SpreadsheetApp.getUi().alert('All subjects', msg, SpreadsheetApp.getUi().ButtonSet.OK); } catch (e) { console.log(msg); }
  return msg;
}

function SJ_setup_(ss) {
  getSheet_(ss, M8.SHEET_SESSIONLOG, SESSIONLOG_HEADERS);
  SJ_tab_(ss, SJ.TAB_SUBJ, ['Code', 'Name', 'Threshold', 'Students', 'Groups']);
  SJ_tab_(ss, SJ.TAB_PEOPLE, ['StudentID', 'FullName', 'Slot B1', 'Slot B2', 'Subjects']);
  SJ_tab_(ss, SJ.TAB_ENR, ['Subject', 'StudentID', 'Group', 'FullName']);
  var lec = SJ_tab_(ss, SJ.TAB_LEC, ['Subject', 'Group', 'Board'].concat(SJ_weeks_()).concat(['Students']));
  SJ_try_(function () { lec.setFrozenColumns(3); });
  SJ_tab_(ss, SJ.TAB_SCANS, SJ.SCAN_HEADERS);
  SJ_tab_(ss, SJ.TAB_VIEW, ['Subject', '', 'Group', '', 'Week', 'W1', 'Status', '']);
  SJ_try_(function () { lec.getRange(1, 4 + SJ.WEEKS + 1).setValue('Lecture starts: pick Ready (row = subject + group, column = week). Ends: pick Closed. Board = the board in that room (1 or 2).'); });
  var n = SJ_subjects_(ss).length;
  return 'All subjects is on (' + n + ' subject(s)). Import each subject\'s list with "Import class list" and choose its subject.';
}


/* ---------------- import (called by Import.gs M10_importCore_) ---------------- */

function SJ_dialogInfo() {                     // for ImportDialog.html: subject codes + names only
  var ss = getSs_();
  return { on: SJ_on_(ss), subjects: SJ_on_(ss) ? SJ_subjects_(ss).map(function (s) { return { code: s.code, name: s.name }; }) : [] };
}

function SJ_import_(ss, rows, opts) {
  opts = opts || {};
  var code = SJ_t_(opts.subject).toUpperCase().replace(/[^A-Z0-9]/g, '');
  var name = SJ_t_(opts.subjectName);
  if (!code && name) code = SJ_codeFor_(name);
  if (!code) return { ok: false, error: 'Choose the subject of this list first (e.g. Math 3 = MATH3).' };
  if (code.length > 8) return { ok: false, error: 'The subject code is at most 8 letters / digits (e.g. MATH3, CA, AI).' };
  if (!rows || !rows.length) return { ok: false, error: 'The file is empty.' };
  var mode = opts.mode === 'replace' ? 'replace' : 'merge';

  // 1) the file (same reader as the one-subject import)
  var cols = M10_findColumns_(rows), noHeader = false;
  if (!cols) {
    if (M10_importId_(rows[0][0]) !== null) { cols = { id: 0, name: 1, group: 2, headerRow: -1 }; noHeader = true; }
    else return { ok: false, error: 'Could not find the ID and Name columns. Give the first row headers such as StudentID, FullName, GroupName.' };
  }
  var onlyList = (Array.isArray(opts.onlyGroups) ? opts.onlyGroups : String(opts.onlyGroups || '').split(/[,;\s]+/))
                   .map(function (g) { return M10_groupKey_(M10_importGroup_(g)); }).filter(function (g) { return g; });
  var weekCols = M10_findWeeks_(rows, cols.headerRow);
  var canon = function (g) { var k = M10_groupKey_(g); return /^[a-z]{1,3}\d{1,2}$/.test(k) ? k.toUpperCase() : g; };
  var parsed = M10_parseFile_(rows, cols, weekCols, onlyList, canon, 'ALL', M8.MAX_STUDENTS);
  if (parsed.error) return { ok: false, error: parsed.error };
  var file = parsed.file, problems = parsed.problems.slice();

  // 2) the sheet as it is
  var on = SJ_on_(ss);
  var subjects = on ? SJ_subjects_(ss) : [], enrolls = on ? SJ_enrolls_(ss) : [], people = on ? SJ_people_(ss) : [];
  var lecs = on ? SJ_lectures_(ss) : [];
  var isNew = !subjects.some(function (s) { return s.code === code; });
  if (isNew) subjects.push({ code: code, name: name || code, threshold: SJ.DEFAULT_THRESHOLD });
  else if (name) subjects.forEach(function (s) { if (s.code === code) s.name = name; });
  var order = subjects.map(function (s) { return s.code; });

  var mine = {}, others = [];
  enrolls.forEach(function (e) { if (e.subj === code) mine[e.id] = e; else others.push(e); });
  var inFile = {}, added = [], updated = [], unchanged = 0, removed = [], kept = [];
  var next = [];
  file.forEach(function (f) {
    var id = String(f.id); inFile[id] = true;
    var o = mine[id];
    if (!o) added.push(f.name);
    else if (SJ_gk_(o.group) !== SJ_gk_(f.group) || o.name !== f.name) updated.push(f.name);
    else unchanged++;
    next.push({ subj: code, id: id, group: f.group, name: f.name });
  });
  Object.keys(mine).forEach(function (id) {
    if (inFile[id]) return;
    if (mode === 'replace') {
      if (SJ_hasScans_(ss, code, id)) { kept.push(mine[id].name + ' (has scans)'); next.push(mine[id]); }
      else removed.push(mine[id].name);
    } else next.push(mine[id]);                                       // merge: students not in the file stay
  });

  // people: one row per ID, the newest full name
  var byId = {}; people.forEach(function (p) { byId[p.id] = p; });
  var newPeople = 0;
  next.forEach(function (e) {
    if (!byId[e.id]) { byId[e.id] = { id: e.id, name: e.name, slot: { 1: 0, 2: 0 } }; people.push(byId[e.id]); newPeople++; }
    else if (inFile[e.id]) byId[e.id].name = e.name;
  });

  // boards + slots
  var allEnrolls = others.concat(next);
  var plan = SJ_plan_(allEnrolls, lecs, people, order);
  ['1', '2'].forEach(function (b) {
    var o = plan.overflow[b];
    if (o.length) problems.push(o.length + ' student(s) have no place on board ' + b + ' (999 full) - change the Board of some groups in Lectures, then "All subjects: update boards"');
  });
  if (parsed.shortened) problems.push(parsed.shortened + ' long name(s): the sheet keeps the full name, the board shows the first ' + M8.NAME_MAX + ' bytes');

  var groupsList = Object.keys(parsed.groupsFound).sort(SJ_cmp_);
  var boardOf = {}; plan.lecs.forEach(function (l) { if (l.subj === code) boardOf[SJ_gk_(l.group)] = l.board; });
  var res = {
    ok: true, dryRun: !!opts.dryRun, mode: mode, subject: code, subjectName: name || code, newSubject: isNew,
    columns: M10_colText_(rows, cols, noHeader), groupsFound: parsed.groupsFound, groupsList: groupsList,
    fileStudents: file.length, otherGroup: parsed.otherGroup, weeksFound: weekCols ? Object.keys(weekCols).length : 0,
    added: added, updated: updated, unchanged: unchanged, removed: removed, kept: kept, problems: problems,
    total: next.length, people: people.length, newPeople: newPeople,
    boards: { 1: plan.need[1].length, 2: plan.need[2].length }, noRoomGroups: [],
    previewHeader: ['Row', 'StudentID', 'FullName', 'Group', 'Board', 'Slot'],
    preview: file.slice(0, 25).map(function (f) {
      var b = boardOf[SJ_gk_(f.group)] || ''; var p = byId[String(f.id)];
      return [f.line, String(f.id), f.name, f.group, b, b && p ? (p.slot[b] || '') : ''];
    })
  };
  if (opts.dryRun) return res;

  // 3) write
  var lock = (typeof LockService !== 'undefined') ? LockService.getScriptLock() : null;
  if (lock && !lock.tryLock(15000)) return { ok: false, error: 'The sheet is busy, try again in a moment.' };
  try {
    SJ_setup_(ss);
    SJ_save_(ss, subjects, allEnrolls, people, plan.lecs);
    if (weekCols) {
      SJ_saveWeeks_(ss, code, file.map(function (f) { return { id: String(f.id), group: f.group, weeks: f.weeks }; }));
      res.importedMarks = file.length;
    }
  } finally {
    if (lock) lock.releaseLock();
  }
  try { res.built = SJ_build_(ss, code); } catch (e) { res.problems.push('Attendance tab not rebuilt: ' + e); }
  try { deviceLog_('Sheet', 'IMPORT', code + ': ' + added.length + ' added, ' + updated.length + ' updated, ' + removed.length + ' removed'); } catch (e) {}
  return res;
}

function SJ_hasScans_(ss, subj, id) {
  var rows = SJ_rows_(ss.getSheetByName(SJ.TAB_SCANS), 6);
  return rows.some(function (r) { var p = SJ_parse_(r[1]); return p && p.subj === subj && SJ_id_(r[5]) === id; });
}

// Subjects, Enrollments, People, Lectures written back together
function SJ_save_(ss, subjects, enrolls, people, lecs) {
  var count = {}, groups = {}, subjOf = {};
  enrolls.forEach(function (e) {
    count[e.subj] = (count[e.subj] || 0) + 1;
    (groups[e.subj] = groups[e.subj] || {})[SJ_gk_(e.group)] = true;
    (subjOf[e.id] = subjOf[e.id] || []).indexOf(e.subj) < 0 && subjOf[e.id].push(e.subj);
  });
  var order = subjects.map(function (s) { return s.code; });
  SJ_write_(ss.getSheetByName(SJ.TAB_SUBJ), subjects.map(function (s) {
    return [s.code, s.name, s.threshold, count[s.code] || 0, Object.keys(groups[s.code] || {}).length];
  }), 5);
  var enrSorted = enrolls.slice().sort(function (a, b) { return order.indexOf(a.subj) - order.indexOf(b.subj); });   // stable: file order kept
  SJ_write_(ss.getSheetByName(SJ.TAB_ENR), enrSorted.map(function (e) { return [e.subj, e.id, e.group, e.name]; }), 4, [2]);
  SJ_write_(ss.getSheetByName(SJ.TAB_PEOPLE), people.map(function (p) {
    return [p.id, p.name, p.slot[1] || '', p.slot[2] || '', (subjOf[p.id] || []).join(' ')];
  }), 5, [1]);
  var members = {};
  enrolls.forEach(function (e) { var k = e.subj + '|' + SJ_gk_(e.group); members[k] = (members[k] || 0) + 1; });
  var lec = ss.getSheetByName(SJ.TAB_LEC);
  var body = lecs.map(function (l) {
    var r = [l.subj, l.group, l.board || ''];
    for (var w = 0; w < SJ.WEEKS; w++) r.push(l.cells[w] || '');
    r.push(members[l.subj + '|' + SJ_gk_(l.group)] || 0);
    return r;
  });
  SJ_write_(lec, body, 4 + SJ.WEEKS);
  if (body.length) {
    lec.getRange(2, SJ.LEC_W0, body.length, SJ.WEEKS)
       .setDataValidation(SpreadsheetApp.newDataValidation().requireValueInList([M8.READY, M8.CLOSED], true).setAllowInvalid(false).build());
    lec.getRange(2, 3, body.length, 1)
       .setDataValidation(SpreadsheetApp.newDataValidation().requireValueInList(['1', '2'], true).setAllowInvalid(false).build());
    SJ_try_(function () {
      var rng = lec.getRange(2, SJ.LEC_W0, body.length, SJ.WEEKS);
      lec.setConditionalFormatRules([
        SpreadsheetApp.newConditionalFormatRule().whenTextEqualTo(M8.READY).setBackground('#b7e1cd').setRanges([rng]).build(),
        SpreadsheetApp.newConditionalFormatRule().whenTextEqualTo(M8.CLOSED).setBackground('#e0e0e0').setRanges([rng]).build()]);
    });
  }
}

function SJ_saveWeeks_(ss, subj, list) {
  var sh = SJ_tab_(ss, SJ.TAB_WEEKS, ['Subject', 'StudentID', 'Group'].concat(SJ_weeks_()));
  var rows = SJ_rows_(sh, 3 + SJ.WEEKS), at = {};
  rows.forEach(function (r, i) { at[SJ_t_(r[0]).toUpperCase() + '|' + SJ_id_(r[1])] = i; });
  list.forEach(function (x) {
    var row = [subj, x.id, x.group].concat(x.weeks);
    var k = subj + '|' + x.id;
    if (at[k] !== undefined) rows[at[k]] = row; else { at[k] = rows.length; rows.push(row); }
  });
  SJ_write_(sh, rows, 3 + SJ.WEEKS, [2]);
}

/** Menu: after changing a Board cell in Lectures (gives the people of those groups a slot on that board). */
function SJ_updateBoards() {
  var ss = getSs_(), msg = SJ_updateBoards_(ss);
  try { SpreadsheetApp.getUi().alert('Boards', msg, SpreadsheetApp.getUi().ButtonSet.OK); } catch (e) { console.log(msg); }
  return msg;
}
function SJ_updateBoards_(ss) {
  var subjects = SJ_subjects_(ss), enrolls = SJ_enrolls_(ss), people = SJ_people_(ss), lecs = SJ_lectures_(ss);
  var plan = SJ_plan_(enrolls, lecs, people, subjects.map(function (s) { return s.code; }));
  SJ_save_(ss, subjects, enrolls, people, plan.lecs);
  var t = 'Board 1: ' + plan.need[1].length + ' people, board 2: ' + plan.need[2].length + ' people.';
  [1, 2].forEach(function (b) { if (plan.overflow[b].length) t += ' Board ' + b + ' is full: ' + plan.overflow[b].length + ' without a slot.'; });
  return t + ' The boards pick the change up within 5 min (or WIFI PULL).';
}


/* ---------------- roster for one board (Code.gs pull) ---------------- */

function SJ_roster_(ss, board) {
  var enrolls = SJ_enrolls_(ss), lecs = SJ_lectures_(ss), order = SJ_subjects_(ss).map(function (s) { return s.code; });
  var boardOf = {}; lecs.forEach(function (l) { boardOf[l.subj + '|' + SJ_gk_(l.group)] = l.board; });
  var section = {};                                                   // the group shown on the board: his most frequent group on it
  enrolls.forEach(function (e) {
    if (boardOf[e.subj + '|' + SJ_gk_(e.group)] !== board) return;
    var s = section[e.id] || (section[e.id] = {});
    s[e.group] = (s[e.group] || 0) + 1 - order.indexOf(e.subj) * 1e-3;
  });
  var rows = [];
  SJ_people_(ss).forEach(function (p) {
    if (!p.slot[board]) return;
    var g = Object.keys(section[p.id] || {}).sort(function (a, b) { return section[p.id][b] - section[p.id][a]; })[0] || 'NONE';
    rows.push([p.slot[board], Number(p.id), M10_importGroup_(g) || 'NONE', p.name]);
  });
  return parseStudents_(rows).roster;
}


/* ---------------- scans (Code.gs storeEvents_) ---------------- */

function SJ_storeEvents_(ss, events, now, device) {
  var board = SJ_boardOf_(device);
  if (!board) {
    deviceLog_(device, 'UNKNOWN BOARD', 'DEVICE_ID must end with 01 or 02 (ESP32-01 / ESP32-02)');
    return { ok: false, error: 'unknown board "' + device + '": DEVICE_ID must end with 01 or 02' };
  }
  var sh = SJ_tab_(ss, SJ.TAB_SCANS, SJ.SCAN_HEADERS);
  var last = sh.getLastRow(), from = Math.max(2, last - SJ.TAIL_ROWS + 1);
  var tail = last >= 2 ? sh.getRange(from, 1, last - from + 1, 6).getValues() : [];
  var known = {}, times = {};                                         // board|EventID, lecture|person -> [epochs]
  tail.forEach(function (r) {
    known[SJ_t_(r[2]) + '|' + SJ_t_(r[0])] = true;
    var p = SJ_parse_(r[1]), t = sheetEpoch_(r[4]);
    if (p && t !== null) (times[SJ_canonKey_(r[1]) + '|' + SJ_id_(r[5])] = times[SJ_canonKey_(r[1]) + '|' + SJ_id_(r[5])] || []).push(t);
  });

  var bySlot = {}, groupsOf = {}, people = SJ_people_(ss);
  people.forEach(function (p) { if (p.slot[board]) bySlot[p.slot[board]] = p; });
  SJ_enrolls_(ss).forEach(function (e) { (groupsOf[e.id] = groupsOf[e.id] || {})[e.subj + '|' + SJ_gk_(e.group)] = e.group; });
  var windows = sessionWindows_(ss, now).filter(function (w) { return SJ_parse_(w.code); });
  var ready = [];
  SJ_lectures_(ss).forEach(function (l) { l.cells.forEach(function (st, w) { if (st === M8.READY) ready.push(SJ_code_(l.subj, l.group, w + 1)); }); });

  var closed = {};
  SJ_lectures_(ss).forEach(function (l) { l.cells.forEach(function (st, w) { if (st === M8.CLOSED) closed[SJ_canonKey_(SJ_code_(l.subj, l.group, w + 1))] = true; }); });
  var dirty = {};
  var ack = [], out = [], dups = 0, unassigned = 0;
  var list = events.slice().sort(function (a, b) { return a.epoch - b.epoch; });
  events.forEach(function (ev) { ack.push(ev.id); });
  list.forEach(function (ev) {
    var k = board + '|' + ev.id;
    if (known[k]) { dups++; return; }
    known[k] = true;
    var p = bySlot[ev.slot], code = M8.UNASSIGNED, note = '';
    if (!p) note = 'auto: FingerprintID ' + ev.slot + ' on board ' + board + ' is not in People';
    else {
      code = SJ_pick_(ev.epoch, p.id, groupsOf[p.id] || {}, windows, ready, times, now);
      if (code === M8.UNASSIGNED) note = 'auto: no lecture of this student was Ready at this time - type it in column B (e.g. ' + SJ_example_(groupsOf[p.id]) + ')';
      else {
        (times[SJ_canonKey_(code) + '|' + p.id] = times[SJ_canonKey_(code) + '|' + p.id] || []).push(ev.epoch);
        if (closed[SJ_canonKey_(code)]) dirty[SJ_parse_(code).subj] = true;     // a late check-out: marks redone at the next change
      }
    }
    if (code === M8.UNASSIGNED) unassigned++;
    out.push([ev.id, code, board, ev.slot, toSheetDate_(ev.epoch), p ? p.id : '', p ? p.name : '', note]);
  });

  if (out.length) {
    var start = Math.max(last, 1) + 1;
    SJ_try_(function () { sh.getRange(start, 6, out.length, 1).setNumberFormat('@'); });
    sh.getRange(start, 1, out.length, SJ.SCAN_HEADERS.length).setValues(out);
    SpreadsheetApp.flush();                                           // saved BEFORE the ack
    SJ_try_(function () { sh.getRange(start, 5, out.length, 1).setNumberFormat(M8.DATE_FORMAT); SpreadsheetApp.flush(); });
  }
  if (Object.keys(dirty).length) SJ_try_(function () { SJ_dirty_(Object.keys(dirty)); });
  return { ok: true, ack: ack, stored: out.length, duplicates: dups, unassigned: unassigned };
}

function SJ_example_(groups) { var k = Object.keys(groups || {})[0]; return k ? SJ_code_(k.split('|')[0], groups[k], 1) : 'CA A1-W1'; }
function SJ_canonKey_(code) { var p = SJ_parse_(code); return p ? SJ_code_(p.subj, p.group.toUpperCase(), p.week) : SJ_t_(code); }

// subjects whose Att tab must be rebuilt (scans that arrived after their lecture was Closed): kept in a Script
// Property, rebuilt at the next Ready / Closed / Board change or "update marks now" (a POST must answer fast)
function SJ_dirty_(add) {
  var pr = PropertiesService.getScriptProperties(), cur = String(pr.getProperty('SJ_DIRTY') || '').split(',').filter(function (x) { return x; });
  if (!add) { pr.setProperty('SJ_DIRTY', ''); return cur; }
  add.forEach(function (x) { if (cur.indexOf(x) < 0) cur.push(x); });
  pr.setProperty('SJ_DIRTY', cur.join(','));
  return cur;
}

// which lecture: one of HIS groups; an open check-in wins (back-to-back lectures), then the nearest, then the newer
function SJ_pick_(epoch, id, groups, windows, ready, times, now) {
  var mine = function (code) { var q = SJ_parse_(code); return q && groups[q.subj + '|' + SJ_gk_(q.group)] !== undefined; };
  var best = null, bestScore = null;
  windows.forEach(function (w) {
    if (!mine(w.code)) return;
    var end = (w.end === null) ? w.start + M8.MAX_SESSION_SEC : w.end;
    var dist = epoch < w.start ? w.start - epoch : (epoch > end ? epoch - end : 0);
    if (dist > M8.GRACE_SEC) return;
    var t = (times[SJ_canonKey_(w.code) + '|' + id] || []).filter(function (x) { return x <= epoch; });
    var open = t.length % 2 === 1 ? 0 : 1;                            // 0 = he is checked in to this lecture
    var score = [open, dist, -w.start];
    if (!bestScore || score[0] < bestScore[0] || (score[0] === bestScore[0] && (score[1] < bestScore[1] || (score[1] === bestScore[1] && score[2] < bestScore[2])))) {
      best = w; bestScore = score;
    }
  });
  if (best) { var q = SJ_parse_(best.code); return SJ_code_(q.subj, groups[q.subj + '|' + SJ_gk_(q.group)], q.week); }
  var rn = ready.filter(mine);
  var recorded = windows.some(function (w) { return rn.length === 1 && SJ_canonKey_(w.code) === SJ_canonKey_(rn[0]); });
  if (rn.length === 1 && !recorded && epoch >= now - M8.FALLBACK_SEC && epoch <= now + M8.GRACE_SEC) return rn[0];
  return M8.UNASSIGNED;
}

// Ready set: this lecture's students who scanned up to 15 min before join it (rows the system marked only)
function SJ_adoptEarly_(ss, code, epoch) {
  var p = SJ_parse_(code), sh = ss.getSheetByName(SJ.TAB_SCANS);
  if (!p || !sh || sh.getLastRow() < 2) return 0;
  var members = {};
  SJ_enrolls_(ss).forEach(function (e) { if (e.subj === p.subj && SJ_gk_(e.group) === SJ_gk_(p.group)) members[e.id] = true; });
  var last = sh.getLastRow(), from = Math.max(2, last - SJ.TAIL_ROWS + 1);
  var v = sh.getRange(from, 1, last - from + 1, 8).getValues(), adopted = 0;
  for (var i = 0; i < v.length; i++) {
    if (SJ_t_(v[i][1]) !== M8.UNASSIGNED || String(v[i][7]).indexOf('auto:') !== 0 || !members[SJ_id_(v[i][5])]) continue;
    var t = sheetEpoch_(v[i][4]);
    if (t === null || t < epoch - M8.GRACE_SEC || t > epoch) continue;
    sh.getRange(from + i, 2).setValue(code);
    sh.getRange(from + i, 8).setValue('auto: scanned ' + Math.max(1, Math.round((epoch - t) / 60)) + ' min before Ready - joined ' + code);
    adopted++;
  }
  if (adopted) SpreadsheetApp.flush();
  return adopted;
}

// onEdit (Code.gs): Lectures status / Board, Lecture View choices
function SJ_onEdit_(e) {
  var sh = e.range.getSheet(), name = sh.getName(), ss = getSs_();
  if (name === SJ.TAB_VIEW) { if (e.range.getRow() === 1) SJ_refreshView_(ss); return true; }
  if (name !== SJ.TAB_LEC) return false;
  var now = Math.floor(Date.now() / 1000), closed = {}, boardChanged = false;
  var r0 = e.range.getRow(), c0 = e.range.getColumn();
  for (var r = r0; r < r0 + e.range.getNumRows(); r++) {
    if (r < 2) continue;
    var subj = SJ_t_(sh.getRange(r, 1).getValue()).toUpperCase(), group = SJ_t_(sh.getRange(r, 2).getValue());
    if (!subj || !group) continue;
    for (var c = c0; c < c0 + e.range.getNumColumns(); c++) {
      if (c === 3) { boardChanged = true; continue; }
      if (c < SJ.LEC_W0 || c >= SJ.LEC_W0 + SJ.WEEKS) continue;
      var st = SJ_t_(sh.getRange(r, c).getValue());
      if (st !== M8.READY && st !== M8.CLOSED) continue;
      recordSession_(SJ_code_(subj, group, c - SJ.LEC_W0 + 1), st, now);
      if (st === M8.CLOSED) closed[subj] = true;
    }
  }
  if (boardChanged) SJ_updateBoards_(ss);
  var redo = Object.keys(closed);
  try { SJ_dirty_().forEach(function (s) { if (redo.indexOf(s) < 0) redo.push(s); }); SJ_dirty_(null); } catch (err) {}
  redo.forEach(function (s) { SJ_build_(ss, s); });
  return true;
}


/* ---------------- the calculation ---------------- */

/** All subjects, in the shape of M10_read_ (students' group = "CA H2", fp = StudentID) + thresholds per subject. */
function SJ_read_(ss) {
  var tz = ss.getSpreadsheetTimeZone();
  var subjects = SJ_subjects_(ss), enrolls = SJ_enrolls_(ss), people = SJ_people_(ss);
  var nameOf = {}; people.forEach(function (p) { nameOf[p.id] = p.name; });
  var spell = {}, member = {};
  enrolls.forEach(function (e) {
    var k = e.subj + '|' + SJ_gk_(e.group);
    if (!spell[k]) spell[k] = e.group;
    member[k + '|' + e.id] = true;
  });
  var canon = function (code) { var p = SJ_parse_(code); if (!p) return ''; var g = spell[p.subj + '|' + SJ_gk_(p.group)]; return g ? SJ_code_(p.subj, g, p.week) : ''; };

  var status = {}, log = ss.getSheetByName(M8.SHEET_SESSIONLOG);
  SJ_rows_(log, 4).map(function (r) { return { code: canon(r[1]), st: SJ_t_(r[2]), t: Number(r[3]) }; })
    .filter(function (x) { return x.code && (x.st === M8.READY || x.st === M8.CLOSED); })
    .sort(function (a, b) { return a.t - b.t; }).forEach(function (x) { status[x.code] = x.st; });
  SJ_lectures_(ss).forEach(function (l) {
    l.cells.forEach(function (st, w) { var c = canon(SJ_code_(l.subj, l.group, w + 1)); if (c && (st === M8.READY || st === M8.CLOSED)) status[c] = st; });
  });

  var rows = [], seen = {};
  SJ_rows_(ss.getSheetByName(SJ.TAB_SCANS), 6).forEach(function (r, i) {
    var k = SJ_t_(r[2]) + '|' + SJ_t_(r[0]);
    if (!SJ_t_(r[0]) || seen[k]) return;
    seen[k] = true;
    var code = canon(r[1]), id = SJ_id_(r[5]), at = M9_serial_(r[4], tz);
    if (!code || !status[code] || !id || typeof at !== 'number') return;
    var p = SJ_parse_(code);
    if (!member[p.subj + '|' + SJ_gk_(p.group) + '|' + id]) return;   // not a student of that lecture
    rows.push({ row: i + 2, session: code, fp: id, at: at });
  });
  var by = {}, scans = [];
  rows.forEach(function (r) { (by[r.session + '|' + r.fp] = by[r.session + '|' + r.fp] || []).push(r); });
  Object.keys(by).forEach(function (k) {
    by[k].sort(function (a, b) { return (a.at - b.at) || (a.row - b.row); })
         .forEach(function (r, n) { scans.push({ session: r.session, fp: r.fp, at: r.at, dir: n % 2 === 0 ? 'IN' : 'OUT' }); });
  });

  var order = subjects.map(function (s) { return s.code; });
  var students = enrolls.slice().sort(function (a, b) { return (order.indexOf(a.subj) - order.indexOf(b.subj)) || SJ_cmp_(a.group, b.group); })
    .map(function (e) { var g = spell[e.subj + '|' + SJ_gk_(e.group)]; return { id: e.id, name: nameOf[e.id] || e.name, group: e.subj + ' ' + g, fp: e.id, subj: e.subj, sgroup: g }; });
  var sessions = Object.keys(status).sort(function (a, b) {
    var x = SJ_parse_(a), y = SJ_parse_(b);
    return (order.indexOf(x.subj) - order.indexOf(y.subj)) || SJ_cmp_(x.group, y.group) || (x.week - y.week);
  });
  var se = ss.getSheetByName(M8.SHEET_SETTINGS), def = se ? se.getRange(2, 2).getValue() : '';
  var thr = {}; subjects.forEach(function (s) { thr[s.code] = M9_thresholdOf_(s.threshold) !== null ? s.threshold : def; });
  return { sessions: sessions, status: status, students: students, scans: scans, settingsB2: def, demoH4: '',
           thresholds: thr, subjects: subjects };
}

/** One subject -> {lectures:{code:{...}}, marks:{id:[12]}} (imported = {id:[12]} of that subject) */
function SJ_compute_(d, subj, imported) {
  var list = d.students.filter(function (s) { return s.subj === subj; });
  var byGroup = {}; list.forEach(function (s) { (byGroup[s.group] = byGroup[s.group] || []).push(s); });
  var bySession = {}; d.scans.forEach(function (x) { (bySession[x.session] = bySession[x.session] || []).push(x); });
  var dd = { status: d.status, settingsB2: d.thresholds[subj], demoH4: '' };
  var lectures = {}, marks = {};
  list.forEach(function (s) {
    var imp = (imported && imported[s.id]) || [];
    marks[s.id] = []; for (var w = 0; w < SJ.WEEKS; w++) marks[s.id].push(imp[w] === 0 || imp[w] === 1 ? imp[w] : '');
  });
  d.sessions.forEach(function (code) {
    var p = SJ_parse_(code); if (p.subj !== subj) return;
    var grp = subj + ' ' + p.group, members = byGroup[grp] || [];
    if (!members.length) return;
    var mine = bySession[code] || [];
    var res = M9_computeSession_(mine, members, code, M10_opts_(dd, code, grp));
    var held = mine.length > 0;
    lectures[code] = { group: p.group, week: p.week, status: d.status[code], held: held, average: res.average, required: res.required, threshold: res.threshold, rows: res.rows };
    if (d.status[code] !== M8.CLOSED || !held) return;
    res.rows.forEach(function (r) { marks[r.id][p.week - 1] = r.earned === 'Yes' ? 1 : 0; });
  });
  return { lectures: lectures, marks: marks };
}

function SJ_imported_(ss, subj) {
  var out = {};
  SJ_rows_(ss.getSheetByName(SJ.TAB_WEEKS), 3 + SJ.WEEKS).forEach(function (r) {
    if (SJ_t_(r[0]).toUpperCase() !== subj) return;
    out[SJ_id_(r[1])] = r.slice(3).map(function (v) { return v === 1 || v === '1' ? 1 : (v === 0 || v === '0' ? 0 : ''); });
  });
  return out;
}

/** Rebuilds "Att <Code>" (one subject, or all) + Lecture View. */
function SJ_build_(ssOpt, subjOpt) {
  var ss = ssOpt || getSs_(), d = SJ_read_(ss);
  var list = subjOpt ? [String(subjOpt).toUpperCase()] : d.subjects.map(function (s) { return s.code; });
  var txt = [];
  list.forEach(function (subj) {
    var res = SJ_compute_(d, subj, SJ_imported_(ss, subj));
    var head1 = ['Group', 'Name', 'ID', 'Attendance Section'], head2 = ['', '', ''];
    for (var i = 1; i < SJ.WEEKS; i++) head1.push('');
    var rows = [head1, head2.concat(SJ_weeks_())];
    var studs = d.students.filter(function (s) { return s.subj === subj; });
    var groups = []; studs.forEach(function (s) { if (groups.indexOf(s.sgroup) < 0) groups.push(s.sgroup); });
    groups.sort(SJ_cmp_).forEach(function (g) {
      var sep = [g, '', '']; for (var w = 0; w < SJ.WEEKS; w++) sep.push('');
      rows.push(sep);
      studs.filter(function (s) { return s.sgroup === g; }).forEach(function (s) { rows.push([g, s.name, s.id].concat(res.marks[s.id])); });
    });
    var sh = ss.getSheetByName(SJ.ATT_PREFIX + subj) || ss.insertSheet(SJ.ATT_PREFIX + subj);
    sh.clearContents();
    SJ_try_(function () { sh.getRange(1, 1, Math.max(sh.getMaxRows(), rows.length), 3 + SJ.WEEKS).clearFormat(); });
    SJ_try_(function () { sh.getRange(1, 3, rows.length, 1).setNumberFormat('@'); });
    sh.getRange(1, 1, rows.length, 3 + SJ.WEEKS).setValues(rows);
    SJ_try_(function () { sh.getRange(1, 4, 1, SJ.WEEKS).merge(); });
    SJ_try_(function () { sh.getRange(1, 5 + SJ.WEEKS).setValue('Updated ' + localText_(Math.floor(Date.now() / 1000)).slice(0, 16)); });
    SJ_try_(function () { SJ_styleAtt_(sh, rows); });
    SJ_try_(function () { sh.setFrozenRows(2); });
    txt.push(SJ.ATT_PREFIX + subj + ': ' + studs.length + ' students');
  });
  SJ_try_(function () { SJ_refreshView_(ss, d); });
  return txt.join(', ');
}

// the TA's look: green header and group rows, wide name column, narrow week columns, borders
function SJ_styleAtt_(sh, rows) {
  var n = rows.length, nc = 3 + SJ.WEEKS;
  sh.setColumnWidth(1, 70); sh.setColumnWidth(2, 330); sh.setColumnWidth(3, 100);
  for (var c = 4; c <= nc; c++) sh.setColumnWidth(c, 42);
  var all = sh.getRange(1, 1, n, nc);
  all.setFontFamily('Calibri').setFontSize(11).setVerticalAlignment('middle')
     .setBorder(true, true, true, true, true, true, '#000000', SpreadsheetApp.BorderStyle.SOLID);
  sh.getRange(1, 1, n, 1).setHorizontalAlignment('center');
  sh.getRange(1, 3, n, nc - 2).setHorizontalAlignment('center');
  sh.getRange(1, 1, 2, nc).setBackground('#a9d08e').setFontWeight('bold').setHorizontalAlignment('center');
  var seps = [];
  for (var r = 3; r <= n; r++) if (rows[r - 1][1] === '' && rows[r - 1][2] === '') seps.push('A' + r + ':' + String.fromCharCode(64 + nc) + r);
  if (seps.length) sh.getRangeList(seps).setBackground('#a9d08e').setFontWeight('bold');
  sh.setFrozenColumns(3);
}

function SJ_updateMarks() {
  try { SJ_dirty_(null); } catch (e) {}
  var msg = SJ_build_(getSs_());
  try { SpreadsheetApp.getActiveSpreadsheet().toast(msg, 'All subjects', 8); } catch (e) { console.log(msg); }
  return msg;
}

function SJ_refreshView() { SJ_refreshView_(getSs_()); return 'Lecture View updated'; }

function SJ_refreshView_(ss, d) {
  var sh = ss.getSheetByName(SJ.TAB_VIEW);
  if (!sh) return;
  d = d || SJ_read_(ss);
  if (!d.subjects.length) return;
  var subj = SJ_t_(sh.getRange(1, 2).getValue()).toUpperCase() || d.subjects[0].code;
  var sg = d.students.filter(function (s) { return s.subj === subj; });
  var groups = []; d.students.forEach(function (s) { if (groups.indexOf(s.sgroup) < 0) groups.push(s.sgroup); });
  groups.sort(SJ_cmp_);
  var group = SJ_t_(sh.getRange(1, 4).getValue()) || (sg[0] ? sg[0].sgroup : '');
  var week = Number(SJ_t_(sh.getRange(1, 6).getValue()).toUpperCase().replace(/^W/, '')) || 1;
  sh.getRange(1, 1, 1, 8).setValues([['Subject', subj, 'Group', group, 'Week', 'W' + week, 'Status', '']]);
  SJ_try_(function () {
    sh.getRange(1, 2).setDataValidation(SpreadsheetApp.newDataValidation().requireValueInList(d.subjects.map(function (s) { return s.code; }), true).build());
    sh.getRange(1, 4).setDataValidation(SpreadsheetApp.newDataValidation().requireValueInList(groups.slice(0, 500), true).build());
    sh.getRange(1, 6).setDataValidation(SpreadsheetApp.newDataValidation().requireValueInList(SJ_weeks_(), true).build());
  });
  var res = SJ_compute_(d, subj, SJ_imported_(ss, subj));
  var members = sg.filter(function (s) { return SJ_gk_(s.sgroup) === SJ_gk_(group); });
  var code = members.length ? SJ_code_(subj, members[0].sgroup, week) : SJ_code_(subj, group, week);
  var lec = res.lectures[code];
  var last = Math.max(sh.getLastRow(), 5);
  sh.getRange(2, 1, last - 1, 7 + SJ.WEEKS).clearContent();
  sh.getRange(1, 8).setValue(!lec || !lec.status ? 'not started' : (lec.status === M8.READY ? 'Ready (running)' : (lec.held ? 'Closed' : 'Closed (no scans)')));
  var cnt = function (f) { return lec ? lec.rows.filter(f).length : 0; };
  sh.getRange(2, 1, 1, 10).setValues([['Threshold', lec && lec.threshold !== null ? Math.round(lec.threshold * 100) + '%' : '',
    'Average (min)', lec && lec.average !== null ? M9_round_(lec.average, 2) : '', 'Required (min)', lec && lec.required !== null ? lec.required : '',
    'Checked in', cnt(function (r) { return r.checkIn === 'Yes'; }), 'Completed', cnt(function (r) { return r.checkOut === 'Yes'; })]]);
  var tOf = {};
  d.scans.forEach(function (x) {
    if (x.session !== code) return;
    var t = tOf[x.fp] || (tOf[x.fp] = { i: null, o: null });
    if (x.dir === 'IN' && (t.i === null || x.at < t.i)) t.i = x.at;
    if (x.dir === 'OUT' && (t.o === null || x.at > t.o)) t.o = x.at;
  });
  var hhmm = function (v) { if (v === null || v === undefined) return ''; var m = Math.round((v - Math.floor(v)) * 1440); return pad2_(Math.floor(m / 60) % 24) + ':' + pad2_(m % 60); };
  var rows = [['StudentID', 'Name', 'Check-in', 'Check-out', 'Minutes', 'Mark W' + week, ''].concat(SJ_weeks_())];
  members.forEach(function (s, i) {
    var r = lec ? lec.rows[i] : null, t = tOf[s.id] || {};
    rows.push([s.id, s.name, hhmm(t.i), hhmm(t.o), r && r.checkIn === 'Yes' ? M9_round_(r.minutes, 2) : '', res.marks[s.id][week - 1], ''].concat(res.marks[s.id]));
  });
  SJ_try_(function () { sh.getRange(4, 1, rows.length, 1).setNumberFormat('@'); });
  sh.getRange(4, 1, rows.length, rows[0].length).setValues(rows);
}
