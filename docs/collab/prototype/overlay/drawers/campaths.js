/* Dolly overlay prototype - drawers/campaths.js
 * Figma: Final drawers > Drawer / Campaths 2185:11428 (400 x 481, one column, right group of the rail).
 *   Section / Campaths 2185:11430: Header (title, "4 placed") + Rows 2185:11433 (338 tall, gap 15)
 *     Group / Cameras 2185:11434 (gap 20)
 *       Stepper / Pages 2185:11435: Pager (< "1-4 of 4" >, gap 10) ... Header actions (Clear all..., Undo, Redo; gap 6)
 *       List + toolbar 2185:11444 (gap 10)
 *         List / Cameras: Row / Header 29 (Camera, Arrive / s, Aspect, Bank), then Line 1 + Row 38 per camera
 *         Toolbar / Selected camera 40: selected name, Seek, Replace, Delete
 *     Group / Actions: Button / Save path (Primary, 34, fill, no shortcut)
 * Behaviour from the dev's tab 5 (dolly_rail_drawers.cpp ~4583) and USER_GUIDE.md
 * "Select, delete and restore saved cameras":
 *   12 rows per page, "%u-%u of %u" / "0 cameras", rows labelled "Camera %02u" by position,
 *   Arrive / s = drag cell 0.01 per px, 0 .. 1e9, "%.2f"; Bank = drag cell 0.25 per px, -180 .. 180, "%.1f", Alt snaps to 15;
 *   Aspect read-only "%.2f"; click a row to select, double-click to view it; Delete is immediate and undoable;
 *   editing needs a paused replay, no shot playing, no recording and no bone preview (bone.preview).
 * Kit gaps filled here (scoped "cp-" CSS below, kit tokens only, extra hex values read from the Figma instances):
 *   the camera table (header, lines, rows, selected row #1F2027 + 2 px accent left stroke), the plain-text drag cell
 *   with its typing entry, the selected-camera toolbar box, 16 px icon buttons (disabled #45464C), the Danger icon
 *   colour #F09595, Default-tone toolbar text #A6A6A6, pager text #A6A6A6.
 * Empty state (not in Figma; asked for by the designer, 12-10: "there should be empty states tho no?"). With no camera the column titles,
 *   the rows and the Seek / Replace / Delete toolbar give way to two centred lines, "No cameras yet" (row text) and how
 *   to add the first one (muted), in a block exactly as tall as those three are with one camera (118 px), so nothing
 *   under it moves when the first camera arrives. Save path, Clear all... and the pager arrows are disabled meanwhile;
 *   Undo and Redo stay (Undo brings a cleared path back).
 * Motion (UX5): the list is rebuilt as a FLIP, see "table" below. Nothing here is drawn at rest.
 */
(function () {
  'use strict';
  var Dolly = window.Dolly;
  var k = Dolly.kit;
  var store = Dolly.store;
  var M = Dolly.motion;

  var ROWS_PER_PAGE = 12;   /* dev: constexpr unsigned rows = 12 */

  var CSS = [
    '.cp { display: flex; flex-direction: column; gap: 15px; width: 100%; }',
    '.cp-group { display: flex; flex-direction: column; gap: 20px; }',
    '.cp-top { display: flex; align-items: center; justify-content: space-between; height: 34px; }',
    '.cp-actions { display: flex; align-items: center; gap: 6px; }',
    /* Icon button instances are 16 x 16 in the drawer; Redo State=Disabled glyph #45464C */
    '.cp-ibtn.dk-ibtn { width: 16px; height: 16px; }',
    '.cp-ibtn.dk-ibtn:disabled { color: var(--c-icon-disabled); }',
    '.cp-listwrap { display: flex; flex-direction: column; gap: 10px; }',
    '.cp-list { position: relative; display: flex; flex-direction: column; }',
    /* a deleted row on its way out (UX5): it fades where it was, out of the flow; never a target */
    '.cp-row.is-ghost { position: absolute; left: 0; right: 0; pointer-events: none; }',
    '.cp-head { box-sizing: border-box; display: flex; align-items: flex-start; height: 29px; padding-left: 10px; color: var(--c-text-muted); font: 400 12px/16px var(--font-ui); white-space: nowrap; }',
    '.cp-line { flex: none; height: 1px; background: var(--c-divider); }',
    '.cp-row { box-sizing: border-box; display: flex; align-items: center; height: 38px; padding-left: 10px; color: var(--c-text-label); font: 500 12px/18px var(--font-ui); white-space: nowrap; cursor: pointer; outline: none; }',
    /* Dec 18: the lists' selected fill; no blue edge (blue is only the main button and the playhead) */
    '.cp-row.is-selected { background: var(--c-list-selected); color: var(--c-text); }',
    '.cp-row:focus-visible { outline: 1px solid var(--c-accent); outline-offset: -1px; }',
    '.cp-row > span { flex: none; overflow: hidden; text-overflow: ellipsis; }',
    '.cp-row .cp-c0 { line-height: 16px; }',
    '.cp-c0 { width: 97px; }',
    '.cp-h1 { width: 82px; } .cp-h2 { width: 79px; } .cp-h3 { width: 92px; }',
    '.cp-c1, .cp-c2 { width: 82px; } .cp-c3 { width: 89px; }',
    '.cp-row > .cp-cell { position: relative; overflow: visible; cursor: ew-resize; touch-action: none; }',
    '.cp-cell.is-typing { cursor: text; }',
    '.cp-cell.is-typing .cp-cell__text { visibility: hidden; }',
    '.cp-entry { position: absolute; left: -9px; top: -3px; width: 82px; height: 24px; box-sizing: border-box; margin: 0; padding: 0 0 0 8px;',
    '  background: var(--c-field-soft); border: 1px solid var(--c-accent); border-radius: var(--r-control); color: var(--c-text);',
    '  font: 500 12px/18px var(--font-ui); outline: none; user-select: text; }',
    '.cp-entry::selection { background: var(--c-accent); color: var(--c-text); }',
    '.cp.is-locked .cp-row { cursor: default; }',
    '.cp.is-locked .cp-row > .cp-cell { cursor: default; color: var(--c-text-muted); }',
    /* Empty state: stands in for Row / Header 29 + Line 1 + one Row 38 + the 10 px gap + the toolbar 40 (= 118), so the
     * section is as tall with no camera as with one. Line 1 as a row's text, line 2 as a muted label. */
    '.cp-empty { display: none; box-sizing: border-box; flex-direction: column; align-items: center; justify-content: center; gap: 4px;',
    '  height: calc(29px + 1px + 38px + 10px + 40px); text-align: center; }',
    '.cp-empty__title { color: var(--c-text-label); font: 500 12px/18px var(--font-ui); }',
    '.cp-empty__hint { color: var(--c-text-muted); font: 400 12px/18px var(--font-ui); }',
    '.cp-listwrap.is-empty > .cp-list, .cp-listwrap.is-empty > .cp-toolbar { display: none; }',
    '.cp-listwrap.is-empty > .cp-empty { display: flex; }',
    /* Toolbar / Selected camera: #0E0E0E, 1 px #29292D inside, radius 6, padding 4 4 4 12 (stroke in layout), 40 tall */
    '.cp-toolbar { box-sizing: border-box; display: flex; align-items: center; height: 40px; padding: 0 4px 0 12px;',
    '  background: var(--c-field); border: 1px solid var(--c-field-border); border-radius: var(--r-list); }',
    '.cp-tsel { flex: 1 1 auto; min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; color: var(--c-text-muted); font: 400 12px/18px var(--font-ui); }',
    /* Toolbar button Tone=Default instances use #A6A6A6 text and glyph in this drawer */
    '.cp-tb.dk-tbtn--default:not(:disabled) { color: var(--c-text-label); }',
    /* Tone=Danger: label and glyph the kit's red (Dec 18: one red) */
  ].join('\n');

  function injectStyle() {
    if (document.getElementById('cp-style')) return;
    var s = document.createElement('style');
    s.id = 'cp-style';
    s.textContent = CSS;
    (document.head || document.documentElement).appendChild(s);
  }
  injectStyle();

  /* ---------------------------------------------------------------- helpers */
  function pad2(n) { return n < 10 ? '0' + n : String(n); }
  function camLabel(i) { return 'Camera ' + pad2(i + 1); }          /* dev: "Camera %02u", index + 1 */
  function roundTo(v, d) { var m = Math.pow(10, d); return Math.round(v * m) / m; }
  function fmt(v, d) { v = roundTo(+v || 0, d); if (v === 0) v = 0; return v.toFixed(d); }  /* no "-0.0" */
  function cams() { return store.get('cameras') || []; }
  function selected() { var s = store.get('selectedCamera'); return typeof s === 'number' ? s : -1; }
  function isPlaying() { var r = store.get('replay') || {}; return !!r.playing; }
  function isLocked() { var rec = store.get('recording') || {}; return !!rec.state && rec.state !== 'idle'; }
  /* dev: can = live && paused && !playing && !attach_preview && !bone_picker && !locked */
  function canEdit() { var r = store.get('replay') || {}; return r.paused !== false && !r.playing && !isLocked() && !store.get('bone.preview'); }
  function mods(e) { return { fine: !!e.ctrlKey, fast: !!e.shiftKey && !e.ctrlKey, alt: !!e.altKey, key: (e.ctrlKey ? 1 : 0) | (e.shiftKey ? 2 : 0) | (e.altKey ? 4 : 0) }; }
  function parseNum(t) { var v = parseFloat(String(t).replace(',', '.').replace(/[^0-9eE+\-.]/g, '')); return v; }

  var SPEC = {
    arrive: { speed: 0.01, min: 0, max: 1e9, dec: 2, snap: 0, tip: 'Drag to adjust arrival; click to type.' },
    bank: { speed: 0.25, min: -180, max: 180, dec: 1, snap: 15, tip: 'Drag to rotate; click to type.' }
  };

  /* After an arrival edit, keep the path in time order; the edited camera stays selected. */
  function sortByArrive(id) {
    var list = cams().slice();
    var sorted = list.map(function (c, i) { return { c: c, i: i }; })
      .sort(function (a, b) { return a.c.arrive - b.c.arrive || a.i - b.i; })
      .map(function (x) { return x.c; });
    var same = sorted.every(function (c, i) { return c === list[i]; });
    if (!same) store.set('cameras', sorted);
    for (var j = 0; j < sorted.length; j++) if (sorted[j].id === id) { if (selected() !== j) store.actions.selectCamera(j); break; }
  }

  /* ---------------------------------------------------------------- registration */
  Dolly.registerDrawer({ id: 'campaths', title: 'Campaths', icon: 'campaths', side: 'right', columns: 1 });

  Dolly.registerSection({
    id: 'campaths.campaths', drawer: 'campaths', column: 0, order: 0,
    title: 'Campaths', info: null,
    render: renderCampaths
  });

  function renderCampaths(body, ctx) {
    var page = 0;
    var editing = null;     /* {index, key} while a cell is dragged or typed into: the table is not rebuilt meanwhile */
    var rowEls = [];        /* [{index, id, el, line}] for the visible page (and y, slide, fade, covers while it moves) */
    var shownPage = 0;      /* the page the rows on screen belong to (page itself changes before a rebuild runs) */

    /* The mock shot starts with its last capture undoable, as in the Figma state (Undo enabled, Redo disabled). */
    if (!store.canUndo() && cams().length) {
      var full = cams();
      store.set('cameras', full.slice(0, -1));
      store.set('cameras', full, { history: true, label: 'Capture camera' });
    }

    /* ---- Stepper / Pages: pager left, header actions right */
    /* Kara 12-18 "cohesiveness": the drawers' joined field ( < 1-4 of 4 > , as Camera's  < View 4/5 > ), not loose arrows */
    var pager = k.joined({
      text: '', titles: ['Previous page', 'Next page'],
      onPrev: function () { if (page > 0) { page--; rebuild(); } },
      onNext: function () { if ((page + 1) * ROWS_PER_PAGE < cams().length) { page++; rebuild(); } }
    });
    pager.classList.add('cp-pager');

    var clearBtn = k.toolbarButton({ label: 'Clear all\u2026', icon: 'trash', tone: 'muted', onClick: clearAll });
    var undoBtn = k.iconButton({ icon: 'undo', title: 'Undo', onClick: function () { if (canEdit() && store.undo()) afterHistory(); } });
    var redoBtn = k.iconButton({ icon: 'redo', title: 'Redo', onClick: function () { if (canEdit() && store.redo()) afterHistory(); } });
    undoBtn.classList.add('cp-ibtn');
    redoBtn.classList.add('cp-ibtn');

    var top = k.h('div', { 'class': 'cp-top' }, [pager, k.h('div', { 'class': 'cp-actions' }, [clearBtn, undoBtn, redoBtn])]);

    /* ---- List / Cameras */
    var head = k.h('div', { 'class': 'cp-head', role: 'row' }, [
      k.h('span', { 'class': 'cp-c0', text: 'Camera' }),
      k.h('span', { 'class': 'cp-h1', text: 'Arrive / s' }),
      k.h('span', { 'class': 'cp-h2', text: 'Aspect' }),
      k.h('span', { 'class': 'cp-h3', text: 'Bank' })
    ]);
    var list = k.h('div', { 'class': 'cp-list', role: 'grid', 'aria-label': 'Cameras' }, head);

    /* ---- Toolbar / Selected camera */
    var selText = k.h('span', { 'class': 'cp-tsel' });
    var seekBtn = k.toolbarButton({ label: 'Seek', icon: 'seek', tone: 'default', onClick: seek });
    var replaceBtn = k.toolbarButton({ label: 'Replace', icon: 'replace', tone: 'default', onClick: replace });
    var deleteBtn = k.toolbarButton({ label: 'Delete', icon: 'trash', tone: 'danger', onClick: del });
    [seekBtn, replaceBtn, deleteBtn].forEach(function (b) { b.classList.add('cp-tb'); });
    var toolbar = k.h('div', { 'class': 'cp-toolbar' }, [selText, seekBtn, replaceBtn, deleteBtn]);

    /* ---- Empty state: shown instead of the list and the toolbar while there is no camera (refresh). The second
     * line names the Camera drawer's capture button by its label (drawers/camera.js). */
    var empty = k.h('div', { 'class': 'cp-empty' }, [
      k.h('div', { 'class': 'cp-empty__title', text: 'No cameras yet' }),
      k.h('div', { 'class': 'cp-empty__hint', text: 'In the Camera drawer, press Capture camera here.' })
    ]);
    var listwrap = k.h('div', { 'class': 'cp-listwrap' }, [list, toolbar, empty]);

    /* ---- Group / Actions */
    var saveBtn = k.button({ label: 'Save path', type: 'primary', size: 34, fill: true, onClick: savePath });

    var saveGroup = k.h('div', { 'class': 'cp-group' }, saveBtn);
    var root = k.h('div', { 'class': 'cp' }, [
      k.h('div', { 'class': 'cp-group' }, [top, listwrap]),
      saveGroup
    ]);
    body.appendChild(root);

    /* ---------------------------------------------------------------- actions */
    function validSel() { var s = selected(), n = cams().length; return s >= 0 && s < n ? s : -1; }
    function select(i) { if (selected() !== i) store.actions.selectCamera(i); }

    function seek() {
      var i = validSel(); if (i < 0 || !canEdit()) return;
      store.actions.seekCamera(i);
      var r = store.get('replay') || {};
      k.toast('Seeking to ' + camLabel(i) + ' \u00B7 tick ' + r.tick);
    }
    function replace() {
      var i = validSel(); if (i < 0 || isPlaying() || isLocked()) return;
      store.actions.replaceCamera(i);
      k.toast(camLabel(i) + ' replaced with the current view');
    }
    function del() {
      var i = validSel(); if (i < 0 || !canEdit()) return;
      store.actions.deleteCamera(i);
      k.toast(camLabel(i) + ' deleted. Undo restores it.');
    }
    function clearAll() {
      var n = cams().length; if (!n || !canEdit()) return;
      store.actions.clearCameras();
      k.toast(n === 1 ? '1 camera cleared. Undo restores it.' : n + ' cameras cleared. Undo restores them.');
    }
    function savePath() {
      var n = cams().length;
      if (!n || !canEdit()) return;
      store.emit('path-saved', { cameras: n });
      k.toast('Path saved \u00B7 ' + n + (n === 1 ? ' camera' : ' cameras'));
    }
    function view(i) {
      if (!canEdit()) return;
      select(i);
      store.emit('camera-viewed', { index: i, camera: cams()[i] });
      k.toast('Viewing ' + camLabel(i));
    }
    /* Undo / redo restore the camera list only: keep the selection inside it. */
    function afterHistory() {
      var n = cams().length, s = selected();
      if (s >= n) store.actions.selectCamera(n - 1);
      else if (s < 0 && n) store.actions.selectCamera(0);
      refresh();
    }

    /* ---------------------------------------------------------------- table */
    /* Motion (UX5). A rebuild used to be one frame: the rows, the toolbar, Save path and the drawer's lower edge all
     * jumped by 39 px a row. Now it is a FLIP. The new rows are in the layout at once and everything is drawn where
     * it was and slides to its place on makeRoom:
     *   - a row that stays (the same camera, by id) slides from where it was drawn, with the speed it had;
     *   - a new row fades in on `fade`, uncovered by the row that slides down off its place (it is clipped at that
     *     row's edge, so two rows are never drawn through each other);
     *   - a deleted row fades out where it was (a ghost, out of the flow), covered the same way by the row that
     *     comes up into its place;
     *   - the toolbar and Save path slide by what the list gained or lost; when it gained, the list is clipped at
     *     the room that has opened so far;
     *   - everything outside the section (its divider, the sections below, the drawer's lower edge and handle, or
     *     the floating panel) follows in the same frame on the same spring: ctx.reflow, the hook in js/layout.js.
     * Another page: its rows fade in. The empty state and the list coming back fade in. At rest nothing is left on
     * any node. At once, as before: reduced motion, motion.instant, a closed drawer, a hidden or collapsed section,
     * during a drag, and when the change comes from the keyboard (Delete, Ctrl+Z: kit.keyed). */
    var UNIT = 39;                                           /* a row and the line above it */
    var ghosts = [], fades = [];
    var tails = [{ el: toolbar, sp: null }, { el: saveGroup, sp: null, clips: true }];
    function relTop(el, rt) { return el.getBoundingClientRect().top - rt; }
    function tyOf(x) { return Math.abs(x) < 0.005 ? '' : 'translate3d(0,' + x.toFixed(2) + 'px,0)'; }
    function tidy(el) { if (el.getAttribute('style') === '') el.removeAttribute('style'); }
    function shown(el) { return el.getClientRects().length > 0; }
    /* what a sliding row still covers of a row it is leaving (a new one) or coming over (a ghost) */
    function paintRow(r, x) {
      var t = tyOf(x);
      r.el.style.transform = t; r.line.style.transform = t;
      if (!t) { tidy(r.el); tidy(r.line); }
      for (var i = 0; r.covers && i < r.covers.length; i++) {
        var c = r.covers[i], cut = Math.min(UNIT - 1, c.y + UNIT - (r.y + x));
        c.el.style.clipPath = cut > 0.01 ? 'inset(0 0 ' + cut.toFixed(2) + 'px 0)' : '';
      }
    }
    function fade(el, from, to, done) {
      var sp = M.spring({ token: 'fade', kind: 'opacity', value: from,
        render: function (v) { el.style.opacity = String(k.clamp(v, 0, 1)); },
        onRest: function () { el.style.opacity = ''; tidy(el); if (done) done(); } });
      el.style.opacity = String(from);
      fades.push({ el: el, sp: sp });
      sp.set(to);
      return sp;
    }
    function dropGhost(g) {
      var i = ghosts.indexOf(g);
      if (i >= 0) ghosts.splice(i, 1);
      if (g.parentNode) g.parentNode.removeChild(g);
    }
    /* nothing moves: every spring of the list ends, nothing is left on a node */
    function still() {
      rowEls.forEach(function (r) { if (r.slide) { r.slide.stop(); r.slide = null; } });
      fades.forEach(function (f) { f.sp.stop(); f.el.style.opacity = ''; f.el.style.clipPath = ''; tidy(f.el); });
      fades = [];
      ghosts.slice().forEach(dropGhost);
      tails.forEach(function (t) { if (t.sp) t.sp.jump(0); });
      listwrap.style.clipPath = ''; tidy(listwrap);
    }
    function snapshot() {
      var rt = root.getBoundingClientRect().top, s = { page: shownPage, empty: listwrap.classList.contains('is-empty'), rows: {}, ids: [], tails: [] };
      rowEls.forEach(function (r) {
        var f = null;
        fades.forEach(function (x) { if (x.el === r.el && !x.sp.done) f = x.sp; });
        s.rows[r.id] = { y: relTop(r.el, rt), v: r.slide && !r.slide.done ? r.slide.v : 0, el: r.el, op: f ? f.x : 1, opV: f ? f.v : 0 };
        s.ids.push(r.id);
      });
      tails.forEach(function (t, i) { s.tails[i] = shown(t.el) ? relTop(t.el, rt) : null; });
      return s;
    }
    function play(s) {
      var rt = root.getBoundingClientRect().top, paged = s.page !== page, nowEmpty = listwrap.classList.contains('is-empty'), kept = {}, last = null;
      /* the springs of the rows that were replaced end here; their place and speed are in the snapshot */
      fades = fades.filter(function (f) { if (f.el.parentNode && ghosts.indexOf(f.el) >= 0) return true; f.sp.stop(); f.el.style.opacity = ''; f.el.style.clipPath = ''; return false; });
      rowEls.forEach(function (r) {
        var was = !paged && !s.empty ? s.rows[r.id] : null;
        r.y = relTop(r.line, rt);                              /* the unit's top: its line */
        r.covers = [];
        if (was) {
          kept[r.id] = true;
          var dy = was.y - 1 - r.y;
          if (Math.abs(dy) >= 0.5 || Math.abs(was.v) > 2) {
            r.slide = M.spring({ token: 'makeRoom', value: dy, render: function (x) { paintRow(r, x); }, onRest: function () { paintRow(r, 0); } });
            r.slide.v = was.v;
            r.slide.set(0, { token: 'makeRoom' });
          }
          if (was.op < 0.995) { fade(r.el, was.op, 1).v = was.opV; }
        } else if (!s.empty) {
          r.isNew = true;
          fade(r.el, 0, 1);
          fade(r.line, 0, 1);
        }
      });
      /* a new row is uncovered by the next row below it that slides down */
      rowEls.forEach(function (r, i) {
        if (!r.isNew) return;
        for (var j = i + 1; j < rowEls.length; j++) {
          var n = rowEls[j];
          if (n.isNew) continue;
          if (n.slide && n.slide.x < 0) { n.covers.push({ el: r.el, y: r.y }); paintRow(n, n.slide.x); }
          break;
        }
      });
      /* a deleted row fades where it was; the next row that comes up covers it */
      if (!paged && !s.empty && !nowEmpty) {
        s.ids.forEach(function (id, i) {
          if (kept[id]) return;
          var old = s.rows[id], g = old.el, lt = relTop(list, rt), n = null;
          for (var j = i + 1; j < s.ids.length && !n; j++) rowEls.forEach(function (r) { if (r.id === s.ids[j]) n = r; });
          g.classList.add('is-ghost');
          g.removeAttribute('tabindex'); g.setAttribute('aria-hidden', 'true'); g.inert = true;
          g.style.transform = ''; g.style.clipPath = '';
          g.style.top = (old.y - lt).toFixed(2) + 'px';
          list.appendChild(g);
          ghosts.push(g);
          fade(g, old.op, 0, function () { dropGhost(g); });
          if (n && n.slide && n.slide.x > 0) { n.covers.push({ el: g, y: old.y - 1 }); paintRow(n, n.slide.x); }
        });
      }
      /* the list or the empty state arriving: it fades in */
      if (s.empty !== nowEmpty) fade(nowEmpty ? empty : list, 0, 1);
      /* the toolbar and Save path */
      tails.forEach(function (t, i) {
        var was = s.tails[i], x0 = t.sp && !t.sp.done ? t.sp.x : 0;
        if (!shown(t.el)) { if (t.sp) t.sp.jump(0); return; }
        if (was === null) { if (t.sp) t.sp.jump(0); fade(t.el, 0, 1); return; }
        if (!t.sp) {
          t.sp = M.spring({ token: 'makeRoom', value: 0,
            render: function (x) {
              t.el.style.transform = tyOf(x);
              if (!t.clips) return;
              listwrap.style.clipPath = x < -0.5 ? 'inset(-4px -4px ' + (-x).toFixed(2) + 'px -24px)' : '';     /* the room that has opened so far */
            },
            onRest: function () { t.el.style.transform = ''; tidy(t.el); if (t.clips) { listwrap.style.clipPath = ''; tidy(listwrap); } } });
        }
        if (t.sp.done) t.sp.v = 0;
        t.sp.x = was - (relTop(t.el, rt) - x0);                /* drawn where it was */
        t.sp.set(0, { token: 'makeRoom' });
      });
    }

    function rebuild() {
      if (editing) return;
      var snap = !M.instant && !M.reduced && !k.keyed() && shown(root) ? snapshot() : null;
      var live = snap && ctx.reflow ? ctx.reflow(build) : (build(), false);
      if (live) play(snap); else still();
    }
    function build() {
      var list0 = cams(), n = list0.length;
      var pages = Math.max(1, Math.ceil(n / ROWS_PER_PAGE));
      page = k.clamp(page, 0, pages - 1);
      shownPage = page;
      rowEls.forEach(function (r) {
        if (r.slide) { r.slide.stop(); r.slide = null; }
        if (r.line.parentNode) r.line.parentNode.removeChild(r.line);
        if (r.el.parentNode) r.el.parentNode.removeChild(r.el);
      });
      rowEls = [];
      var begin = page * ROWS_PER_PAGE, end = Math.min(n, begin + ROWS_PER_PAGE), before = ghosts[0] || null;
      for (var i = begin; i < end; i++) {
        var line = k.h('div', { 'class': 'cp-line', 'aria-hidden': 'true' });
        var el = buildRow(i, list0[i]);
        rowEls.push({ index: i, id: list0[i].id, el: el, line: line });
        list.insertBefore(line, before);                       /* ghosts stay last */
        list.insertBefore(el, before);
      }
      if (n) pager.setText((begin + 1) + '-' + end, 'of ' + n); else pager.setText('0 cameras');
      refresh();
    }

    function buildRow(i, cam) {
      var row = k.h('div', { 'class': 'cp-row', role: 'row', tabindex: '-1' }, [
        k.h('span', { 'class': 'cp-c0', text: camLabel(i) }),
        dragCell(i, 'arrive', 'cp-c1'),
        k.h('span', { 'class': 'cp-c2 dk-tnum', text: fmt(cam.aspect, 2) }),
        dragCell(i, 'bank', 'cp-c3')
      ]);
      row.addEventListener('click', function () { if (canEdit()) select(i); });
      row.addEventListener('dblclick', function (e) {
        if (e.target.closest && e.target.closest('.cp-cell')) return;
        view(i);
      });
      row.addEventListener('keydown', function (e) {
        if (e.target !== row || !canEdit()) return;
        var n = cams().length;
        if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); select(i); }
        else if (e.key === 'ArrowDown' && i + 1 < n) { e.preventDefault(); select(i + 1); focusRow(i + 1); }
        else if (e.key === 'ArrowUp' && i > 0) { e.preventDefault(); select(i - 1); focusRow(i - 1); }
        else if (e.key === 'Delete') { e.preventDefault(); select(i); del(); }
      });
      return row;
    }
    function focusRow(i) {
      for (var j = 0; j < rowEls.length; j++) if (rowEls[j].index === i) { try { rowEls[j].el.focus({ preventScroll: true }); } catch (e) { /* ignore */ } return; }
    }

    /* Plain-text drag cell (dev f::DragCell): drag left / right to change (Ctrl 0.1x, Shift 10x, Alt snaps),
     * click to type (Enter / Esc). One undo step per drag. */
    function dragCell(i, key, cls) {
      var spec = SPEC[key];
      var cam = cams()[i];
      var text = k.h('span', { 'class': 'cp-cell__text', text: fmt(cam[key], spec.dec) });
      var cell = k.h('span', { 'class': 'cp-cell dk-tnum ' + cls, role: 'gridcell', 'aria-label': (key === 'bank' ? 'Bank' : 'Arrive') + ', ' + camLabel(i) }, text);
      k.tooltip(cell, spec.tip);
      var entry = null;

      cell.addEventListener('pointerdown', function (e) {
        if (e.button !== 0 || entry || !canEdit()) return;
        var c0 = cams()[i]; if (!c0) return;
        e.preventDefault();
        select(i);
        var id = c0.id, value = c0[key], x0 = e.clientX, v0 = value, moved = false, started = false, m0 = mods(e);
        editing = { index: i, key: key };
        k.trackPointer(function (ev) {
          if (!moved && Math.abs(ev.clientX - x0) < 3) return;
          if (!moved) { moved = true; x0 = ev.clientX; v0 = value; k.hideTooltip(); }
          var m = mods(ev);
          if (m.key !== m0.key) { x0 = ev.clientX; v0 = value; m0 = m; }
          var f = m.fine ? 0.1 : m.fast ? 10 : 1;
          var v = v0 + (ev.clientX - x0) * spec.speed * f;
          if (m.alt && spec.snap) v = Math.round(v / spec.snap) * spec.snap;
          v = k.clamp(roundTo(v, spec.dec), spec.min, spec.max);
          if (v === value) return;
          if (!started) { started = true; store.set('cameras', cams().slice(), { history: true, label: 'Edit camera' }); }
          value = v;
          text.textContent = fmt(v, spec.dec);
          var patch = {}; patch[key] = v;
          store.actions.updateCamera(i, patch, { history: false });
        }, function (ev, cancelled) {
          editing = null;
          if (moved) {
            if (started && key === 'arrive') sortByArrive(id);
            rebuild();
          } else if (!cancelled) {
            openEntry();
          }
        });
      });

      function openEntry() {
        var c = cams()[i]; if (!c || entry) return;
        editing = { index: i, key: key, typing: true };
        k.hideTooltip();
        entry = k.h('input', { 'class': 'cp-entry dk-tnum', type: 'text', spellcheck: 'false', 'aria-label': cell.getAttribute('aria-label') });
        entry.value = fmt(c[key], spec.dec);
        cell.classList.add('is-typing');
        cell.appendChild(entry);
        entry.focus(); entry.select();
        entry.addEventListener('keydown', function (e) {
          e.stopPropagation();
          if (e.key === 'Enter') { e.preventDefault(); commit(); }
          else if (e.key === 'Escape') { e.preventDefault(); closeEntry(); }
        });
        entry.addEventListener('blur', commit);
        entry.addEventListener('pointerdown', function (e) { e.stopPropagation(); });
        entry.addEventListener('dblclick', function (e) { e.stopPropagation(); });
      }
      function closeEntry() {
        if (!entry) return;
        var en = entry; entry = null;
        cell.classList.remove('is-typing');
        if (en.parentNode) en.parentNode.removeChild(en);
        editing = null;
        rebuild();
      }
      function commit() {
        if (!entry) return;
        var v = parseNum(entry.value), c = cams()[i];
        var en = entry; entry = null;
        cell.classList.remove('is-typing');
        if (en.parentNode) en.parentNode.removeChild(en);
        editing = null;
        if (isFinite(v) && c && canEdit()) {
          v = k.clamp(roundTo(v, spec.dec), spec.min, spec.max);
          if (v !== c[key]) {
            var patch = {}; patch[key] = v;
            store.actions.updateCamera(i, patch);
            if (key === 'arrive') sortByArrive(c.id);
          }
        }
        rebuild();
      }
      return cell;
    }

    /* Selection, page text and enabled states, without rebuilding the rows. */
    function refresh() {
      var n = cams().length, s = validSel(), can = canEdit();
      rowEls.forEach(function (r) {
        var on = r.index === s;
        r.el.classList.toggle('is-selected', on);
        r.el.setAttribute('aria-selected', on ? 'true' : 'false');
        r.el.tabIndex = can ? (on || (s < 0 && r === rowEls[0]) ? 0 : -1) : -1;
      });
      root.classList.toggle('is-locked', !can);
      listwrap.classList.toggle('is-empty', !n);            /* no camera: the empty state instead of titles, rows and toolbar */
      selText.textContent = s >= 0 ? camLabel(s) : '';
      pager.setPrevDisabled(!can || page === 0);
      pager.setNextDisabled(!can || (page + 1) * ROWS_PER_PAGE >= n);
      clearBtn.setDisabled(!can || !n);
      undoBtn.setDisabled(!can || !store.canUndo());
      redoBtn.setDisabled(!can || !store.canRedo());
      seekBtn.setDisabled(!can || s < 0);
      replaceBtn.setDisabled(s < 0 || isPlaying() || isLocked());   /* dev: !camera_count || playing || locked */
      deleteBtn.setDisabled(!can || s < 0);
      saveBtn.setDisabled(!can || !n);                      /* nothing to save without a camera */
    }

    /* Show the page that holds the selected camera (dev: follows the selection when it changes or the list grows). */
    function followSelection() {
      var s = validSel();
      if (s < 0) return false;
      var p = Math.floor(s / ROWS_PER_PAGE);
      if (p !== page) { page = p; return true; }
      return false;
    }

    store.subscribe('cameras', function () { if (!editing) { followSelection(); rebuild(); } });
    store.subscribe('selectedCamera', function () { if (editing) return; if (followSelection()) rebuild(); else refresh(); });
    store.subscribe('replay', function () { if (!editing) refresh(); });
    store.subscribe('recording', function () { if (!editing) refresh(); });
    store.subscribe('bone.preview', function () { if (!editing) refresh(); });   /* drawers/bone.js: live Attach here preview */
    store.subscribe('history', function () { if (!editing) refresh(); });

    /* Ctrl+Z undoes, Ctrl+Y / Ctrl+Shift+Z redoes a shot edit (USER_GUIDE "In-game input and default keys").
     * Text fields keep their own shortcuts; a handler that already took the key wins. */
    document.addEventListener('keydown', function (e) {
      if (e.defaultPrevented || !(e.ctrlKey || e.metaKey) || e.altKey) return;
      var t = e.target, tag = t && t.tagName;
      if (tag === 'INPUT' || tag === 'TEXTAREA' || (t && t.isContentEditable)) return;
      var key = (e.key || '').toLowerCase();
      var isUndo = key === 'z' && !e.shiftKey, isRedo = key === 'y' || (key === 'z' && e.shiftKey);
      if (!isUndo && !isRedo) return;
      var loc = ctx.location && ctx.location();
      if (loc && loc.hidden) return;
      e.preventDefault();
      if (!canEdit()) return;
      if (isUndo ? store.undo() : store.redo()) afterHistory();
    });

    followSelection();
    rebuild();
  }
})();
