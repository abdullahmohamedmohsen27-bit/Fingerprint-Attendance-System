/**
 * ======================================================
 * M10 - SHEETS SETUP   (Setup.gs)                      M10-1.0
 * ======================================================
 *
 * setupSpreadsheet([ss])   creates the 6 course tabs with their exact headers, defaults and
 *                          validation.  SAFE TO RE-RUN and safe on the real course Sheet:
 *                            - a tab is only created when it is missing
 *                            - an existing tab with content gets only its EMPTY header cells filled
 *                              (Session View / Settings: nothing) - data and formulas always stay
 *                            - a validation is only added when the cell has none yet
 *                          Writes nothing else.  No onOpen / onEdit / doGet / doPost here.
 *
 * THE 6 TABS (names come from M8's M8.SHEET_* so M8, M9 and M10 can never disagree)
 *   Session View | Weekly Marks | Settings | Students | ScanLog | Approved
 *   Students  A:D  StudentID | FullName | GroupName | FingerprintID     (M8 pull, M9, M10 read this)
 *   ScanLog   A:H  EventID | SessionID | FingerprintID | ScannedAt | Check | Direction |
 *                  Signed minutes | Correction note                     (M8 writes A:D + H)
 *   Settings  B2   "<0..100>% of average"  (threshold, validated 0-100; M9 + M10 read it)
 *   Session View   B2 selected session, F2 group, B3:I3 codes, B4:I4 Ready/Closed, H4 demo threshold
 *
 * NOT created here: the live Check / Direction / Signed-minutes / Session View FORMULAS.
 * They belong to the real course Sheet.  M9 + M10 recompute everything independently from the
 * raw scans, so a blank file still gets correct reports.
 *
 * Order for a blank file:  setupSpreadsheet -> setup (M8) -> deploy -> ... -> buildGroupReport
 * ======================================================
 */

var M10_VERSION = 'M10-1.0-SetupStats';

// No top-level reference to M8 / M9 (Apps Script loads files in any order) - only inside functions.
function M10_names_() {
  return {
    session:  M8.SHEET_SESSION,   weekly:   'Weekly Marks',   settings: M8.SHEET_SETTINGS,
    students: M8.SHEET_STUDENTS,  scan:     M8.SHEET_SCAN,    approved: 'Approved',
    groupReport: 'Group_Report',  studentSummary: 'Student_Summary'
  };
}

var M10_DEFAULT_THRESHOLD = '50% of average';

// Exact layouts. cells = [row, col, value].  Only EMPTY cells are ever written.
function M10_layout_() {
  var n = M10_names_(), i;
  var codes = ['CAH2001', 'CAH2002', 'CAH2003', 'CAH2004', 'CAH2005', 'DEMO-01', 'Demo threshold', 'SIM-01'];
  var stat  = ['Closed', 'Closed', 'Closed', 'Closed', 'Closed', 'Closed', '0% of average', 'Closed'];
  var sv = [[2, 1, 'Selected session'], [2, 2, 'CAH2001'], [2, 5, 'Group'], [2, 6, 'H2'], [3, 1, 'Session'], [4, 1, 'Status']];
  for (i = 0; i < 8; i++) { sv.push([3, 2 + i, codes[i]]); sv.push([4, 2 + i, stat[i]]); }

  function hdr(list) { return list.map(function (h, k) { return [1, k + 1, h]; }); }
  var out = {};
  out[n.session]  = sv;
  out[n.weekly]   = hdr(['StudentID', 'FullName', 'GroupName', 'Week 1', 'Week 2', 'Week 3', 'Week 4', 'Week 5', 'Total']);
  out[n.settings] = [[1, 1, 'Attendance policy'], [1, 2, 'TA selection'], [2, 1, 'Attendance threshold'], [2, 2, M10_DEFAULT_THRESHOLD]];
  out[n.students] = hdr(['StudentID', 'FullName', 'GroupName', 'FingerprintID']);
  out[n.scan]     = hdr(['EventID', 'SessionID', 'FingerprintID', 'ScannedAt', 'Check', 'Direction', 'Signed minutes', 'Correction note']);
  out[n.approved] = hdr(['StudentID', 'FullName', 'GroupName', 'SessionID', 'Approved by', 'Note']);
  return out;
}

function M10_tabOrder_() { var n = M10_names_(); return [n.session, n.weekly, n.settings, n.students, n.scan, n.approved]; }

// "50% of average" -> true.  Needs a leading whole number 0..100 (same parse as M9: ^[0-9]+).
function M10_thresholdOk_(text) {
  var m = String(text === null || text === undefined ? '' : text).trim().match(/^[0-9]+/);
  return !!m && Number(m[0]) >= 0 && Number(m[0]) <= 100;
}

// Same rule as a Sheets custom-formula validation (relative to the cell it is set on)
function M10_thresholdFormula_(a1) {
  return '=IFERROR(VALUE(REGEXEXTRACT(TO_TEXT(' + a1 + '),"^[0-9]+"))<=100,FALSE)';
}

// fills ONLY empty cells; consecutive empty cells of one row go in one call. Returns cells written.
function M10_fillEmpty_(sh, cells) {
  if (!cells.length) return 0;
  var minR = 1e9, maxR = 0, minC = 1e9, maxC = 0;
  cells.forEach(function (c) { minR = Math.min(minR, c[0]); maxR = Math.max(maxR, c[0]); minC = Math.min(minC, c[1]); maxC = Math.max(maxC, c[1]); });
  var cur = sh.getRange(minR, minC, maxR - minR + 1, maxC - minC + 1).getValues();
  function empty(v) { return v === '' || v === null || v === undefined; }
  var byRow = {}, written = 0;
  cells.forEach(function (c) { if (empty(cur[c[0] - minR][c[1] - minC])) (byRow[c[0]] = byRow[c[0]] || []).push([c[1], c[2]]); });
  Object.keys(byRow).forEach(function (r) {
    var list = byRow[r].sort(function (a, b) { return a[0] - b[0]; }), run = [list[0]];
    function flush() { sh.getRange(Number(r), run[0][0], 1, run.length).setValues([run.map(function (x) { return x[1]; })]); written += run.length; }
    for (var k = 1; k < list.length; k++) {
      if (list[k][0] === run[run.length - 1][0] + 1) run.push(list[k]); else { flush(); run = [list[k]]; }
    }
    flush();
  });
  return written;
}

function M10_addValidation_(rg, rule) {
  var have = rg.getDataValidation ? rg.getDataValidation() : null;
  if (have) return false;                    // never replace the TA's own dropdowns / rules
  rg.setDataValidation(rule);
  return true;
}

/** Creates / completes the 6 tabs.  ss optional (default: this spreadsheet). */
function setupSpreadsheet(ssOpt) {
  var t0 = Date.now(), ss = ssOpt || getSs_(), n = M10_names_(), layout = M10_layout_();
  var created = [], filled = 0, rules = 0;

  M10_tabOrder_().forEach(function (name) {
    var sh = ss.getSheetByName(name), isNew = false;
    if (!sh) { sh = ss.insertSheet(name); created.push(name); isNew = true; }
    // New or completely empty tab: write the whole default layout.
    // Existing tab with content: only the header row of the data tabs, and only into EMPTY cells -
    // the TA's Session View / Settings values and every formula are never touched.
    var cells = layout[name];
    if (!(isNew || sh.getLastRow() === 0)) {
      // FIX 1: on an existing tab only ScanLog / Students get missing header cells.
      // Weekly Marks, Approved, Session View, Settings belong to the TA: never written.
      cells = (name === n.scan || name === n.students) ? cells.filter(function (c) { return c[0] === 1; }) : [];
    }
    filled += M10_fillEmpty_(sh, cells);
    if (name === n.scan || name === n.students || name === n.weekly || name === n.approved) {
      try { if (sh.getFrozenRows() === 0) sh.setFrozenRows(1); } catch (e) { /* cosmetic only */ }
    }
  });

  var V = SpreadsheetApp.newDataValidation;
  var thr = function (a1) { return V().requireFormulaSatisfied(M10_thresholdFormula_(a1)).setAllowInvalid(false)
                                      .setHelpText('Enter 0-100, for example "50% of average".').build(); };
  var status = V().requireValueInList(['Ready', 'Closed'], true).setAllowInvalid(false).build();
  var fp = V().requireNumberBetween(1, M8.MAX_STUDENTS).setAllowInvalid(false)
              .setHelpText('FingerprintID 1-' + M8.MAX_STUDENTS).build();

  // FIX 2: validations go only on tabs CREATED in this run - an existing tab (the course Sheet's
  // typed Tables) is never given a new rule.
  var isNewTab = function (t) { return created.indexOf(t) >= 0; };
  var settings = ss.getSheetByName(n.settings), sv = ss.getSheetByName(n.session), st = ss.getSheetByName(n.students);
  if (isNewTab(n.settings) && M10_addValidation_(settings.getRange(2, 2), thr('B2'))) rules++;   // Settings!B2   threshold 0-100
  if (isNewTab(n.session)) {
    if (M10_addValidation_(sv.getRange(4, 8), thr('H4'))) rules++;                              // Session View!H4  demo threshold
    [[4, 2, 1, 5], [4, 7, 1, 1], [4, 9, 1, 1]].forEach(function (a) {                          // B4:F4, G4, I4  Ready / Closed
      if (M10_addValidation_(sv.getRange(a[0], a[1], a[2], a[3]), status)) rules++;
    });
  }
  if (isNewTab(n.students) && M10_addValidation_(st.getRange(2, 4, M8.MAX_STUDENTS, 1), fp)) rules++;   // Students!D2:D21

  var res = { ok: true, version: M10_VERSION, created: created, cellsFilled: filled, validationsAdded: rules, ms: Date.now() - t0 };
  console.log('M10 setupSpreadsheet: created [' + created.join(', ') + '], ' + filled + ' empty cells filled, ' +
              rules + ' validations added, ' + res.ms + ' ms');
  return res;
}


// One scratch spreadsheet for the self-test, remembered in Script Property M10_SCRATCH_ID and emptied
// before each run (so a blank file again).  Your course Sheet is never used.
function M10_scratchFile_() {
  var props = PropertiesService.getScriptProperties(), id = props.getProperty('M10_SCRATCH_ID'), ss = null;
  if (id) { try { ss = SpreadsheetApp.openById(id); } catch (e) { ss = null; } }
  if (!ss) { ss = SpreadsheetApp.create('M10_SELFTEST_scratch'); props.setProperty('M10_SCRATCH_ID', ss.getId()); return ss; }
  var keep = ss.insertSheet('Sheet' + Date.now() + '_' + Math.floor(Math.random() * 1e6));
  ss.getSheets().forEach(function (sh) { if (sh.getName() !== keep.getName()) ss.deleteSheet(sh); });
  return ss;
}

// ======================================================
// SELF-TEST  (6 cases)  -  works on a TEMPORARY spreadsheet it creates; your course Sheet is not touched.
// Needs no new permission. It reuses ONE scratch file (M10_SELFTEST_scratch) every run.
// ======================================================
function M10_selfTest() {
  var results = [];
  function check(ok, label) { results.push({ ok: !!ok, label: label }); console.log((ok ? 'PASS ' : 'FAIL ') + label); }
  console.log('====== M10 SELF-TEST (' + M10_VERSION + ') ======');
  var tmp = null;
  try {
    // 1) blank file -> 6 tabs in <= 30 s
    tmp = M10_scratchFile_();                     // reused: no new file per run (M11 review)
    var r1 = setupSpreadsheet(tmp);
    var have = M10_tabOrder_().every(function (t) { return !!tmp.getSheetByName(t); });
    check(have && r1.ms <= 30000, '1: blank file becomes 6 tabs in ' + r1.ms + ' ms (limit 30000)');

    // 2) re-run keeps data
    var st = tmp.getSheetByName(M8.SHEET_STUDENTS), sc = tmp.getSheetByName(M8.SHEET_SCAN), se = tmp.getSheetByName(M8.SHEET_SETTINGS);
    st.getRange(2, 1, 2, 4).setValues([['692500001', 'Ali', 'H2', 1], ['692500002', 'Mona', 'H3', 2]]);
    sc.getRange(2, 1, 1, 4).setValues([['E1796292000-1', 'CAH2001', 1, 46362.375]]);
    se.getRange(2, 2).setValue('70% of average');
    SpreadsheetApp.flush();
    var snap = function () { return JSON.stringify(M10_tabOrder_().map(function (t) {
      var s = tmp.getSheetByName(t); return s.getRange(1, 1, 30, 10).getValues(); })); };
    var before = snap(), r2 = setupSpreadsheet(tmp);
    check(snap() === before && r2.created.length === 0 && r2.validationsAdded === 0, '2: re-run keeps every value, creates nothing, adds no second validation');

    // 3) 150% rejected
    var rule = se.getRange(2, 2).getDataValidation();
    var f = rule ? String(rule.getCriteriaValues()[0]) : '';
    check(rule && rule.getAllowInvalid() === false && f.indexOf('<=100') > 0 &&
          M10_thresholdOk_('150% of average') === false && M10_thresholdOk_('0% of average') && M10_thresholdOk_('100% of average') &&
          M10_thresholdOk_('-5%') === false && M10_thresholdOk_('abc') === false,
          '3: threshold 150 is rejected (0 and 100 accepted), cell refuses invalid input');

    // 4) per-group counts = hand count   5) 3-lecture summary   (pure engine, no sheet)
    var hc = M10_handCheckGroups_();       check(hc.ok, '4: per-group counts and averages equal the hand count ' + hc.note);
    var ls = M10_handCheckLectures_();     check(ls.ok, '5: 3-lecture summary correct ' + ls.note);

    // 6) empty data -> no error
    var okEmpty = true;
    try { buildGroupReport(tmp); st.getRange(2, 1, 2, 4).clearContent(); sc.getRange(2, 1, 1, 4).clearContent(); buildGroupReport(tmp); }
    catch (e) { okEmpty = false; console.log('     ' + e); }
    check(okEmpty && !!tmp.getSheetByName('Group_Report') && !!tmp.getSheetByName('Student_Summary'), '6: empty data (no students, no scans) builds both reports without error');
  } catch (err) {
    check(false, 'self-test crashed: ' + err);
  }
  if (tmp) console.log('Scratch file (reused by every run, safe to delete): ' + tmp.getUrl());
  var passed = results.filter(function (r) { return r.ok; }).length;
  console.log('====== M10 RESULT: ' + passed + ' passed, ' + (results.length - passed) + ' failed ======');
  return { passed: passed, failed: results.length - passed, results: results };
}
