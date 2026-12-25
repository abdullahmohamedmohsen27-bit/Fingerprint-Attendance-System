/* ======================================================
 * M10  IMPORT  -  load a whole class list (Excel / CSV) into Students at once
 * ======================================================
 * Menu "M8 Attendance":
 *   Import class list (Excel / CSV)...   -> upload dialog (ImportDialog.html): preview, then import
 *   Import from the "Import" tab         -> paste the Excel into a tab named Import, then run this
 *
 * Rules (so the board and every formula keep working):
 *   - Columns are found by their header: StudentID / ID / Student ID / College ID / الرقم ...,
 *     FullName / Name / Student Name / الاسم ..., optional GroupName / Group / Section / المجموعة ...,
 *     optional FingerprintID / Slot. "First Name" + "Last Name" are joined. No header row: A = ID, B = Name, C = Group.
 *   - A student already in Students (same StudentID) keeps HIS ROW and HIS FingerprintID, so Session View,
 *     Weekly Marks and the fingerprint on the board stay with him. Only name / group are updated.
 *   - New students go into empty rows with the lowest free FingerprintID (1..999 = the board's slots; v4: 1..20).
 *   - "Replace" mode removes students that are not in the file, but NEVER one who already has scans
 *     in ScanLog or marks in Weekly Marks (he is kept and listed).
 *   - Values are cleaned to the board's rules: ID 1..999999999, name max 31 bytes (no comma / quote),
 *     group letters / digits / - / _ (max 15). The sheet holds 20 students (rows 2..21).
 *   - Weekly Marks names (A:C) are rewritten from Students row by row; marks (D:H) are never moved.
 * After an import the board picks the list up within 5 minutes (or type WIFI PULL), then ENROLL ALL.
 *
 * v5 (all groups, up to 999 students on one board):
 *   - Students holds up to 999 rows (FingerprintID 1..999). FULL names stay in the sheet; only the board
 *     gets them shortened to 31 bytes (Code.gs parseStudents_), so the TA's file is never changed.
 *   - The TA's layout works as it is: two header rows (Group | Name | ID | Attendance Section / W1..W12),
 *     a group row before each group (no ID, no name: skipped quietly), rows with no group or with a
 *     sentence instead of a group ("need revised his id") are skipped and listed, a repeated ID once.
 *   - Weeks W1..W12 found in the file are saved in Imported_Marks: the Attendance Section keeps them
 *     for the weeks the system did not run (Weekly.gs).
 *   - More students than free slots: whole groups that do not fit are left out (listed), never half a group.
 *   - opts.onlyGroups: ['A1','B2'] or "A1, B2" - import these groups only (old opts.onlyGroup still works).
 *   - Weekly Marks (H2, 20 rows) is still kept in step for rows 2..21 only.
 * ====================================================== */

var IMP = {
  TAB_IMPORT:   'Import',
  TAB_MARKS:    'Weekly Marks',
  FIRST_ROW:    2,                 // Students rows 2..21
  MARKS_FIRST:  4,                 // Weekly Marks rows 4..23 (row 3 = header)
  MARKS_COLS:   5,                 // Week 1..5 = D:H
  MARKS_ROWS:   20,                // Weekly Marks follows Students rows 2..21 only (the H2 sheet)
  HEADERS: {
    id:    ['studentid', 'id', 'collegeid', 'universityid', 'studentno', 'studentnumber', 'code', 'studentcode', 'regno',
            'registrationnumber', 'الرقم', 'رقمالطالب', 'الرقمالجامعي', 'الكود', 'كود', 'كودالطالب', 'رقمالقيد'],
    name:  ['fullname', 'name', 'studentname', 'studentfullname', 'الاسم', 'اسمالطالب', 'الاسمبالكامل', 'الاسمالكامل'],
    first: ['firstname', 'givenname', 'الاسمالاول'],
    last:  ['lastname', 'surname', 'familyname', 'اسمالعائلة', 'اللقب'],
    group: ['groupname', 'group', 'section', 'class', 'grp', 'المجموعة', 'السكشن', 'الفصل', 'الشعبة'],
    slot:  ['fingerprintid', 'slot', 'fpid', 'fingerprint', 'fingerprintslot']
  }
};


/* ---------------- menu entry points ---------------- */

function M10_openImportDialog() {
  var html = HtmlService.createHtmlOutputFromFile('ImportDialog').setWidth(640).setHeight(560);
  SpreadsheetApp.getUi().showModalDialog(html, 'Import class list');
}

function M10_importFromTab() {
  var ss = getSs_(), ui = SpreadsheetApp.getUi();
  var sh = ss.getSheetByName(IMP.TAB_IMPORT);
  if (!sh || sh.getLastRow() < 1) {
    ui.alert('Import', 'Make a tab named "Import", paste the whole Excel sheet into it (with its header row), then run this again.', ui.ButtonSet.OK);
    return;
  }
  var rows = sh.getRange(1, 1, sh.getLastRow(), Math.max(1, sh.getLastColumn())).getValues();
  var prev = M10_importCore_(ss, rows, { mode: 'merge', dryRun: true });
  if (!prev.ok) { ui.alert('Import', prev.error, ui.ButtonSet.OK); return; }
  var go = ui.alert('Import ' + prev.fileStudents + ' student(s)?', M10_importText_(prev) + '\n\nImport now?', ui.ButtonSet.YES_NO);
  if (go !== ui.Button.YES) return;
  var res = M10_importCore_(ss, rows, { mode: 'merge', dryRun: false });
  ui.alert('Import', res.ok ? M10_importText_(res) + '\n\nOn the board: type WIFI PULL, then ENROLL ALL.' : res.error, ui.ButtonSet.OK);
}

/** Called by ImportDialog.html. rows = array of arrays (strings / numbers), opts = {mode, dryRun, onlyGroup} */
function M10_importStudents(rows, opts) {
  try {
    return M10_importCore_(getSs_(), rows, opts || {});
  } catch (err) {
    return { ok: false, error: 'Import failed: ' + (err && err.message ? err.message : err) };
  }
}


/* ---------------- core ---------------- */

function M10_importKey_(v) {
  return String(v === null || v === undefined ? '' : v).toLowerCase().replace(/[\s_.\-:/#()]+/g, '');
}

function M10_findColumns_(rows) {
  var H = IMP.HEADERS;
  for (var r = 0; r < Math.min(rows.length, 10); r++) {
    var found = {};
    for (var c = 0; c < rows[r].length; c++) {
      var k = M10_importKey_(rows[r][c]);
      if (!k) continue;
      for (var what in H) {
        if (found[what] === undefined && H[what].indexOf(k) >= 0) found[what] = c;
      }
    }
    if (found.id !== undefined && (found.name !== undefined || found.first !== undefined)) {
      found.headerRow = r;
      return found;
    }
  }
  return null;
}

// a cell -> student ID number, or null
function M10_importId_(v) {
  if (typeof v === 'number') return (isFinite(v) && v === Math.floor(v)) ? v : null;
  var s = String(v === null || v === undefined ? '' : v).replace(/[\s\u00a0]/g, '');
  s = s.replace(/[\u0660-\u0669]/g, function (d) { return String(d.charCodeAt(0) - 0x0660); });   // Arabic digits
  if (/^\d+\.0+$/.test(s)) s = s.replace(/\.0+$/, '');
  return /^\d{1,9}$/.test(s) ? Number(s) : null;
}

// v5: a group cell that is a sentence ("need revised his id") is not a group
function M10_isGroupText_(v) {
  var s = String(v === null || v === undefined ? '' : v).trim();
  if (!s) return false;
  var words = s.replace(/^(group|grp|section|sec|المجموعة|مجموعة|سكشن)\s*/i, '').split(/\s+/).filter(function (w) { return w; });
  return words.length >= 1 && words.length <= 2 && s.length <= 20;
}

// group -> the board's rule: letters, digits, - and _ only, max 15
function M10_importGroup_(v) {
  var s = String(v === null || v === undefined ? '' : v).trim().replace(/\s+/g, '-').replace(/[^A-Za-z0-9_\-]/g, '');
  return s.slice(0, M8.GROUP_MAX);
}

// "Group H2", "group-h2", "h 2", "H2" -> the same key, so they all become the sheet's own "H2"
function M10_groupKey_(g) {
  return String(g || '').toLowerCase().replace(/group|grp|section|sec|المجموعة|مجموعة|سكشن/g, '').replace(/[\s_\-.]+/g, '');
}

// v5: read ScanLog, Scans and Weekly Marks ONCE (999 students), then answer per student
function M10_recordsCtx_(ss) {
  var ctx = { fp: {}, marksRow: {} };
  var addScans = function (sh, lastMax) {
    if (!sh) return;
    var last = Math.min(Math.max(sh.getLastRow(), 1), lastMax);
    if (last < 2) return;
    sh.getRange(2, 1, last - 1, 3).getValues().forEach(function (r) {
      if (String(r[0]).trim() !== '') ctx.fp[Number(r[2])] = true;
    });
  };
  addScans(ss.getSheetByName(M8.SHEET_SCAN), M8.SCAN_LAST_ROW || 501);
  addScans(ss.getSheetByName('Scans'), 1e7);
  var wm = ss.getSheetByName(IMP.TAB_MARKS);
  if (wm) wm.getRange(IMP.MARKS_FIRST, 4, IMP.MARKS_ROWS, IMP.MARKS_COLS).getValues().forEach(function (m, i) {
    if (m.some(function (x) { return String(x).trim() !== ''; })) ctx.marksRow[i] = true;
  });
  return ctx;
}

function M10_hasRecords_(ss, row, ctx) {
  // scans (ScanLog / Scans) for this FingerprintID, or any mark in his Weekly Marks row
  ctx = ctx || M10_recordsCtx_(ss);
  var why = [];
  if (row.fp && ctx.fp[Number(row.fp)]) why.push('scans');
  if (ctx.marksRow[row.index]) why.push('marks');
  return why;
}

// v5: the TA's week columns (W1..W12 / Week 1 ..) in the first rows of the file -> {week: column}
function M10_findWeeks_(rows, upto) {
  var weeks = {}, n = 0;
  for (var r = 0; r <= Math.min(upto + 1, rows.length - 1, 5); r++) {
    (rows[r] || []).forEach(function (v, c) {
      var m = String(v === null || v === undefined ? '' : v).trim().match(/^(?:w|week)\s*(\d{1,2})$/i);
      if (m && +m[1] >= 1 && +m[1] <= 12 && weeks[+m[1]] === undefined) { weeks[+m[1]] = c; n++; }
    });
  }
  return n ? weeks : null;
}

function M10_markOf_(v) {
  if (v === 1 || v === '1' || v === '1.0') return 1;
  if (v === 0 || v === '0' || v === '0.0') return 0;
  return '';
}

// rows the Students tab must have for 999 students (a new sheet has 1000)
function M10_ensureRows_(sh, lastRow) {
  try { if (sh.getMaxRows && sh.getMaxRows() < lastRow) sh.insertRowsAfter(sh.getMaxRows(), lastRow - sh.getMaxRows()); } catch (e) {}
}

// v6: reading the file is shared by the one-subject import (below) and the all-subjects import (Subjects.gs)
// -> {file, problems, groupsFound, otherGroup, shortened} or {error}
function M10_parseFile_(rows, cols, weekCols, onlyList, canon, defaultGroup, max) {
  var file = [], problems = [], seen = {}, groupsFound = {}, otherGroup = 0, shortened = 0;
  var blankCell = function (c) { return String(c === null || c === undefined ? '' : c).trim() === ''; };
  for (var r = cols.headerRow + 1; r < rows.length; r++) {
    var row = rows[r] || [];
    if (row.every(blankCell)) continue;
    var line = r + 1;
    var rawName = cols.name !== undefined ? row[cols.name]
                : [row[cols.first], cols.last !== undefined ? row[cols.last] : ''].join(' ');
    if (blankCell(row[cols.id]) && blankCell(rawName)) continue;          // the TA's group row / the W1..W12 row
    var id = M10_importId_(row[cols.id]);
    var name = cleanText_(rawName, 400);                                  // v5: the FULL name stays in the sheet
    var rawGroup = cols.group !== undefined ? row[cols.group] : '';
    var group = cols.group !== undefined ? canon(M10_importGroup_(rawGroup)) : '';
    if (cols.group !== undefined && !M10_isGroupText_(rawGroup)) {
      problems.push('Row ' + line + ': ' + (blankCell(rawGroup) ? 'no group' : 'group "' + String(rawGroup).trim() + '" is not a group name') + ' - skipped');
      continue;
    }
    if (!group) group = defaultGroup;
    groupsFound[group] = (groupsFound[group] || 0) + 1;

    if (id === null || id < 1 || id > M8.UID_MAX) { problems.push('Row ' + line + ': ID "' + row[cols.id] + '" is not a number of up to 9 digits - skipped'); continue; }
    if (!name) { problems.push('Row ' + line + ': no name - skipped'); continue; }
    if (onlyList.length && onlyList.indexOf(M10_groupKey_(group)) < 0) { otherGroup++; continue; }
    if (seen[id]) { problems.push('Row ' + line + ': ID ' + id + ' appears twice - the second one is skipped'); continue; }
    seen[id] = true;
    if (cleanText_(name, M8.NAME_MAX) !== name) shortened++;
    var slot = cols.slot !== undefined ? toInt_(row[cols.slot]) : 0;
    var weeks = null;
    if (weekCols) { weeks = []; for (var w = 1; w <= 12; w++) weeks.push(weekCols[w] === undefined ? '' : M10_markOf_(row[weekCols[w]])); }
    file.push({ id: id, name: name, group: group, slot: (slot >= 1 && slot <= max) ? slot : 0, line: line, weeks: weeks });
  }
  if (!file.length) {
    return { error: 'No student rows were found' + (otherGroup ? ' for the chosen group(s)' : '') + '.' + (problems.length ? '\n' + problems.slice(0, 5).join('\n') : '') };
  }

  return { file: file, problems: problems, groupsFound: groupsFound, otherGroup: otherGroup, shortened: shortened, seen: seen };
}

function M10_importCore_(ss, rows, opts) {
  opts = opts || {};
  // v6: once "All subjects" is set up (or a subject is named), the list goes into that subject (Subjects.gs)
  if (typeof SJ_on_ === 'function' && (opts.subject || SJ_on_(ss))) return SJ_import_(ss, rows, opts);
  var mode = opts.mode === 'replace' ? 'replace' : 'merge';
  var max = M8.MAX_STUDENTS;
  var st = ss.getSheetByName(M8.SHEET_STUDENTS);
  if (!st) return { ok: false, error: 'The Students tab is missing.' };
  if (!rows || !rows.length) return { ok: false, error: 'The file is empty.' };

  // 1) columns
  var cols = M10_findColumns_(rows), noHeader = false;
  if (!cols) {
    if (rows.length && M10_importId_(rows[0][0]) !== null) { cols = { id: 0, name: 1, group: 2, headerRow: -1 }; noHeader = true; }
    else return { ok: false, error: 'Could not find the ID and Name columns. Give the first row headers such as StudentID, FullName, GroupName.' };
  }
  var sv = ss.getSheetByName(M8.SHEET_SESSION);
  var sheetGroup = M10_importGroup_(sv ? sv.getRange(2, 6).getValue() : '') || 'H2';
  var onlyGroup = M10_importGroup_(opts.onlyGroup || '');
  var onlyList = (Array.isArray(opts.onlyGroups) ? opts.onlyGroups : String(opts.onlyGroups || '').split(/[,;\s]+/))
                   .map(function (g) { return M10_groupKey_(M10_importGroup_(g)); }).filter(function (g) { return g; });
  if (onlyGroup) onlyList.push(M10_groupKey_(onlyGroup));
  var weekCols = M10_findWeeks_(rows, cols.headerRow);
  M10_ensureRows_(st, IMP.FIRST_ROW + max - 1);
  // groups the sheet already uses: a file group with the same key takes that exact spelling
  var known = {};
  known[M10_groupKey_(sheetGroup)] = sheetGroup;
  st.getRange(IMP.FIRST_ROW, 3, max, 1).getValues().forEach(function (v) {
    var g = M10_importGroup_(v[0]); if (g && !known[M10_groupKey_(g)]) known[M10_groupKey_(g)] = g;
  });
  var canon = function (g) { var k = M10_groupKey_(g); return (k && known[k]) ? known[k] : g; };

  // 2) read the file
  var parsed = M10_parseFile_(rows, cols, weekCols, onlyList, canon, sheetGroup, max);
  if (parsed.error) return { ok: false, error: parsed.error };
  var file = parsed.file, problems = parsed.problems, groupsFound = parsed.groupsFound, otherGroup = parsed.otherGroup, shortened = parsed.shortened, seen = parsed.seen;

  // 3) the current list (rows 2..21), each student keeps his row
  var cur = st.getRange(IMP.FIRST_ROW, 1, max, 4).getValues().map(function (v, i) {
    var id = M10_importId_(v[0]);
    var fp = toInt_(v[3]);
    return (id === null) ? null : { index: i, id: id, name: String(v[1]), group: String(v[2]), fp: (fp >= 1 && fp <= max) ? fp : 0 };
  });
  var plan = cur.map(function (c) { return c ? { id: c.id, name: c.name, group: c.group, fp: c.fp } : null; });
  var byId = {};
  cur.forEach(function (c) { if (c) byId[c.id] = c; });

  var added = [], updated = [], unchanged = 0, removed = [], kept = [], noRoom = [];

  // update the students already there
  file.forEach(function (f) {
    var c = byId[f.id];
    if (!c) return;
    f.existing = true;
    if (c.name !== f.name || c.group !== f.group) { updated.push(f.name); plan[c.index].name = f.name; plan[c.index].group = f.group; }
    else unchanged++;
  });

  // replace mode: remove the ones that are not in the file (never one with scans or marks)
  if (mode === 'replace') {
    var rctx = M10_recordsCtx_(ss);
    cur.forEach(function (c) {
      if (!c || seen[c.id]) return;
      var why = M10_hasRecords_(ss, c, rctx);
      if (why.length) kept.push(c.name + ' (has ' + why.join(' and ') + ')');
      else { removed.push(c.name); plan[c.index] = null; }
    });
  }

  // new students: empty rows, lowest free FingerprintID (or the one the file asks for, if free)
  var usedFp = {};
  plan.forEach(function (p) { if (p && p.fp) usedFp[p.fp] = true; });
  // v5: whole groups only - a group whose new students do not all fit is left out
  var freeRows = plan.filter(function (p) { return !p; }).length, freeFp = 0;
  for (var q = 1; q <= max; q++) if (!usedFp[q]) freeFp++;
  var room = Math.min(freeRows, freeFp), newBy = {}, order = [], noRoomGroups = [];
  file.forEach(function (f) { if (f.existing) return; var k = M10_groupKey_(f.group); if (!newBy[k]) { newBy[k] = []; order.push(k); } newBy[k].push(f); });
  var full = false;                                                   // the file's order is kept: after the first group
  order.forEach(function (k) {                                        // that does not fit, the rest wait for board 2
    if (!full && newBy[k].length <= room) room -= newBy[k].length;
    else { full = true; noRoomGroups.push(newBy[k][0].group + ' (' + newBy[k].length + ')'); newBy[k].forEach(function (f) { f.noRoom = true; }); }
  });
  file.forEach(function (f) {
    if (f.existing) return;
    if (f.noRoom) { noRoom.push(f.name); return; }
    var rowIx = -1;
    for (var i = 0; i < plan.length; i++) if (!plan[i]) { rowIx = i; break; }
    var fp = (f.slot && !usedFp[f.slot]) ? f.slot : 0;   // fp 0 = choose one
    for (var n = 1; n <= max && !fp; n++) if (!usedFp[n]) fp = n;
    if (rowIx < 0 || !fp) { noRoom.push(f.name); return; }
    usedFp[fp] = true;
    plan[rowIx] = { id: f.id, name: f.name, group: f.group, fp: fp };
    added.push(f.name + ' (FingerprintID ' + fp + ')');
  });

  var total = plan.filter(function (p) { return p; }).length;
  if (noRoomGroups.length) problems.push(noRoom.length + ' student(s) did not fit - the board holds ' + max + '. Groups left out: ' + noRoomGroups.join(', ') + ' (a second board can take them, or import fewer groups)');
  else if (noRoom.length) problems.push(noRoom.length + ' student(s) did not fit: the sheet and the board hold ' + max + ' students (' + noRoom.slice(0, 5).join(', ') + (noRoom.length > 5 ? ', ...' : '') + ')');
  if (shortened) problems.push(shortened + ' long name(s): the sheet keeps the full name, the board shows the first ' + M8.NAME_MAX + ' bytes');
  var groupsList = Object.keys(groupsFound).sort(function (a, b) { return typeof WK_groupCmp_ === 'function' ? WK_groupCmp_(a, b) : (a < b ? -1 : 1); });

  var res = {
    ok: true, dryRun: !!opts.dryRun, mode: mode, columns: M10_colText_(rows, cols, noHeader), sheetGroup: sheetGroup,
    groupsFound: groupsFound, groupsList: groupsList, fileStudents: file.length, otherGroup: otherGroup,
    weeksFound: weekCols ? Object.keys(weekCols).length : 0, noRoomGroups: noRoomGroups,
    added: added, updated: updated, unchanged: unchanged, removed: removed, kept: kept,
    problems: problems, total: total,
    preview: plan.map(function (p, i) { return p ? [i + IMP.FIRST_ROW, String(p.id), p.name, p.group, p.fp] : null; })
                 .filter(function (p) { return p; }).slice(0, 25)
  };
  if (opts.dryRun) return res;

  // 4) write Students (rows 2..21) and the names in Weekly Marks
  var lock = (typeof LockService !== 'undefined') ? LockService.getScriptLock() : null;
  if (lock && !lock.tryLock(15000)) return { ok: false, error: 'The sheet is busy, try again in a moment.' };
  try {
    try { st.getRange(IMP.FIRST_ROW, 1, max, 1).setNumberFormat('@'); } catch (e) {}   // IDs stay text, like the TA's own rows
    st.getRange(IMP.FIRST_ROW, 1, max, 4).setValues(plan.map(function (p) {
      return p ? [String(p.id), p.name, p.group, p.fp] : ['', '', '', ''];
    }));
    res.marksNote = M10_syncMarksNames_(ss, plan);
    if (weekCols && typeof WK_saveImported_ === 'function') {
      res.importedMarks = WK_saveImported_(ss, file.filter(function (f) { return !f.noRoom && f.weeks; })
                                                 .map(function (f) { return { id: f.id, group: f.group, weeks: f.weeks }; }));
    }
  } finally {
    if (lock) lock.releaseLock();
  }
  try { if (typeof WK_on_ === 'function' && WK_on_(ss)) res.weekly = WK_setup_(ss); } catch (e) { res.problems.push('Weekly tabs not updated: ' + e); }
  try { if (typeof M10_buildGroupReport_ === 'function') M10_buildGroupReport_(ss); } catch (e) { res.problems.push('Reports not rebuilt: ' + e); }
  try { if (typeof deviceLog_ === 'function') deviceLog_('Sheet', 'IMPORT', added.length + ' added, ' + updated.length + ' updated, ' + removed.length + ' removed'); } catch (e) {}
  return res;
}

// Weekly Marks A:C follow Students row by row; marks D:H stay where they are
function M10_syncMarksNames_(ss, plan) {
  var wm = ss.getSheetByName(IMP.TAB_MARKS);
  if (!wm) return '';
  var n = Math.min(plan.length, IMP.MARKS_ROWS);                       // v5: the H2 sheet's 20 rows only
  var oldRows = wm.getRange(IMP.MARKS_FIRST, 1, n, 3 + IMP.MARKS_COLS).getValues();
  var out = [], clash = [];
  for (var i = 0; i < n; i++) {
    var p = plan[i], o = oldRows[i];
    var oldId = M10_importId_(o[1]);
    var hasMarks = o.slice(3).some(function (m) { return String(m).trim() !== ''; });
    if (hasMarks && oldId !== null && (!p || p.id !== oldId)) { clash.push(IMP.MARKS_FIRST + i); out.push([o[0], o[1], o[2]]); continue; }
    out.push(p ? [p.name, String(p.id), p.group] : ['', '', '']);
  }
  try { wm.getRange(IMP.MARKS_FIRST, 2, n, 1).setNumberFormat('@'); } catch (e) {}
  wm.getRange(IMP.MARKS_FIRST, 1, n, 3).setValues(out);
  return clash.length ? 'Weekly Marks rows ' + clash.join(', ') + ' have marks of another student and were left as they are' : '';
}

function M10_colText_(rows, cols, noHeader) {
  if (noHeader) return 'no header row: A = ID, B = Name, C = Group';
  var h = rows[cols.headerRow], t = [];
  var label = function (c) { return '"' + String(h[c]).trim() + '"'; };
  t.push('ID ' + label(cols.id));
  t.push('Name ' + (cols.name !== undefined ? label(cols.name) : label(cols.first) + (cols.last !== undefined ? ' + ' + label(cols.last) : '')));
  t.push('Group ' + (cols.group !== undefined ? label(cols.group) : '(none: the sheet\'s group)'));
  if (cols.slot !== undefined) t.push('FingerprintID ' + label(cols.slot));
  return t.join(', ');
}

function M10_importText_(r) {
  var t = [];
  t.push('Columns: ' + r.columns);
  t.push((r.dryRun ? 'Will add ' : 'Added ') + r.added.length + ', update ' + r.updated.length + ', unchanged ' + r.unchanged +
         (r.mode === 'replace' ? ', remove ' + r.removed.length : '') + '. Students after: ' + r.total + '.');
  if (r.kept.length) t.push('Kept (they have records): ' + r.kept.join(', '));
  if (r.otherGroup) t.push(r.otherGroup + ' row(s) of other groups were left out.');
  if (r.groupsList && r.groupsList.length > 1) t.push('Groups in the file: ' + r.groupsList.length + ' (' + r.groupsList.slice(0, 12).join(', ') + (r.groupsList.length > 12 ? ', ...' : '') + ')');
  if (r.weeksFound) t.push('Weeks found in the file: ' + r.weeksFound + ' (kept for the Attendance Section)');
  if (r.weekly) t.push(r.weekly);
  r.problems.forEach(function (p) { t.push(p); });
  if (r.marksNote) t.push(r.marksNote);
  return t.join('\n');
}
