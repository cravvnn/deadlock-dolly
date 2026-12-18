/* Dolly overlay prototype - layout.js : the customization engine
 *
 * Kara: "you can collapse each section, drag each section out of the drawer and around the screen (it stays when
 * its drawer closes, you can hide it yourself), rearrange sections inside a drawer and between drawers, and
 * rearrange the drawers too. Make the overlay as personally customisable as you can."
 *
 * Model
 *   drawers  : Dolly.registerDrawer({ id, title, icon, side, columns })
 *   sections : Dolly.registerSection({ id, drawer, column, order, title, info, render(bodyEl, ctx) })
 *   A section's DOM is built ONCE (render is called once) and then only moved between drawer columns, floating
 *   panels and a hidden holder, so it keeps its state wherever it goes.
 *
 * Modes (OVERLAY-SPEC A1, 12-11): 'replay' (the top rail) and 'stage' (the side edges). Each mode has its own layout,
 * saved under 'dolly-proto-layout-v2-<mode>' (the v1 key is not read any more). A drawer lists the modes it is in
 * (registerDrawer modes, default ['replay']); a section belongs to the modes of its home drawer. In a mode's layout a
 * section of that mode can be anywhere in that mode's drawers, floating or hidden; every other section stays docked
 * at home (its drawer is not on the rail, so it is not shown). An action pill (registerDrawer action) is a rail pill
 * with no drawer: a click runs the action (Stage, Dolly). layout.setMode(mode) shows the other layout at once
 * (js/mode.js plays the switch around it).
 *
 * Layout state (saved in localStorage 'dolly-proto-layout-v2-<mode>'):
 *   docks    { drawerId: [[sectionIds of column 0], [column 1]] }   order = top to bottom
 *   floats   { sectionId: { x, y } }       floating panels (screen px)
 *   floatZ   [sectionIds]                  stacking order of floating panels, last on top
 *   hidden   { sectionId: true }           hidden sections keep their place (docked or floating)
 *   collapsed{ sectionId: true }
 *   rail     { left: [drawerIds], right: [drawerIds] }
 *   locked   bool                          nothing can be dragged while locked
 *   Every registered section is in exactly one dock column or in floats (normalize() enforces it).
 *
 * Rendering rule for a drawer column: visible sections joined by exactly one Divider, plus one Divider after the
 * last section (Kara's final drawers end each column with a divider above the handle). Columns without visible
 * sections are not shown; the drawer is 400 px wide per shown column (2 columns = 810). A drawer with nothing in it
 * shows a dashed drop zone "Drag a section here".
 *
 * Section header (UX3, 12-10 spec section 7): [grip in the left gutter] [title][info] ...... docked [Pop out][Collapse],
 * floating [Collapse][x = Return]; no More and no Hide tool (the section menu, with Hide in it, opens with the right
 * mouse button on the title row, a click on the grip or the Menu key). The tools are real 24 x 24 buttons; the title
 * row itself still collapses on a click and moves the section on a drag. Docked, a drag starts only from the title
 * row or the grip; a floating panel is taken from anywhere that is not a control. Grip and tools show only while the
 * pointer is on or near the title row, while it has focus or while its menu is open (css/overlay.css).
 */
(function () {
  'use strict';
  var Dolly = window.Dolly = window.Dolly || {};
  var kit = Dolly.kit, h = kit.h;

  var KEY_V2 = 'dolly-bar-layout-', MODE_KEY = 'dolly-bar-mode', MODES = ['replay', 'stage'];
  var mode = 'replay';
  /* Kara's new layout (UX5-SPEC 10.1 / 10.2, OVERLAY-SPEC A2 / A3): where each mode's drawers sit by default.
   * A registered drawer of a mode that is not listed here goes to the end of its side. */
  var DEFAULT_RAIL = {
    /* Kara 12-18 "change orders around (everywhere)" / "didnt i just told you to move their orders???": the camera window
     * button comes before Export in both modes, so Export is the last button on the right */
    replay: { left: ['camera', 'follow', 'bone', 'look', 'campaths'], right: ['stage', 'settings', 'viewport', 'export'] },
    stage: { left: ['scene', 'library', 'weather', 'fx', 'rig'], right: ['dolly', 'settings', 'viewport', 'export'] }
  };
  function keyOf(m) { return KEY_V2 + m; }
  var DRAG_THRESHOLD = 4;      // px before a press on a title row / pill becomes a drag
  var SPRING_MS = 500;         // hold a dragged section over a closed pill this long and its drawer springs open (GNOME tab bar, Atlassian: 500 ms)
  var SNAP = 8;                // magnet distance for floating panels
  var KEEP = 40;               // keep at least this much of a floating panel on screen
  var COL_W = 360, COL_GAP = 50, PAD = 20, FLOAT_W = 400;

  /* id maps without a prototype, so ids from a damaged saved layout ("constructor", "__proto__") never match */
  var drawerDefs = [], drawerById = Object.create(null);
  var sectionDefs = [], sectionById = Object.create(null);
  var S = Object.create(null);                // runtime per section: { def, el, trow, wrap, body, grip, tools, floatEl, ctx, moveFns, lastLoc, menu }
  var state = null, defaultJSON = null;
  var stage = null, floatLayer = null, holder = null;
  var press = null, drag = null;
  var listeners = {};
  var inited = false;

  var layout = Dolly.layout = {};
  /* the key of the layout on screen (the current mode's); all of them, and the key of the saved mode */
  Object.defineProperty(layout, 'storageKey', { get: function () { return keyOf(mode); }, enumerable: true });
  layout.storageKeys = MODES.map(keyOf);
  layout.modeKey = MODE_KEY;
  layout.modes = MODES.slice();

  /* ================================================================== registration */
  Dolly.registerDrawer = function (d) {
    if (!d || !d.id) throw new Error('Dolly.registerDrawer: id is required');
    if (drawerById[d.id]) throw new Error('Dolly.registerDrawer: duplicate drawer id "' + d.id + '"');
    if (inited) throw new Error('Dolly.registerDrawer: register drawers before the app starts (script order)');
    var modes = Array.isArray(d.modes) ? d.modes.filter(function (m) { return MODES.indexOf(m) >= 0; }) : [];
    var action = typeof d.action === 'function' ? d.action : null;
    var def = { id: d.id, title: d.title || d.id, icon: d.icon || d.id, side: d.side === 'right' ? 'right' : 'left', columns: action ? 0 : d.columns === 2 ? 2 : 1,
      modes: modes.length ? modes : ['replay'], action: action };
    drawerDefs.push(def);
    drawerById[def.id] = def;
    return def;
  };

  Dolly.registerSection = function (s) {
    if (!s || !s.id || !s.drawer) throw new Error('Dolly.registerSection: id and drawer are required');
    if (sectionById[s.id]) throw new Error('Dolly.registerSection: duplicate section id "' + s.id + '"');
    if (inited) throw new Error('Dolly.registerSection: register sections before the app starts (script order)');
    if (typeof s.render !== 'function') throw new Error('Dolly.registerSection: "' + s.id + '" needs render(bodyEl, ctx)');
    var def = {
      id: s.id, drawer: s.drawer, column: s.column ? 1 : 0, order: typeof s.order === 'number' ? s.order : 0,
      title: s.title || s.id, info: s.info || null,
      collapsed: s.collapsed === true, render: s.render, seq: sectionDefs.length
    };
    sectionDefs.push(def);
    sectionById[def.id] = def;
    return def;
  };

  /* ================================================================== events */
  function emit(type, payload) {
    (listeners[type] || []).slice().forEach(function (fn) { try { fn(payload); } catch (e) { console.error(e); } });
  }
  layout.on = function (type, fn) {
    (listeners[type] = listeners[type] || []).push(fn);
    return function () { var l = listeners[type], i = l.indexOf(fn); if (i >= 0) l.splice(i, 1); };
  };

  /* ================================================================== state */
  function byOrder(a, b) { return a.order - b.order || a.seq - b.seq; }
  function emptyDocks() {
    var d = {};
    drawerDefs.forEach(function (dd) { d[dd.id] = []; for (var i = 0; i < dd.columns; i++) d[dd.id].push([]); });
    return d;
  }
  /* modes: is the drawer / the section (by its home drawer) in mode m (default: the current one)? */
  function drawerIn(did, m) { var d = drawerById[did]; return !!d && d.modes.indexOf(m || mode) >= 0; }
  function sectionIn(sid, m) { return !!sectionById[sid] && drawerIn(sectionById[sid].drawer, m); }
  function isAction(did) { return !!(drawerById[did] && drawerById[did].action); }
  function edgesOn() { return mode === 'stage'; }
  /* the side a drawer of the current mode has by default */
  function defaultSide(did) {
    var t = DEFAULT_RAIL[mode] || {};
    if ((t.left || []).indexOf(did) >= 0) return 'left';
    if ((t.right || []).indexOf(did) >= 0) return 'right';
    return drawerById[did].side;
  }
  function defaultRail() {
    var r = { left: [], right: [] }, seen = {}, t = DEFAULT_RAIL[mode] || {};
    ['left', 'right'].forEach(function (side) {
      (t[side] || []).forEach(function (id) { if (drawerIn(id) && !seen[id]) { seen[id] = true; r[side].push(id); } });
    });
    drawerDefs.forEach(function (d) { if (drawerIn(d.id) && !seen[d.id]) { seen[d.id] = true; r[d.side].push(d.id); } });
    return r;
  }
  function homeOf(id) {
    var s = sectionById[id];
    return { drawer: s.drawer, column: Math.min(s.column, drawerById[s.drawer].columns - 1) };
  }
  function defaultState() {
    var st = { docks: emptyDocks(), floats: {}, floatZ: [], hidden: {}, collapsed: {}, rail: { left: [], right: [] }, locked: false };
    sectionDefs.slice().sort(byOrder).forEach(function (s) { var hm = homeOf(s.id); st.docks[hm.drawer][hm.column].push(s.id); });
    /* a section registered with collapsed: true starts collapsed (Weather's Lens, OVERLAY-SPEC B3) */
    sectionDefs.forEach(function (s) { if (s.collapsed === true) st.collapsed[s.id] = true; });
    st.rail = defaultRail();
    return st;
  }
  function toSet(v) {
    var o = Object.create(null);
    if (Array.isArray(v)) v.forEach(function (id) { o[id] = true; });
    else if (v && typeof v === 'object') Object.keys(v).forEach(function (id) { if (v[id]) o[id] = true; });
    return o;
  }
  /* Repair anything: unknown ids dropped, duplicates removed (first wins), missing sections / drawers go home. */
  function arr(v) { return Array.isArray(v) ? v : []; }
  function obj(v) { return v && typeof v === 'object' && !Array.isArray(v) ? v : {}; }
  function normalize(st) {
    st = obj(st);
    var out = { docks: emptyDocks(), floats: {}, floatZ: [], hidden: {}, collapsed: {}, rail: { left: [], right: [] }, locked: st.locked === true, railV: 2 };
    var placed = {};
    var docks = obj(st.docks);
    drawerDefs.forEach(function (d) {
      var cols = arr(docks[d.id]);
      for (var c = 0; c < cols.length; c++) {
        var target = out.docks[d.id][Math.min(c, d.columns - 1)];
        /* a section of this mode may sit in any drawer of this mode; any other section only at home */
        arr(cols[c]).forEach(function (id) {
          if (typeof id !== 'string' || !sectionById[id] || placed[id]) return;
          if (sectionById[id].drawer !== d.id && !(drawerIn(d.id) && sectionIn(id))) return;
          placed[id] = true; target.push(id);
        });
      }
    });
    var floats = obj(st.floats);
    arr(st.floatZ).concat(Object.keys(floats)).forEach(function (id) {
      var p = typeof id === 'string' && Object.prototype.hasOwnProperty.call(floats, id) ? floats[id] : null;
      if (!p || typeof p !== 'object' || !sectionById[id] || placed[id] || !sectionIn(id)) return;
      placed[id] = true;
      out.floats[id] = { x: Math.round(isFinite(+p.x) ? +p.x : 0), y: Math.round(isFinite(+p.y) ? +p.y : 0) };
      out.floatZ.push(id);
    });
    sectionDefs.slice().sort(byOrder).forEach(function (s) {
      if (placed[s.id]) return;
      var hm = homeOf(s.id);
      out.docks[hm.drawer][hm.column].push(s.id);
      placed[s.id] = true;
    });
    var hid = toSet(st.hidden), col = toSet(st.collapsed);
    sectionDefs.forEach(function (s) { if (hid[s.id] === true && sectionIn(s.id)) out.hidden[s.id] = true; if (col[s.id] === true) out.collapsed[s.id] = true; });
    var seen = {}, rl = obj(st.rail);
    ['left', 'right'].forEach(function (side) {
      arr(rl[side]).forEach(function (id) { if (typeof id === 'string' && drawerById[id] && drawerIn(id) && !seen[id]) { seen[id] = true; out.rail[side].push(id); } });
    });
    /* a drawer missing from a saved rail goes back to its side, in the order of the mode's default rail */
    var dr = defaultRail();
    dr.left.concat(dr.right).concat(drawerDefs.map(function (d) { return d.id; })).forEach(function (id) {
      if (drawerIn(id) && !seen[id]) { seen[id] = true; out.rail[defaultSide(id)].push(id); }
    });
    /* a rail saved before 12-18 evening had the camera window after Export: it moves to just before Export, once (a
     * rail saved since says railV 2 and keeps whatever order was chosen) */
    if (st.railV !== 2) ['left', 'right'].forEach(function (side) {
      var l = out.rail[side], v = l.indexOf('viewport'), x = l.indexOf('export');
      if (v > x && x >= 0) { l.splice(v, 1); l.splice(x, 0, 'viewport'); }
    });
    return out;
  }
  function serializeOf(st) { var keep = state; state = st; try { return serialize(); } finally { state = keep; } }
  function serialize() {
    var docks = {};
    drawerDefs.forEach(function (d) { docks[d.id] = state.docks[d.id].map(function (c) { return c.slice(); }); });
    var floats = {};
    state.floatZ.forEach(function (id) { floats[id] = { x: state.floats[id].x, y: state.floats[id].y }; });
    return {
      v: 1,
      railV: 2,
      docks: docks,
      floats: floats,
      floatZ: state.floatZ.slice(),
      hidden: sectionDefs.filter(function (s) { return state.hidden[s.id]; }).map(function (s) { return s.id; }),
      collapsed: sectionDefs.filter(function (s) { return state.collapsed[s.id]; }).map(function (s) { return s.id; }),
      rail: { left: state.rail.left.slice(), right: state.rail.right.slice() },
      locked: !!state.locked
    };
  }
  function save() {
    if (!state) return;
    try { window.localStorage.setItem(keyOf(mode), JSON.stringify(serialize())); } catch (e) { /* storage unavailable */ }
  }
  function readSaved() {
    try { var t = window.localStorage.getItem(keyOf(mode)); return t ? JSON.parse(t) : null; } catch (e) { return null; }
  }
  function visibleIn(ids) { return ids.filter(function (id) { return !state.hidden[id]; }); }

  /* ================================================================== sections */
  /* A header tool: a real 24 x 24 filled button (like Kara's ‹ › buttons) with a white 16 px icon, a tooltip and an
   * aria-label. A press on it never reaches the title row, so it never starts a drag and never collapses. */
  function tool(kind, iconName, tip, label, onClick) {
    var b = h('button', { type: 'button', 'class': 'dl-tool dl-tool--' + kind, 'aria-label': label }, kit.icon(iconName));
    kit.tooltip(b, tip);
    b.addEventListener('pointerdown', function (e) { e.stopPropagation(); });
    b.addEventListener('click', function (e) { e.stopPropagation(); onClick(e, b); });
    return b;
  }
  /* The grip and the tools of a section wait --t-reveal-delay before they appear (css/overlay.css), so a pointer
   * crossing a drawer does not flash every header. Once the pointer has stayed that long on one title row, the next
   * ones show theirs without the wait (body.dl-warm), until it has been off every section for --t-tip-warm.
   * Both times are read from the CSS tokens; the timers run on the motion clock. */
  var warm = { inT: null, outT: null, delay: null, hold: null };
  function cssMs(name, fallback) {
    var v = parseFloat(getComputedStyle(document.documentElement).getPropertyValue(name));
    return isFinite(v) ? v : fallback;
  }
  function revealEnter() {
    if (warm.delay === null) { warm.delay = cssMs('--t-reveal-delay', 120); warm.hold = cssMs('--t-tip-warm', 300); }
    if (warm.outT) { warm.outT.cancel(); warm.outT = null; }
    if (warm.inT || document.body.classList.contains('dl-warm')) return;
    warm.inT = Dolly.motion.after(warm.delay / 1000, function () { warm.inT = null; document.body.classList.add('dl-warm'); });
  }
  function revealLeave() {
    if (warm.inT) { warm.inT.cancel(); warm.inT = null; }
    if (warm.outT || !document.body.classList.contains('dl-warm')) return;
    warm.outT = Dolly.motion.after(warm.hold / 1000, function () { warm.outT = null; document.body.classList.remove('dl-warm'); });
  }
  /* Grip and tools through a landing. Held or flying, a section shows them (the carrier rule, css/overlay.css). Put
   * back into its drawer or panel it is a new node to the style engine: nothing transitions, and :hover is not known
   * again until the browser has hit-tested the resting pointer, a frame or two later. So under the pointer they
   * blinked off and on after every drop, and away from it they were cut off. The landed section keeps them on for
   * TOOLS_HOLD (.is-hover, the same rule as :hover); after that :hover holds them if the pointer is there, or they
   * fade out over --t-reveal-out like after any hover. Not with motion.instant (nothing flies, the self test). */
  var TOOLS_HOLD = 0.12;
  function holdTools(rt) {
    var el = rt.el;
    if (Dolly.motion.instant) return;
    if (rt.toolsT) rt.toolsT.cancel();                             /* landed again within the hold: from now */
    else if (el.classList.contains('is-hover')) return;            /* the hook is someone else's (a demo state) */
    el.classList.add('is-hover');
    rt.toolsT = Dolly.motion.after(TOOLS_HOLD, function () { rt.toolsT = null; el.classList.remove('is-hover'); });
  }
  function dropTools(rt) {
    if (rt.toolsT) { rt.toolsT.cancel(); rt.toolsT = null; }
    rt.el.classList.remove('is-hover');
  }
  function syncCollapseTool(rt, on) {
    var b = rt.tools.collapse;
    if (b._dlCollapsed === on) return;
    b._dlCollapsed = on;
    b.replaceChild(kit.icon(on ? 'chevron-right-16' : 'chevron-down'), b.firstChild);
    b.setTooltip(on ? 'Expand' : 'Collapse');
    b.setAttribute('aria-label', (on ? 'Expand ' : 'Collapse ') + rt.def.title);
    b.setAttribute('aria-expanded', String(!on));
  }

  function buildSection(def) {
    var trow = kit.sectionTitle({ title: def.title, info: def.info });
    trow.classList.add('dl-trow');
    trow.setAttribute('tabindex', '0');
    trow.setAttribute('role', 'button');
    trow.setAttribute('aria-expanded', 'true');
    trow.setAttribute('aria-label', def.title);
    var home = drawerById[def.drawer];
    /* The grip: a 14 x 24 button in the left gutter. Press and move = drag; a click (pointer: in onUp, keyboard:
     * Enter / Space here) opens the section menu, the non-drag way to move it (WCAG 2.5.7). */
    var grip = h('button', { type: 'button', 'class': 'dl-grip', 'aria-label': 'Move ' + def.title, 'aria-haspopup': 'menu', 'aria-expanded': 'false' }, kit.icon('grip'));
    kit.tooltip(grip, 'Drag to move');
    grip.addEventListener('click', function (e) { e.stopPropagation(); if (e.detail === 0) toggleSectionMenu(def.id, grip, e); });
    trow.insertBefore(grip, trow.firstChild);
    var tools = {
      collapse: tool('collapse', 'chevron-down', 'Collapse', 'Collapse ' + def.title, function (e) { setCollapsed(def.id, !state.collapsed[def.id], !(e && e.detail === 0)); }),   /* detail 0 = pressed with the keyboard: at once */
      popout: tool('popout', 'pop-out', 'Pop out as a floating panel', 'Pop out ' + def.title + ' as a floating panel', function () { layout.popOut(def.id); }),
      ret: tool('return', 'close', 'Return to ' + home.title, 'Return ' + def.title + ' to ' + home.title, function () { layout.returnHome(def.id); })
    };
    tools.collapse.setAttribute('aria-expanded', 'true');
    /* CSS decides which of them exist where: docked = Pop out, Collapse; floating = Collapse, then an x that sends
     * the panel back to its drawer; locked = Collapse only. (Kara, 12-10: no three-dot button and no Hide button.
     * The section menu, with Hide in it, opens with the right mouse button on the title row or a click on the grip.) */
    trow.appendChild(h('span', { 'class': 'dl-tools' }, [tools.popout, tools.collapse, tools.ret]));
    var body = h('div', { 'class': 'dl-body' });
    var wrap = h('div', { 'class': 'dl-bodywrap' }, body);
    var el = h('section', { 'class': 'dl-section', 'data-section-id': def.id, 'aria-label': def.title }, [trow, wrap]);
    var rt = { def: def, el: el, trow: trow, wrap: wrap, body: body, grip: grip, tools: tools, floatEl: null, moveFns: [], lastLoc: null, menu: null, menuAnchor: null };
    S[def.id] = rt;

    var ctx = {
      id: def.id,
      el: el,
      body: body,
      store: Dolly.store,
      kit: kit,
      toast: kit.toast,
      onMove: function (fn) { rt.moveFns.push(fn); },
      location: function () { return layout.locate(def.id); },
      isCollapsed: function () { return !!(state && state.collapsed[def.id]); },
      reflow: function (fn) { return reflowSection(def.id, fn); },    /* UX5 controls builder: the hook for a section that changes its own height (see reflowSection) */
      /* OVERLAY-SPEC B1 (O12): a section whose title follows its content (the Scene inspector shows the selected
       * object's name). The menus keep the registered title. setInfo(text | null): the info icon's text, or none. */
      setTitle: function (t) {
        t = String(t);
        trow.setTitle(t);
        trow.setAttribute('aria-label', t);
        el.setAttribute('aria-label', t);
        if (rt.floatEl) rt.floatEl.setAttribute('aria-label', t);
      },
      title: function () { return trow.titleEl.textContent; },
      /* Kara 12-18 (Rig): what a title row shows on its right: a summary ("3 posed"), a reset icon, a small control
       * (Idle | Bind). A press on a control in it never drags or collapses the section. setAside([nodes]).
       * Kara 12-18 "make it reset closer to collapse" / "text too": it stands among the tools, right before Collapse (4 px,
       * the tools' gap); the Pop out tool that shows on hover comes before it, so nothing moves under the pointer. */
      setAside: function (nodes) {
        var a = rt.aside;
        if (!a) {
          a = rt.aside = h('span', { 'class': 'dl-aside' });
          var tl = trow.querySelector('.dl-tools');
          tl.insertBefore(a, tl.querySelector('.dl-tool--collapse'));
          var own = function (e) { if (e.target.closest && e.target.closest('button, input, select, [tabindex]')) e.stopPropagation(); };
          a.addEventListener('pointerdown', own);
          a.addEventListener('click', own);
          a.addEventListener('keydown', own);
        }
        while (a.firstChild) a.removeChild(a.firstChild);
        (nodes || []).forEach(function (n) { if (n) a.appendChild(n); });
      },
      setInfo: function (t) {
        var info = trow.infoEl;
        if (!info) return;
        info.style.display = t ? '' : 'none';
        if (t) { info.setTooltip(t); info.setAttribute('aria-label', t); }
      }
    };
    rt.ctx = ctx;
    holder.appendChild(el);
    try { def.render(body, ctx); }
    catch (e) {
      console.error('Section "' + def.id + '" failed to render', e);
      body.appendChild(h('div', { 'class': 'dl-stub', text: 'Render error in ' + def.id + ': ' + e.message }));
    }

    trow.addEventListener('pointerenter', function (e) { if (e.pointerType !== 'touch') revealEnter(); });
    trow.addEventListener('pointerleave', function (e) { if (e.pointerType !== 'touch') revealLeave(); });
    trow.addEventListener('pointerdown', function (e) { onSectionPointerDown(e, def.id); });
    trow.addEventListener('keydown', function (e) {
      if (e.target !== trow) return;
      if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); setCollapsed(def.id, !state.collapsed[def.id], false); }   /* the keyboard: at once */
    });
    return rt;
  }

  function floatPanel(id) {
    var rt = S[id];
    if (!rt.floatEl) {
      rt.floatEl = h('div', { 'class': 'dl-float', 'data-float': id, role: 'group', 'aria-label': rt.def.title });
      rt.floatEl.addEventListener('pointerdown', function () { Dolly.rail.lower(); bringToFront(id); }, true);
      rt.floatEl.addEventListener('pointerdown', function (e) { onFloatPointerDown(e, id); });
    }
    return rt.floatEl;
  }
  function bringToFront(id) {
    var i = state.floatZ.indexOf(id);
    if (i < 0 || i === state.floatZ.length - 1) return;
    state.floatZ.splice(i, 1);
    state.floatZ.push(id);
    applyZ();
    save();
  }
  function applyZ() {
    state.floatZ.forEach(function (fid, z) { var f = S[fid].floatEl; if (f) f.style.zIndex = String(z + 1); });
  }

  /* ---------------------------------------------------------------- collapse */
  /* The body's height rides one spring per section (tokens: collapse to close, expand to open; the height is the
   * allowed exception to "only transform and opacity", the content below really has to move). The logical state
   * (class, inert, aria, icon) changes at once; the height goes from what is on screen, so a second click mid-way
   * turns it around where it is, at the speed it has. Walls at 0 and at the natural height. The tool's chevron is
   * already the icon of the new state and turns into place with the height. At rest: no inline height, no
   * transform. Reduced motion, a section that is not on screen, and the keyboard: at once. */
  function paintChevron(rt, deg) {
    var svg = rt.tools.collapse.firstChild;
    if (svg && svg.style) svg.style.transform = deg ? 'rotate(' + (Math.round(deg * 10) / 10) + 'deg)' : '';
  }
  function collapseRest(rt) {
    rt.wrap.classList.remove('is-animating');
    rt.wrap.style.height = '';
    paintChevron(rt, 0);
    if (!rt.animating) return;
    rt.animating = false;
    if (drag && drag.kind === 'section') { markStale(drag); sectionDragMove(drag.lastX, drag.lastY); }
  }
  function applyCollapsed(id, animate) {
    var rt = S[id], on = !!state.collapsed[id], wrap = rt.wrap;
    rt.trow.setAttribute('aria-expanded', String(!on));
    syncCollapseTool(rt, on);
    var cur = rt.el.classList.contains('is-collapsed');
    if (cur === on && !rt.animating) return;
    /* collapsing makes the body inert: let a focused control (an open typing entry) commit first */
    var act = document.activeElement;
    if (on && act && act !== document.body && wrap.contains(act) && act.blur) act.blur();
    var canAnimate = animate && !Dolly.motion.reduced && rt.el.getClientRects().length > 0;
    var from = canAnimate ? wrap.getBoundingClientRect().height : 0;
    rt.el.classList.toggle('is-collapsed', on);
    wrap.inert = on;
    if (!canAnimate) {
      if (rt.hs) rt.hs.stop();
      rt.animating = false;
      collapseRest(rt);
      return;
    }
    var full = rt.body.getBoundingClientRect().height;
    if (!rt.hs) {
      rt.hs = Dolly.motion.spring({ token: 'collapse', value: from, kind: 'px', min: 0,
        render: function (x) {
          if (!rt.animating) return;
          wrap.style.height = Math.round(x) + 'px';           /* whole pixels: the sections below never sit on half a pixel */
          var f = rt.full > 0 ? Math.min(Math.max(x / rt.full, 0), 1) : 0;
          paintChevron(rt, rt.el.classList.contains('is-collapsed') ? 90 * f : -90 * (1 - f));
        },
        onRest: function () { collapseRest(rt); } });
    }
    rt.full = full;
    rt.hs.walls(0, full);
    if (!rt.animating) { rt.hs.x = from; rt.hs.v = 0; }           /* a spring that is already moving keeps x and v */
    rt.animating = true;
    wrap.classList.add('is-animating');
    wrap.style.height = Math.round(from) + 'px';
    rt.hs.set(on ? 0 : full, { token: on ? 'collapse' : 'expand' });
    rt.hs.kick(Dolly.motion.tokens[on ? 'collapse' : 'expand'].kick);     /* the click's push: the first frame already moves */
  }
  function toggleCollapsed(id) { setCollapsed(id, !state.collapsed[id], true); }
  function setCollapsed(id, on, animate) {
    if (!sectionById[id]) return false;
    if (landing && landing.id === id) finishLanding();   /* its slot must have its real height */
    if (on) state.collapsed[id] = true; else delete state.collapsed[id];
    applyCollapsed(id, animate !== false);
    save();
    emit('change', 'collapse');
    return true;
  }

  /* ================================================================== mount (state -> DOM) */
  function syncChildren(parent, nodes) {
    for (var i = 0; i < nodes.length; i++) {
      if (parent.children[i] !== nodes[i]) parent.insertBefore(nodes[i], parent.children[i] || null);
    }
    while (parent.children.length > nodes.length) parent.removeChild(parent.lastElementChild);
  }
  function mountDrawer(did) {
    var it = Dolly.rail.item(did), cols = state.docks[did];
    var revealed = !!(drag && drag.kind === 'section' && drag.reveal === did);
    var anyVisible = cols.some(function (ids) { return visibleIn(ids).length > 0; });
    var shown = 0;
    cols.forEach(function (ids, c) {
      /* .dl-keep children (a spacer or the extra divider of a drag, a shrinking spacer) stay at the end */
      var colEl = it.colEls[c], vis = visibleIn(ids), nodes = [], pool = [], keep = [];
      for (var k = 0; k < colEl.children.length; k++) {
        var ch = colEl.children[k];
        if (ch.classList.contains('dl-keep')) keep.push(ch);
        else if (ch.classList.contains('dl-divider')) pool.push(ch);
      }
      var divider = function (kind) {
        var d = pool.shift() || h('div', { role: 'separator' });
        d.className = 'dk-divider dl-divider is-' + kind;
        return d;
      };
      vis.forEach(function (id, i) { if (i) nodes.push(divider('sep')); nodes.push(nodeFor(id)); });
      if (vis.length) nodes.push(divider('end'));
      else if ((c === 0 && !anyVisible) || revealed) nodes.push(it.empties[c]);
      syncChildren(colEl, nodes.concat(keep));
      var show = nodes.length > 0;
      colEl.classList.toggle('is-hidden', !show);
      colEl.style.order = vis.length ? String(c) : String(10 + c);   // revealed empty columns sit after the filled ones
      if (show) shown++;
    });
    var n = Math.max(1, shown);
    setDrawerWidth(did, PAD * 2 + n * COL_W + (n - 1) * COL_GAP);
    it.drawer.classList.toggle('is-empty', !anyVisible);
  }
  /* A drawer gets wider or narrower when its second column shows or goes. UX5: the card used to take the new width
   * in one frame while the pills beside it glided. Now the slot takes the new width at once (rail.setWidth), so the
   * neighbours start in this frame, and the card's edge goes with them on the same spring: wider = the new box is
   * there and is clipped by what is still to come; narrower = it is clipped first and takes the width at rest. Only
   * clip-path and transforms change; all are gone at rest. Where the edge that moves is:
   *   top rail, left group: the right edge (the box is clipped from the right; the handle's icon stays in the middle
   *     of what is seen);
   *   top rail, right group: the left edge, mirrored (clipped from the left; the columns ride with that edge, so the
   *     first column comes and goes with it as it does on the left rail; the icon in the middle);
   *   Stage side edges: the inner edge (the card is held at the wider width and clipped from its inner side; the
   *     handle strip rides with that edge; on the right edge the columns ride with it too). No pill moves sideways.
   * (fixer 12-11: on the right group and on the side edges the width still changed in one frame, 410 px.) */
  var widthS = Object.create(null), handleR = null;
  function clearWidthPaint(it, kind) {
    var icon = it.handle.querySelector('svg');
    if (kind === 'top') { it.drawer.style.clipPath = ''; it.cols.style.transform = ''; if (icon) icon.style.transform = ''; }
    else if (kind === 'edge') { it.card.style.clipPath = ''; it.card.style.width = ''; it.cols.style.transform = ''; it.handle.style.transform = ''; }
  }
  function paintWidth(did, cut, box) {
    var R = Dolly.rail, it = R.item(did), icon = it.handle.querySelector('svg'), right = R.sideOf(did) === 'right', kind = edgesOn() ? 'edge' : 'top';
    cut = cut > 0.01 ? Math.round(cut * 100) / 100 : 0;
    /* on a side edge the card is held at the wider box for as long as the spring runs (the box of the top rail is
     * the drawer's own width, set by setDrawerWidth) */
    var hold = kind === 'edge' && box > 0 && Math.abs(box - R.widthOf(did)) >= 0.5;
    if (it.wipe && it.wipe !== kind) clearWidthPaint(it, it.wipe);
    it.wipe = cut || hold ? kind : null;
    if (!cut && !hold) { clearWidthPaint(it, kind); return; }
    if (handleR === null) handleR = parseFloat(window.getComputedStyle(it.handle).borderBottomRightRadius) || 0;
    if (kind === 'top') {
      it.drawer.style.clipPath = right ? 'inset(-50px -50px 0 ' + cut + 'px round 0 0 0 ' + handleR + 'px)' : 'inset(-50px ' + cut + 'px 0 -50px round 0 0 ' + handleR + 'px 0)';
      it.cols.style.transform = right ? 'translate3d(' + cut + 'px,0,0)' : '';
      if (icon) icon.style.transform = 'translate3d(' + (right ? cut / 2 : -cut / 2) + 'px,0,0)';
      return;
    }
    it.card.style.width = box + 'px';
    it.card.style.clipPath = right ? 'inset(-50px -50px -50px ' + cut + 'px)' : 'inset(-50px ' + cut + 'px -50px -50px)';
    it.cols.style.transform = right ? 'translate3d(' + cut + 'px,0,0)' : '';
    it.handle.style.transform = 'translate3d(' + (right ? cut : -cut) + 'px,0,0)';
  }
  function setDrawerWidth(did, w) {
    var R = Dolly.rail, it = R.item(did), s = widthS[did], dom = parseFloat(it.drawer.style.width) || 0;
    var cut = s && !s.done ? Math.max(0, s.x) : 0, seen = dom - cut;
    R.setWidth(did, w);
    var live = dom > 0 && R.isOpen(did) && !M.instant && !M.reduced && !stage.classList.contains('no-anim');
    if (!live || (Math.abs(w - seen) < 0.5 && !cut)) {
      if (s) { s.stop(); s.x = s.to = 0; }
      it.drawer.style.width = w + 'px';
      paintWidth(did, 0);
      return;
    }
    if (!s) {
      s = widthS[did] = M.spring({ token: 'makeRoom', value: 0, min: 0, render: function (x) { paintWidth(did, x, s.box); } });
      s.onRest = function () {                       /* the box takes the width that is seen */
        Dolly.rail.item(did).drawer.style.width = Dolly.rail.widthOf(did) + 'px';
        s.x = s.to = 0;
        paintWidth(did, 0);
      };
    }
    var box = Math.max(dom, w);
    s.box = box;
    it.drawer.style.width = box + 'px';
    if (s.done) s.v = 0;
    s.x = box - seen;                                /* what is seen stays as it is in this frame */
    s.set(box - w, { token: 'makeRoom' });
    s.kick(M.tokens.makeRoom.kick);                  /* like the slots beside it (rail.js flipSlots) */
    paintWidth(did, s.x, box);
  }
  function mountFloats() {
    state.floatZ.forEach(function (id, z) {
      var rt = S[id], f = floatPanel(id), p = state.floats[id];
      if (!isAway(id) && rt.el.parentNode !== f) f.appendChild(rt.el);
      if (f.parentNode !== floatLayer) floatLayer.appendChild(f);
      f.classList.toggle('is-hidden', !!state.hidden[id]);
      f.style.left = p.x + 'px';
      f.style.top = p.y + 'px';
      f.style.zIndex = String(z + 1);
    });
    sectionDefs.forEach(function (d) {
      var f = S[d.id].floatEl;
      if (f && !state.floats[d.id] && f.parentNode) f.parentNode.removeChild(f);
    });
  }
  function mountHidden() {
    drawerDefs.forEach(function (d) {
      state.docks[d.id].forEach(function (ids) {
        ids.forEach(function (id) { if (state.hidden[id] && !isAway(id) && S[id].el.parentNode !== holder) holder.appendChild(S[id].el); });
      });
    });
  }
  function mount() {
    drawerDefs.forEach(function (d) { if (!d.action) mountDrawer(d.id); });
    mountFloats();
    mountHidden();
    sectionDefs.forEach(function (d) { S[d.id].el.classList.toggle('is-floating', !!state.floats[d.id]); });
    Dolly.rail.refresh();
  }

  function clampPos(x, y, w, hgt) {
    var W = window.innerWidth, H = window.innerHeight;
    return {
      x: Math.round(kit.clamp(x, KEEP - w, W - KEEP)),
      y: Math.round(kit.clamp(y, 0, Math.max(0, H - KEEP)))
    };
  }
  function clampFloats() {
    var changed = false;
    state.floatZ.forEach(function (id) {
      var f = S[id].floatEl, p = state.floats[id];
      var q = clampPos(p.x, p.y, (f && f.offsetWidth) || FLOAT_W, (f && f.offsetHeight) || 100);
      if (q.x !== p.x || q.y !== p.y) {
        state.floats[id] = q; changed = true;
        if (f) { f.style.left = q.x + 'px'; f.style.top = q.y + 'px'; }
      }
    });
    return changed;
  }
  function locKey(l) { return l ? (l.type === 'float' ? 'float' : l.drawer + ':' + l.column) + (l.hidden ? ':hidden' : '') : ''; }
  function notifyMoves(initial) {
    sectionDefs.forEach(function (d) {
      var rt = S[d.id], loc = layout.locate(d.id), key = locKey(loc);
      if (rt.lastLoc !== key) {
        rt.lastLoc = key;
        if (!initial) rt.moveFns.forEach(function (fn) { try { fn(loc); } catch (e) { console.error(e); } });
      }
    });
  }
  /* opts: keep (the drawer the user acts on stays open), save (false = do not write it), flip (true or a snapshot from
   * flipFirst: sections slide from where they were drawn to their new places, a shorter column shrinks smoothly; this
   * replaces the old blue "landed" flash: the eye follows the motion) */
  function commit(reason, opts) {
    opts = opts || {};
    if (landing && landing.started) finishLanding();
    /* A menu or tooltip anchored to a control that is about to move would be left behind: close them first. */
    kit.closeMenus();
    kit.hideTooltip();
    var snap = opts.flip === true ? flipFirst() : (opts.flip || null);
    state = normalize(state);
    mount();
    clampFloats();
    /* UX5: a drawer that has to close (its side is taken, or the two sides would overlap) slides shut on
     * drawerClose; it used to be gone in one frame. Not while the page loads. */
    var soft = reason !== 'load' && !stage.classList.contains('no-anim');
    Dolly.rail.render(state.rail, { animate: soft });
    Dolly.rail.fit(opts.keep, { animate: soft });
    if (snap) flipLast(snap);
    if (opts.save !== false) save();
    notifyMoves(false);
    emit('change', reason);
  }

  /* ================================================================== operations */
  function removeEverywhere(id) {
    drawerDefs.forEach(function (d) {
      state.docks[d.id].forEach(function (ids) { var i = ids.indexOf(id); if (i >= 0) ids.splice(i, 1); });
    });
    delete state.floats[id];
    var z = state.floatZ.indexOf(id);
    if (z >= 0) state.floatZ.splice(z, 1);
  }
  function dockTo(id, did, col, beforeId) {
    removeEverywhere(id);
    var cols = state.docks[did];
    col = kit.clamp(col | 0, 0, cols.length - 1);
    var arr = cols[col], i = beforeId ? arr.indexOf(beforeId) : -1;
    if (i < 0) arr.push(id); else arr.splice(i, 0, id);
  }
  function floatTo(id, x, y) {
    removeEverywhere(id);
    state.floats[id] = { x: Math.round(x), y: Math.round(y) };
    state.floatZ.push(id);
    Dolly.rail.lower();   /* a panel just put somewhere is on top, also over an open drawer */
  }
  function homeBefore(id) {
    /* Where the section sits by default among what is in its home column now. */
    var hm = homeOf(id), me = sectionById[id];
    var arr = state.docks[hm.drawer][hm.column];
    for (var i = 0; i < arr.length; i++) {
      var o = sectionById[arr[i]];
      if (arr[i] !== id && o.drawer === me.drawer && homeOf(o.id).column === hm.column && byOrder(o, me) > 0) return arr[i];
    }
    return null;
  }
  function blocked(opts) { return state.locked && !(opts && opts.force); }

  layout.moveSection = function (id, target, opts) {
    /* only sections and drawers of the current layout; an action pill (Stage, Dolly) holds no sections */
    if (!sectionById[id] || !target || !drawerById[target.drawer] || isAction(target.drawer) || !drawerIn(target.drawer) || !sectionIn(id) || blocked(opts)) return false;
    var cols = state.docks[target.drawer], col = kit.clamp(target.column | 0, 0, cols.length - 1);
    var beforeId = target.before || null;
    if (!beforeId && typeof target.index === 'number') {
      var vis = visibleIn(cols[col]).filter(function (x) { return x !== id; });
      beforeId = vis[target.index] || null;
    }
    /* UX5: into another drawer or column (the menu's "Move to") it travels there, as Return home does; it used to
     * leave in one frame and simply be there. Within its column it slides with the others (FLIP). */
    var loc0 = layout.locate(id), far = !loc0 || loc0.type !== 'dock' || loc0.drawer !== target.drawer || loc0.column !== col;
    var from = far ? travelFrom(id) : null;
    delete state.hidden[id];
    dockTo(id, target.drawer, col, beforeId);
    commit('move', { keep: target.drawer, flip: true });
    if (from) travel(id, from);
    return true;
  };
  /* Move up / Move down: one place among the visible sections of its column. dir < 0 = up. */
  layout.moveInColumn = function (id, dir, opts) {
    var loc = layout.locate(id);
    if (!loc || loc.type !== 'dock' || loc.hidden || blocked(opts)) return false;
    var n = visibleIn(state.docks[loc.drawer][loc.column]).length, to = loc.visibleIndex + (dir < 0 ? -1 : 1);
    if (to < 0 || to > n - 1) return false;
    return layout.moveSection(id, { drawer: loc.drawer, column: loc.column, index: to }, opts);
  };
  layout.popOut = function (id, x, y, opts) {
    if (!sectionById[id] || !sectionIn(id) || blocked(opts)) return false;
    var from = travelFrom(id);             /* where it is drawn now; whatever was still flying lands */
    if (typeof x !== 'number' || typeof y !== 'number') {
      var r = S[id].el.getBoundingClientRect();
      x = r.width ? r.left - PAD : 120;
      y = r.width ? r.top - PAD : 120;
    }
    delete state.hidden[id];
    floatTo(id, x, y);
    commit('float', { flip: true });
    travel(id, from);
    return true;
  };
  layout.hide = function (id, opts) {
    if (!sectionById[id] || !sectionIn(id) || blocked(opts)) return false;
    var from = state.hidden[id] ? null : travelFrom(id);
    /* the section under it in its column: it slides up into the place, and covers what fades there (travel) */
    var loc0 = state.hidden[id] ? null : layout.locate(id), belowId = null;
    if (loc0 && loc0.type === 'dock') {
      var col0 = visibleIn(state.docks[loc0.drawer][loc0.column]), ix0 = col0.indexOf(id);
      if (ix0 >= 0 && ix0 < col0.length - 1) belowId = col0[ix0 + 1];
    }
    state.hidden[id] = true;
    commit('hide', { flip: true });
    travel(id, from, 'hide', belowId);
    return true;
  };
  layout.show = function (id, opts) {
    if (!sectionById[id] || !state.hidden[id]) return false;
    delete state.hidden[id];
    commit('show', { flip: true });
    fadeIn(id);
    var loc = layout.locate(id);
    if (loc && loc.type === 'float') { Dolly.rail.lower(); bringToFront(id); }
    if (!(opts && opts.open === false) && loc && loc.type === 'dock') Dolly.rail.open(loc.drawer);
    return true;
  };
  layout.returnHome = function (id, opts) {
    if (!sectionById[id] || blocked(opts)) return false;
    var hm = homeOf(id), from = travelFrom(id);
    delete state.hidden[id];
    dockTo(id, hm.drawer, hm.column, homeBefore(id));
    commit('home', { keep: hm.drawer, flip: true });
    travel(id, from);
    if (!(opts && opts.open === false)) Dolly.rail.open(hm.drawer);
    return true;
  };
  layout.setCollapsed = function (id, on, opts) { return setCollapsed(id, !!on, !(opts && opts.animate === false)); };
  layout.toggleCollapsed = function (id) { if (!sectionById[id]) return false; toggleCollapsed(id); return true; };
  layout.isCollapsed = function (id) { return !!state.collapsed[id]; };
  layout.isHidden = function (id) { return !!state.hidden[id]; };

  layout.moveDrawer = function (id, side, index, opts) {
    if (!drawerById[id] || !drawerIn(id) || (side !== 'left' && side !== 'right') || blocked(opts)) return false;
    ['left', 'right'].forEach(function (s) { var i = state.rail[s].indexOf(id); if (i >= 0) state.rail[s].splice(i, 1); });
    var list = state.rail[side];
    index = typeof index === 'number' ? kit.clamp(index, 0, list.length) : list.length;
    list.splice(index, 0, id);
    if (Dolly.rail.isOpen(id)) {
      state.rail[side].forEach(function (o) { if (o !== id && Dolly.rail.isOpen(o)) Dolly.rail.close(o); });
    }
    Dolly.rail.flip(function () { commit('rail', { keep: id }); });
    return true;
  };
  layout.getRail = function () { return { left: state.rail.left.slice(), right: state.rail.right.slice() }; };

  layout.setLocked = function (on) {
    state.locked = !!on;
    document.body.classList.toggle('dl-locked', state.locked);
    if (state.locked) cancelDrag();
    save();
    emit('change', 'lock');
  };
  layout.isLocked = function () { return !!state.locked; };

  layout.serialize = function () { return serialize(); };
  /* load(layoutObjOrJSON, {save: false}) - save: false shows the layout without writing it to localStorage. */
  layout.load = function (obj, opts) {
    if (typeof obj === 'string') obj = JSON.parse(obj);
    cancelDrag();
    finishRailSettle();
    state = normalize(obj || {});
    sectionDefs.forEach(function (s) { applyCollapsed(s.id, false); });
    document.body.classList.toggle('dl-locked', state.locked);
    commit('load', { save: !(opts && opts.save === false) });
    return serialize();
  };
  layout.reset = function () {
    cancelDrag();
    finishRailSettle();
    layout.clearSaved();
    /* UX5: it used to be one frame. What stays where it was glides to its place: the pills on the rail and the
     * sections that keep their column (FLIP on makeRoom; a drawer that gets taller comes down with them). A section
     * that comes from somewhere else (another drawer, a floating panel, hidden) fades in at its place. */
    var where = function (id) { var l = layout.locate(id); return !l || l.hidden ? 'hidden' : l.type === 'dock' ? l.drawer + ':' + l.column : 'float'; };
    var was = {}, snap = flipFirst();
    sectionDefs.forEach(function (s) { was[s.id] = where(s.id); });
    state = normalize(defaultState());
    sectionDefs.forEach(function (s) { applyCollapsed(s.id, false); });
    document.body.classList.remove('dl-locked');
    Dolly.rail.flip(function () { commit('reset', { save: false, flip: snap }); });
    sectionDefs.forEach(function (s) { if (where(s.id) !== was[s.id]) fadeIn(s.id); });
    emit('reset');
    return serialize();
  };
  layout.clearSaved = function () { try { window.localStorage.removeItem(keyOf(mode)); } catch (e) { /* ignore */ } };
  /* every mode's saved layout and the saved mode (?reset=1) */
  layout.clearAllSaved = function () {
    try { MODES.forEach(function (m) { window.localStorage.removeItem(keyOf(m)); }); window.localStorage.removeItem(MODE_KEY); } catch (e) { /* ignore */ }
  };
  layout.mode = function () { return mode; };
  /* The other mode's layout, at once and without saving (OVERLAY-SPEC A4 step 5: js/mode.js has closed the drawers
   * and slid the pills out first). What is held is let go, what flies lands. The rail turns into the side edges
   * (Stage) or back into the top rail (Replay). */
  layout.setMode = function (m) {
    if (MODES.indexOf(m) < 0 || !inited) return false;
    cancelDrag();
    finishRailSettle();
    finishLanding();
    Dolly.rail.closeAll({ animate: false });
    mode = m;
    defaultJSON = JSON.stringify(serializeOf(normalize(defaultState())));
    var saved = readSaved(), st;
    try { st = normalize(saved || defaultState()); } catch (e) { st = normalize(defaultState()); }
    state = st;
    sectionDefs.forEach(function (s) { applyCollapsed(s.id, false); });
    document.body.classList.toggle('dl-locked', !!state.locked);
    Dolly.rail.setEdges(edgesOn());
    commit('load', { save: false });
    emit('mode', m);
    return true;
  };
  layout.drawerInMode = function (did, m) { return drawerIn(did, m); };
  layout.sectionInMode = function (sid, m) { return sectionIn(sid, m); };
  layout.isDefault = function () { return JSON.stringify(serialize()) === defaultJSON; };
  layout.defaultRail = function (m) { var keep = mode; mode = m || mode; var r = defaultRail(); mode = keep; return r; };
  layout.defaultLayout = function () { return JSON.parse(defaultJSON); };

  layout.locate = function (id) {
    if (!state || !sectionById[id]) return null;
    var hidden = !!state.hidden[id];
    if (state.floats[id]) return { type: 'float', x: state.floats[id].x, y: state.floats[id].y, z: state.floatZ.indexOf(id), hidden: hidden };
    for (var d = 0; d < drawerDefs.length; d++) {
      var cols = state.docks[drawerDefs[d].id];
      for (var c = 0; c < cols.length; c++) {
        var i = cols[c].indexOf(id);
        if (i >= 0) return { type: 'dock', drawer: drawerDefs[d].id, column: c, index: i, visibleIndex: visibleIn(cols[c]).indexOf(id), hidden: hidden };
      }
    }
    return null;
  };
  layout.sectionEl = function (id) { return S[id] ? S[id].el : null; };
  layout.titleRow = function (id) { return S[id] ? S[id].trow : null; };
  layout.floatEl = function (id) { return S[id] && state.floats[id] ? S[id].floatEl : null; };
  layout.drawers = function () { return drawerDefs.slice(); };
  layout.sections = function () { return sectionDefs.slice(); };
  layout.drawer = function (id) { return drawerById[id] || null; };
  layout.section = function (id) { return sectionById[id] || null; };
  layout.hiddenIds = function () { return sectionDefs.filter(function (s) { return state.hidden[s.id]; }).map(function (s) { return s.id; }); };
  layout.state = function () { return JSON.parse(JSON.stringify(serialize())); };
  layout.isDragging = function () { return !!drag; };
  layout.isLanding = function () { return !!landing || !!railSettle; };
  layout.finishMotion = function () { finishLanding(); finishRailSettle(); };
  /* what is held and where it would go (for the self test and the demos) */
  layout.dragInfo = function () {
    if (!drag) return null;
    var t = drag.target || {};
    return { kind: drag.kind, id: drag.id, target: { type: t.type || (drag.kind === 'pill' ? 'rail' : null), drawer: t.drawer || null, column: t.column === undefined ? null : t.column,
      index: t.index === undefined ? null : t.index, side: t.side || null, noop: !!t.noop } };
  };

  /* what moves right now (films, self test): the springs of the held or flying thing, where its box is, and with an
   * id that section's own springs (room = its slide inside the column, height = its collapsing body) */
  layout.probe = function (id) {
    var d = drag || (landing && landing.d) || null, o = {};
    if (d) {
      o.x = d.sX || null; o.y = d.sY || null; o.lift = d.sLift || null; o.scale = d.sScale || null; o.tilt = d.sTilt || null;
      o.rim = d.sRim || null; o.fade = d.sFade || null; o.grow = d.sGrow || null; o.ph = d.phTy || null;
      o.cx = d.cx; o.cy = d.cy; o.grabX = d.grabX; o.grabY = d.grabY;
    }
    if (id && S[id]) { o.room = S[id].ty || null; o.height = S[id].hs || null; }
    return o;
  };

  /* Invariants, used by the self test after every step. A section that is held or still flying into its slot is
   * stood for by its placeholder (.dl-ph); spacers and the extra divider of a drag (.dl-keep) are not content. */
  layout.audit = function () {
    var errors = [];
    var nodes = document.querySelectorAll('.dl-section[data-section-id]');
    var count = {};
    for (var i = 0; i < nodes.length; i++) { var sid = nodes[i].getAttribute('data-section-id'); count[sid] = (count[sid] || 0) + 1; }
    sectionDefs.forEach(function (d) { if (count[d.id] !== 1) errors.push(d.id + ' is in the DOM ' + (count[d.id] || 0) + ' times'); });
    if (nodes.length !== sectionDefs.length) errors.push('DOM has ' + nodes.length + ' sections, ' + sectionDefs.length + ' registered');
    var slotId = function (el) {
      if (!el) return null;
      if (el.classList.contains('dl-section')) return el.getAttribute('data-section-id');
      if (el.classList.contains('dl-ph')) return el.getAttribute('data-for');
      return null;
    };
    var inState = {};
    drawerDefs.forEach(function (d) {
      state.docks[d.id].forEach(function (ids, c) {
        ids.forEach(function (id) { inState[id] = (inState[id] || 0) + 1; });
        var colEl = Dolly.rail.item(d.id).colEls[c], vis = visibleIn(ids);
        var kids = Array.prototype.filter.call(colEl.children, function (el) { return !el.classList.contains('dl-keep'); });
        var domIds = [], seps = 0, ends = 0;
        for (var k = 0; k < kids.length; k++) {
          var el = kids[k], id = slotId(el);
          if (id) {
            domIds.push(id);
            if (el.classList.contains('dl-ph') && !isAway(id)) errors.push(d.id + ' col ' + c + ': placeholder of ' + id + ' left behind');
            if (el.classList.contains('dl-section') && isAway(id)) errors.push(d.id + ' col ' + c + ': ' + id + ' is held but also docked');
          } else if (el.classList.contains('dl-divider')) {
            if (el.classList.contains('is-sep')) seps++; else if (el.classList.contains('is-end')) ends++;
            var prev = kids[k - 1], next = kids[k + 1];
            if (!slotId(prev)) errors.push(d.id + ' col ' + c + ': divider without a section above');
            if (el.classList.contains('is-sep') && !slotId(next)) errors.push(d.id + ' col ' + c + ': separator without a section below');
            if (el.classList.contains('is-end') && next) errors.push(d.id + ' col ' + c + ': end divider is not last');
          }
        }
        if (domIds.join(',') !== vis.join(',')) errors.push(d.id + ' col ' + c + ': DOM order ' + domIds.join(',') + ' != state ' + vis.join(','));
        if (seps !== Math.max(0, vis.length - 1)) errors.push(d.id + ' col ' + c + ': ' + seps + ' separators for ' + vis.length + ' sections');
        if (ends !== (vis.length ? 1 : 0)) errors.push(d.id + ' col ' + c + ': ' + ends + ' end dividers for ' + vis.length + ' sections');
      });
    });
    state.floatZ.forEach(function (id) {
      inState[id] = (inState[id] || 0) + 1;
      var f = S[id].floatEl;
      if (!f || !f.parentNode) errors.push(id + ': floating panel not mounted');
      else if (isAway(id) ? f.children.length !== 0 : (f.children.length !== 1 || f.firstElementChild !== S[id].el)) errors.push(id + ': floating panel content is wrong');
      if (f && f.classList.contains('is-hidden') !== !!state.hidden[id]) errors.push(id + ': floating panel visibility != hidden flag');
    });
    sectionDefs.forEach(function (d) {
      if (inState[d.id] !== 1) errors.push(d.id + ' is in the layout state ' + (inState[d.id] || 0) + ' times');
      var loc = layout.locate(d.id);
      if (loc && loc.type === 'dock' && state.hidden[d.id] && S[d.id].el.parentNode !== holder) errors.push(d.id + ': hidden but not in the holder');
    });
    if (!drag && !landing) {
      if (document.querySelector('.dl-ph')) errors.push('a placeholder is left behind');
      if (document.querySelector('.dl-carrier')) errors.push('a carrier is left in the drag layer');
      if (document.querySelector('.dl-section.is-held')) errors.push('a section is still marked as held');
    }
    /* the rail: nothing is held or still sliding into its slot -> no slot is marked as held, and a slot whose
     * spring rests has no transform left */
    if (!(drag && (drag.kind === 'pill' || drag.kind === 'edge')) && !railSettle && !edgeSettle) {
      if (document.querySelector('.dl-slot.is-held')) errors.push('a rail slot is still marked as held');
      if (stage.classList.contains('dl-rail-drag')) errors.push('the stage is still marked as having a rail drag');
      drawerDefs.forEach(function (d) {
        var it = Dolly.rail.item(d.id), sp = Dolly.rail.slotSpring(d.id);
        if (sp.done && it.slot.style.transform) errors.push(d.id + ': its rail slot rests with a transform left (' + it.slot.style.transform + ')');
      });
    }
    return { ok: errors.length === 0, errors: errors, sections: nodes.length, registered: sectionDefs.length };
  };

  /* ================================================================== pointer: press, click, drag */
  function listen() {
    window.addEventListener('pointermove', onMove, true);
    window.addEventListener('pointerup', onUp, true);
    window.addEventListener('pointercancel', onUp, true);
    window.addEventListener('keydown', onKey, true);
    window.addEventListener('blur', cancelDrag);
  }
  function unlisten() {
    window.removeEventListener('pointermove', onMove, true);
    window.removeEventListener('pointerup', onUp, true);
    window.removeEventListener('pointercancel', onUp, true);
    window.removeEventListener('keydown', onKey, true);
    window.removeEventListener('blur', cancelDrag);
  }
  /* A floating panel is taken from anywhere that is not a control: its padding, the gaps, a label, a divider.
   * (Docked, a section moves by its title row and grip only.) The title row keeps its own press, so a click there
   * still collapses; a click on the rest of the panel does nothing. Focus is left alone on such a press, so an open
   * typing entry commits as it does on any click beside it. */
  var NO_GRAB = 'button, input, textarea, select, a, [tabindex], [contenteditable], [role="gridcell"], .dk-info, .dl-tool';
  function onFloatPointerDown(e, id) {
    if (e.button !== 0 || drag || press) return;
    var t = e.target;
    if (!t || !t.closest || t.closest(NO_GRAB)) return;        /* the title row has a tabindex: it is in NO_GRAB too */
    if (layout.locate(id).type !== 'float') return;
    onSectionPointerDown(e, id, true);
  }
  function onSectionPointerDown(e, id, body) {
    if (e.button !== 0 || drag || press) return;
    if (e.target.closest && e.target.closest('.dk-info, .dl-tool')) return;
    if (!body) e.preventDefault();
    kit.hideTooltip();
    /* The pressed section may still be on its way (just dropped, sent home, popped out). Input is never blocked
     * and nothing jumps: almost there (the last pixels), it simply lands and this is an ordinary press. Really in
     * flight, the press catches it: it stops under the pointer; a move carries it on from there (startSectionDrag),
     * a release lets it fly on. A section that flies somewhere else is left alone by this press. */
    var L = landing, caught = null;
    if (L && L.id === id && L.started && !L.hide) {
      if (flightLeft(L) > CATCH_NEAR) { caught = L; holdFlight(L); } else finishLanding();
    }
    /* A press that only closed an open dropdown or menu can still start a drag, but its click does not collapse.
     * A click on the grip opens the section menu instead of collapsing. */
    var onGrip = !!(e.target.closest && e.target.closest('.dl-grip'));
    press = { kind: 'section', id: id, pid: e.pointerId, x0: e.clientX, y0: e.clientY, blocked: false, noToggle: !!e.dkClosedMenu || onGrip || !!body, onGrip: onGrip, caught: caught };
    listen();
  }
  function onRailPointerDown(e, did, isHandle) {
    if (e.button !== 0 || drag || press) return;
    e.preventDefault();
    /* a pill that still slides into its rail slot simply goes on (a drag takes it from where it is drawn); a
     * section on its way is left alone: its slot may move with the drawer this press opens, closes or carries */
    var br = e.currentTarget && e.currentTarget.getBoundingClientRect ? e.currentTarget.getBoundingClientRect() : null;
    press = { kind: 'pill', id: did, pid: e.pointerId, handle: isHandle, x0: e.clientX, y0: e.clientY, blocked: false,
      /* the box it was pressed in (a pill under the pointer hangs 25 px lower): see releasedOn */
      box: br ? { left: br.left, top: br.top, right: br.right, bottom: br.bottom + (isHandle ? 0 : 25) } : null };
    if (!isHandle) Dolly.rail.press(did, true);
    listen();
  }
  /* another pointer (a second touch, a pen) neither moves nor ends this press (fixer 12-11) */
  function otherPointer(e) { return !!press && press.pid !== undefined && e.pointerId !== undefined && e.pointerId !== press.pid; }
  function onMove(e) {
    if (!press || otherPointer(e)) return;
    /* The button was released where we could not see it (outside the window): finish as if it was released here,
     * but never turn a missed release into a click. */
    if (e.pointerType === 'mouse' && e.buttons === 0) {
      if (drag) { drag.lastX = e.clientX; drag.lastY = e.clientY; onUp({ type: 'pointerup' }); }
      else cancelDrag();
      return;
    }
    /* a second mouse button during a drag cancels it, like Esc */
    if (drag && e.pointerType === 'mouse' && (e.buttons & ~1)) { cancelDrag(); return; }
    if (!drag) {
      var dx = e.clientX - press.x0, dy = e.clientY - press.y0;
      /* a pill or a handle only moves along the rail: only sideways travel starts its drag (an up-down wobble
       * stays a click) */
      /* Stage side edges (Kara 12-18 "why i cant rearrange the order of drawers?"): a button moves up and down its
       * edge, so there only the up-down travel starts its drag */
      /* Stage: the handle of an open drawer moves the drawer up and down its edge (rail.moveDrawerY) */
      var moveY = press.kind === 'pill' && press.handle && edgesOn() && Dolly.rail.solo() && Dolly.rail.isOpen(press.id);
      var edgePill = !moveY && press.kind === 'pill' && edgesOn();
      if (moveY || edgePill ? Math.abs(dy) < DRAG_THRESHOLD : press.kind === 'pill' ? Math.abs(dx) < DRAG_THRESHOLD : dx * dx + dy * dy < DRAG_THRESHOLD * DRAG_THRESHOLD) return;
      if (edgePill && !edgeCanDrag(press.id)) return;
      if (state.locked) { press.blocked = true; return; }
      if (moveY) startDrawerY(press); else if (press.kind === 'section') startSectionDrag(press); else if (edgePill) startEdgeDrag(press); else startPillDrag(press);
    }
    e.preventDefault();
    drag.lastX = e.clientX;
    drag.lastY = e.clientY;
    drag.moved = true;
    drag.vel.add(e.clientX, e.clientY);
    if (drag.kind === 'section') sectionDragMove(e.clientX, e.clientY); else if (drag.kind === 'edge') edgeDragMove(e.clientY); else if (drag.kind === 'drawerY') drawerYMove(e.clientY); else pillDragMove(e.clientX);
  }
  function onUp(e) {
    if (otherPointer(e)) return;
    var p = press;
    press = null;
    unlisten();
    if (p && p.kind === 'pill' && !p.handle) Dolly.rail.press(p.id, false);
    if (drag) {
      if (e.type === 'pointercancel') { cancelDrag(); return; }
      if (drag.kind === 'section') finishSectionDrag(); else if (drag.kind === 'edge') finishEdgeDrag(false); else if (drag.kind === 'drawerY') finishDrawerY(false); else finishPillDrag();
      return;
    }
    if (p && p.caught) { releaseFlight(p.caught); return; }      /* caught and let go without a move: it flies on */
    if (!p || p.blocked || e.type === 'pointercancel') return;
    if (p.kind === 'section') {
      if (p.onGrip) toggleSectionMenu(p.id, S[p.id].grip, { detail: 1 });
      else if (!p.noToggle) toggleCollapsed(p.id);
    }
    /* a pill or handle that was pressed and let go somewhere else (the pointer went up or down, which drags
     * nothing): no click, like any button */
    else if (!releasedOn(p, e)) return;
    else if (p.handle) Dolly.rail.close(p.id);
    else Dolly.rail.toggle(p.id);              /* an action pill (Stage, Dolly) runs its action there (rail.js) */
  }
  /* was it let go where it was pressed? Against the box it had at the press, not the one it has now: the handle of
   * a drawer that is still sliding moves away under a pointer that holds still, and that click must count. */
  function releasedOn(p, e) {
    var r = p.box, slop = DRAG_THRESHOLD;
    if (!r || typeof e.clientX !== 'number') return true;
    return e.clientX >= r.left - slop && e.clientX <= r.right + slop && e.clientY >= r.top - slop && e.clientY <= r.bottom + slop;
  }
  function onKey(e) {
    if (e.key === 'Escape' && (drag || press)) { e.preventDefault(); e.stopPropagation(); cancelDrag(); }
  }
  /* Esc, window blur, a second button, pointercancel, lock / load / reset: the held thing goes back where it came
   * from on the cancel spring; nothing in the layout changes. (A pill or drawer slides home along the rail.) */
  function cancelDrag() {
    var p = press;
    press = null;
    unlisten();
    if (p && p.kind === 'pill' && !p.handle) Dolly.rail.press(p.id, false);
    if (!drag) { if (p && p.caught) releaseFlight(p.caught); return; }
    if (drag.kind === 'section') returnSection('cancel'); else if (drag.kind === 'edge') finishEdgeDrag(true); else if (drag.kind === 'drawerY') finishDrawerY(true); else returnPill('cancel');
  }
  layout.cancelDrag = cancelDrag;

  /* ================================================================== drag (UX3): the real section, live room, springs
   *
   * Pick-up (after DRAG_THRESHOLD px): the section's slot gets a placeholder of the same height (.dl-ph, so its
   * dividers stay 41 px apart), and the real section node moves into a carrier in the drag layer at the same place:
   * a 400 px card like a floating panel, following the pointer 1:1 (translate3d, no lag). Lift = a shadow layer that
   * fades in + scale 1.02 about the grab point (lift spring); tilt follows the horizontal speed (tilt spring).
   *
   * Live room: in the column under the pointer the siblings slide out of the way (translateY on the makeRoom spring,
   * by the held height + 41). The decision uses layout positions cached when the pointer enters a column, never
   * rects measured mid-animation, with the react-beautiful-dnd 12.2 rule: a sibling moves when the held section's
   * leading edge passes its centre and moves back only when the opposite edge comes back past its new centre (a
   * 41 px dead band, no flicker with mixed heights). The column the section came from keeps its placeholder (and so
   * its height) until the drop; another column grows with a spacer at its end and gets one extra divider for the gap.
   *
   * Release: the layout state is committed at once (saved, events sent, the self test sees it), the section flies on
   * in its carrier to its new slot (drop spring: longer for far drops, a little bounce only when thrown) and is put
   * into the DOM when it arrives. Nothing ever waits for it: a new press lands it at once.
   */
  var M = Dolly.motion;
  var PITCH = 41;              // from one section to the next: 20 gap + 1 px divider + 20 gap
  var BAND = 16;               // a drawer / column keeps the drag while the pointer is this close to it
  var PILL_W = 65, RAIL_EDGE = 59, RAIL_GAP = 5;
  var dragLayer = null;
  var landing = null;          // a section that was released and is still on its way: { kind, id, d, ph, float }

  function clampN(v, a, b) { return v < a ? a : v > b ? b : v; }
  function ty(x) { return x ? 'translate3d(0,' + x + 'px,0)' : ''; }

  /* the node that stands for a section in its column: the section, or the placeholder that keeps its slot while it
   * is held or on its way in */
  function nodeFor(id) {
    if (drag && drag.kind === 'section' && drag.id === id && drag.ph) return drag.ph;
    if (landing && landing.id === id && landing.ph) return landing.ph;
    return S[id].el;
  }
  function isAway(id) {
    return !!((drag && drag.kind === 'section' && drag.id === id) || (landing && landing.id === id));
  }

  /* a section and the divider under it move together (UX5 controls builder: plus the section's tail, the way its
   * own lower edge still has to go after a reflow, see reflowSection) */
  function paintUnit(el, x) {
    var t = ty(x), d = el.nextElementSibling;
    el.style.transform = t;
    if (d && d.classList.contains('dl-divider')) d.style.transform = el._dlTail ? ty(x + el._dlTail) : t;
  }
  function secSpring(id) {
    var rt = S[id];
    if (!rt.ty) rt.ty = M.spring({ token: 'makeRoom', value: 0, render: function (x) { paintUnit(rt.el, x); if (rt.uncover) rt.uncover(x); } });
    return rt.ty;
  }
  function makePh(id, hgt) {
    var ph = h('div', { 'class': 'dl-ph', 'data-for': id, 'aria-hidden': 'true' });
    ph.style.height = hgt + 'px';
    return ph;
  }

  /* ---------------------------------------------------------------- the carrier (drag layer) */
  function makeCarrier() {
    var lift = h('div', { 'class': 'dl-carrier__lift' }), rim = h('div', { 'class': 'dl-carrier__rim' });
    var kids = [lift, h('div', { 'class': 'dl-carrier__bg' }), rim];
    var c = h('div', { 'class': 'dl-carrier', 'aria-hidden': 'true' }, kids);
    c.liftEl = lift; c.rimEl = rim;
    dragLayer.appendChild(c);
    return c;
  }
  function paintCarrier(d) {
    if (!d.carrier) return;
    var s = d.sScale ? d.sScale.x : 1, r = d.sTilt ? d.sTilt.x : 0;
    d.carrier.style.transform = 'translate3d(' + d.cx + 'px,' + d.cy + 'px,0)' + (r ? ' rotate(' + r + 'deg)' : '') + (s !== 1 ? ' scale(' + s + ')' : '');
  }
  /* seed: the lift a caught section still has on screen ({ lift, scale }): it goes on from there */
  function liftSprings(d, rim, seed) {
    var paint = function () { paintCarrier(d); }, c = d.carrier, on = seed && !M.instant;
    d.sLift = M.spring({ token: 'fade', value: on ? seed.lift : 0, kind: 'opacity', render: function (v) { c.liftEl.style.opacity = String(clampN(v, 0, 1)); } });   /* an opacity never bounces */
    d.sScale = M.spring({ token: 'lift', value: on ? seed.scale : 1, kind: 'scale', render: paint });
    if (on) { c.liftEl.style.opacity = String(clampN(seed.lift, 0, 1)); d.sLift.v = seed.liftV || 0; d.sScale.v = seed.scaleV || 0; }
    d.sTilt = M.spring({ token: 'tilt', value: 0, kind: 'deg', render: paint });
    if (c.rimEl) {
      d.sRim = M.spring({ token: 'fade', value: rim, kind: 'opacity', render: function (v) { c.rimEl.style.opacity = String(clampN(v, 0, 1)); } });
      c.rimEl.style.opacity = String(rim);
    }
    c.style.transformOrigin = d.grabX + 'px ' + d.grabY + 'px';
    paint();
    d.sLift.set(1);
    d.sScale.set(M.liftScale(d.w));
  }
  /* one per-frame driver while a section is held: the tilt follows the speed of the hand (and swings back past 0
   * when it stops); a drawer sliding open or a card scrolling under a still pointer keeps the gap in the right place */
  function startDriver(d) {
    d.driver = M.addDriver(function (dt) {
      if (drag !== d) return false;
      var v = d.vel.get(), mx = M.tiltMax();
      d.sTilt.set(clampN(v.x * M.tiltGain(), -mx, mx));
      autoScrollStep(d, dt);
      if (d.moved) sectionDragMove(d.lastX, d.lastY, true);
    });
  }

  /* ---------------------------------------------------------------- pick-up */
  function startSectionDrag(p) {
    kit.closeMenus();
    kit.pauseTooltips(true);
    /* a section caught in flight: where it is drawn and the lift it still has (its slot takes it meanwhile) */
    var caught = p.caught && landing === p.caught ? travelFrom(p.id) : null;
    finishLanding();
    var id = p.id, rt = S[id], loc = layout.locate(id), box;
    /* An open typing entry inside the section commits now (its blur handler), before the section moves. */
    var act = document.activeElement;
    if (act && act !== document.body && rt.el.contains(act) && act.blur) act.blur();
    var sr = rt.el.getBoundingClientRect();
    /* It goes on from where the hand stopped it: no jump. (It is drawn a little larger, around the point it was
     * held at before; now it is held at another point, and its box is placed so that what is drawn stays put.) */
    if (caught) {
      var k = M.instant ? 0 : 1 - caught.scale;
      box = { x: (caught.x + (caught.ox - p.x0) * k) / (1 - k), y: (caught.y + (caught.oy - p.y0) * k) / (1 - k) };
    }
    else if (loc.type === 'float') { var fr = rt.floatEl.getBoundingClientRect(); box = { x: fr.left, y: fr.top }; }
    else box = { x: sr.left - PAD, y: sr.top - PAD };
    var d = drag = {
      kind: 'section', id: id, loc: loc, src: loc.type, H: sr.height, w: FLOAT_W, boxH: sr.height + PAD * 2,
      grabX: p.x0 - box.x, grabY: p.y0 - box.y, cx: box.x, cy: box.y, target: null, spring: null, reveal: null,
      floatPos: { x: box.x, y: box.y }, lastX: p.x0, lastY: p.y0, cols: {}, ph: null, phTy: null, vel: M.tracker(), moved: false
    };
    d.vel.add(p.x0, p.y0);
    if (loc.type === 'dock') {
      var ph = d.ph = makePh(id, d.H);
      rt.el.parentNode.replaceChild(ph, rt.el);
      d.phTy = M.spring({ token: 'makeRoom', value: 0, render: function (x) { paintUnit(ph, x); } });
      /* a section picked up while it still slides (FLIP) hands its motion to the placeholder */
      if (rt.ty && rt.ty.x) { d.phTy.x = rt.ty.x; d.phTy.v = rt.ty.v; d.phTy.set(0); }
    } else rt.floatEl.classList.add('is-drag-source');
    if (rt.ty) rt.ty.jump(0);
    rt.el.style.transform = '';
    dropTools(rt);
    d.carrier = makeCarrier();
    d.carrier.appendChild(rt.el);
    rt.el.classList.add('is-held');
    liftSprings(d, caught ? caught.rim : (loc.type === 'float' ? 1 : 0), caught);
    document.body.classList.add('dl-dragging');
    Dolly.rail.syncHover(true);              /* no pill hover while something is held */
    document.addEventListener('scroll', onDragScroll, true);
    if (d.ph) {
      var hm = model(d, loc.drawer, loc.column);
      hm.open = true;
      hm.k = hm.phIndex;
      layoutModel(d, hm);
      d.target = { type: 'dock', drawer: loc.drawer, column: loc.column, index: hm.k, key: hm.key, noop: true };
    } else d.target = { type: 'float' };
    startDriver(d);
  }

  /* ---------------------------------------------------------------- columns: cached geometry, the virtual layout */
  function model(d, did, c) {
    var key = did + ':' + c, m = d.cols[key];
    if (!m) m = d.cols[key] = { key: key, did: did, c: c, el: Dolly.rail.item(did).colEls[c], open: false, k: 0, x: null, gapTop: 0, stale: true };
    if (m.stale) { measure(d, m); m.stale = false; }
    return m;
  }
  function markStale(d, did) {
    Object.keys(d.cols).forEach(function (k) { if (!did || d.cols[k].did === did) d.cols[k].stale = true; });
  }
  /* layout tops, column-relative: the rect minus the translate this engine put on it (never a mid-animation guess) */
  function measure(d, m) {
    var top = m.el.getBoundingClientRect().top;
    m.home = !!d.ph && d.ph.parentNode === m.el;
    m.sibs = [];
    m.phIndex = -1;
    visibleIn(state.docks[m.did][m.c]).forEach(function (sid) {
      if (sid === d.id) { m.phIndex = m.sibs.length; return; }
      var el = S[sid].el;
      if (el.parentNode !== m.el) return;
      var r = el.getBoundingClientRect();
      m.sibs.push({ id: sid, el: el, top: r.top - top - (S[sid].ty ? S[sid].ty.x : 0), h: r.height });
    });
    m.phTop = m.home ? d.ph.getBoundingClientRect().top - top - d.phTy.x : 0;
    var z = Dolly.rail.item(m.did).empties[m.c];
    m.zone = !m.sibs.length && !m.home && z.parentNode === m.el ? z : null;
  }
  /* where the gap goes: entering a column it goes before the first sibling whose centre is below the held
   * section's top; inside the column it moves one sibling at a time with the hysteresis rule above */
  function pickIndex(d, m, T, B) {
    var n = m.sibs.length, p = [], acc = 0, i, k;
    for (i = 0; i < n; i++) { p.push(acc); acc += m.sibs[i].h + PITCH; }
    if (!m.open) {
      k = 0;
      for (i = 0; i < n; i++) if (p[i] + m.sibs[i].h / 2 <= T) k = i + 1;
      return k;
    }
    var gap = d.H + PITCH;
    k = Math.min(m.k, n);
    for (var guard = 0; guard <= 2 * n + 2; guard++) {
      if (k < n && B > p[k] + gap + m.sibs[k].h / 2) { k++; continue; }
      if (k > 0 && T < p[k - 1] + m.sibs[k - 1].h / 2) { k--; continue; }
      break;
    }
    return k;
  }
  /* the virtual layout of a column: siblings packed from the top, the gap at m.k when open */
  function layoutModel(d, m) {
    if (m.stale) { measure(d, m); m.stale = false; }
    var gap = d.H + PITCH, acc = 0, gapTop = null, i;
    for (i = 0; i <= m.sibs.length; i++) {
      if (m.open && i === m.k) { gapTop = acc; acc += gap; }
      if (i === m.sibs.length) break;
      var u = m.sibs[i];
      secSpring(u.id).set(acc - u.top, { token: 'makeRoom' });
      acc += u.h + PITCH;
    }
    if (gapTop !== null) m.gapTop = gapTop;
    if (m.home) {
      /* the placeholder's divider rides with the gap; with the gap gone it merges into the divider above */
      d.phTy.set(m.open ? m.gapTop - m.phTop : -gap, { token: 'makeRoom' });
      return;
    }
    if (m.open && !m.x) addExtra(d, m);
    var x = m.x;
    if (!x) return;
    if (x.zone) {
      x.g.set(m.open ? d.H + 21 : x.zoneH);
      x.op.set(m.open ? 1 : 0);
    } else {
      x.g.set(m.open ? gap : 0);
      x.dy.set(m.open ? m.gapTop + d.H + 20 : m.gapTop - 21);
    }
  }
  /* a column the section is not from: a spacer at its end lets it grow (height from 0 on makeRoom) and one extra
   * divider closes the gap below; an empty column's dashed zone gives way to a real slot */
  function addExtra(d, m) {
    var spacer = h('div', { 'class': 'dl-spacer dl-keep', 'aria-hidden': 'true' });
    var xdiv = h('div', { 'class': 'dk-divider dl-xdiv dl-keep', 'aria-hidden': 'true' });
    var x = m.x = { spacer: spacer, xdiv: xdiv, zone: m.zone };
    var done = function () { restExtra(m, x); };
    var grow = function (v) { spacer.style.height = Math.round(Math.max(0, v)) + 'px'; };      /* whole pixels: what sits below stays sharp */
    if (x.zone) {
      x.zoneH = x.zone.getBoundingClientRect().height + 20;          /* 56 + its 20 px bottom margin */
      x.zone.style.display = 'none';
      spacer.style.marginTop = '0px';
      xdiv.style.transform = ty(d.H + 20);
      x.g = M.spring({ token: 'makeRoom', value: x.zoneH, render: grow, onRest: done });
      x.op = M.spring({ token: 'fade', value: 0, kind: 'opacity', render: function (v) { xdiv.style.opacity = String(clampN(v, 0, 1)); }, onRest: done });
      xdiv.style.opacity = '0';
    } else {
      x.g = M.spring({ token: 'makeRoom', value: 0, render: grow, onRest: done });
      x.dy = M.spring({ token: 'makeRoom', value: m.gapTop - 21, render: function (v) { xdiv.style.transform = ty(v); }, onRest: done });
      xdiv.style.transform = ty(m.gapTop - 21);
    }
    grow(x.g.x);
    m.el.appendChild(spacer);
    m.el.appendChild(xdiv);
  }
  function restExtra(m, x) {
    if (m.x !== x || m.open || !x.g.done || (x.dy && !x.dy.done) || (x.op && !x.op.done)) return;
    killExtra(m);
  }
  function killExtra(m) {
    var x = m.x;
    if (!x) return;
    m.x = null;
    [x.g, x.dy, x.op].forEach(function (s) { if (s) { s.onRest = null; s.stop(); } });
    [x.spacer, x.xdiv].forEach(function (el) { if (el.parentNode) el.parentNode.removeChild(el); });
    if (x.zone) x.zone.style.display = '';
  }
  function killExtras(d) { Object.keys(d.cols).forEach(function (k) { killExtra(d.cols[k]); }); }

  /* ---------------------------------------------------------------- what is under the pointer */
  /* A drawer's own extent, without the room this drag opened in it: the gap must not pull the pointer in (the hit
   * area stays where the drawer was, so dragging out below a drawer still makes a floating panel, and leaving and
   * re-entering cannot flicker). A card capped by the screen height does not grow at all. */
  function drawerRect(d, did) {
    var it = Dolly.rail.item(did), r = it.drawer.getBoundingClientRect(), maxNow = 0, maxNat = 0;
    it.colEls.forEach(function (colEl, c) {
      if (colEl.classList.contains('is-hidden')) return;
      var hgt = colEl.getBoundingClientRect().height, m = d.cols && d.cols[did + ':' + c], x = m && m.x;
      var extra = x ? (x.zone ? x.g.x - x.zoneH : x.g.x) : 0;
      maxNow = Math.max(maxNow, hgt);
      maxNat = Math.max(maxNat, hgt - extra);
    });
    var grow = Math.max(0, maxNow - maxNat), card = it.card;
    var vis = card ? Math.max(0, Math.min(grow, card.clientHeight - (card.scrollHeight - grow))) : grow;
    var coming = growS[did] && !growS[did].done ? Math.max(0, growS[did].x) : 0;     /* a lower edge that is still coming down */
    return { left: r.left, right: r.right, top: r.top, bottom: r.bottom - vis - coming };
  }
  function hitTest(d, x, y) {
    var list = document.elementsFromPoint(x, y);
    for (var i = 0; i < list.length; i++) {
      var el = list[i];
      if (!el.closest) continue;
      if (el.closest('.dl-draglayer, .dk-layer')) continue;
      if (el.closest('.dl-float')) return { type: 'float' };
      var pill = el.closest('.dl-pill');
      if (pill) {
        var slot = pill.parentNode;
        if (slot && slot.classList.contains('dl-slot') && !slot.classList.contains('is-open') && !isAction(slot.getAttribute('data-drawer'))) return { type: 'pill', drawer: slot.getAttribute('data-drawer') };
        continue;
      }
      var dr = el.closest('.dl-drawer');
      if (dr && dr.parentNode.classList.contains('is-open')) {
        var did = dr.getAttribute('data-drawer');
        if (y <= drawerRect(d, did).bottom) return { type: 'dock', drawer: did };
      }
    }
    /* the 16 px band around an open drawer still counts as that drawer (no flicker along its edge) */
    var near = function (did) {
      var r = drawerRect(d, did);
      return x >= r.left - BAND && x <= r.right + BAND && y >= r.top - BAND && y <= r.bottom + BAND;
    };
    var cur = d.target && d.target.type === 'dock' ? d.target.drawer : null, open = Dolly.rail.openIds();
    if (cur && Dolly.rail.isOpen(cur) && near(cur)) return { type: 'dock', drawer: cur };
    for (var j = 0; j < open.length; j++) if (near(open[j])) return { type: 'dock', drawer: open[j] };
    return { type: 'float' };
  }
  /* the column under the pointer: the current one while within 16 px of it, else the nearest shown column */
  function pickColumn(d, did, x) {
    var it = Dolly.rail.item(did), cur = d.target && d.target.type === 'dock' && d.target.drawer === did ? d.target.column : -1;
    var best = -1, bestD = Infinity;
    for (var c = 0; c < it.colEls.length; c++) {
      var colEl = it.colEls[c];
      if (colEl.classList.contains('is-hidden')) continue;
      var r = colEl.getBoundingClientRect(), dist = x < r.left ? r.left - x : x > r.right ? x - r.right : 0;
      if (c === cur && dist <= BAND) return c;
      if (dist < bestD) { bestD = dist; best = c; }
    }
    return best;
  }

  /* A drawer taller than the screen scrolls its card. While a section is dragged over it, the card scrolls by
   * itself near its top / bottom edge (and over the handle); the gap follows any scroll (wheel too). */
  /* UX5: the speed is a spring. It used to be a constant speed that started and stopped in one frame. The hand
   * only says how fast the card should scroll: AUTO_MAX px/s x p x p, where p is how deep the pointer is in the
   * zone (1 at AUTO_FULL px; the zone goes on over the handle); out of the zone 0. The spring (d.scrollV, in px/s,
   * on makeRoom) takes the speed there, 90 % in about 140 ms, and lets it coast out the same way. At an end of the
   * card and when the drag ends the speed is 0 at once: nothing drifts. Reduced motion: the speed is simply there. */
  var AUTO_EDGE = 40, AUTO_FULL = 72, AUTO_MAX = 1440;
  function onDragScroll() { if (drag && drag.kind === 'section') sectionDragMove(drag.lastX, drag.lastY, true); }
  function scrollSpring(d) { if (!d.scrollV) d.scrollV = M.spring({ token: 'makeRoom', value: 0 }); return d.scrollV; }
  function stopAutoScroll(d) { d.autoScroll = null; if (d.scrollV) d.scrollV.jump(0); }
  function updateAutoScroll(did, y) {
    var d = drag, card = did ? Dolly.rail.item(did).card : null, v = 0, p;
    if (card && card.scrollHeight > card.clientHeight + 1) {
      var r = card.getBoundingClientRect(), max = card.scrollHeight - card.clientHeight;
      if (y < r.top + AUTO_EDGE && card.scrollTop > 0) { p = Math.min(1, (r.top + AUTO_EDGE - y) / AUTO_FULL); v = -AUTO_MAX * p * p; }
      else if (y > r.bottom - AUTO_EDGE && card.scrollTop < max) { p = Math.min(1, (y - (r.bottom - AUTO_EDGE)) / AUTO_FULL); v = AUTO_MAX * p * p; }
    }
    var a = d.autoScroll;
    if (!v) { if (a) scrollSpring(d).set(0, { token: 'makeRoom' }); return; }     /* out of the zone: it coasts out */
    if (a && a.card !== card) { stopAutoScroll(d); a = null; }
    if (!a) d.autoScroll = { card: card, acc: 0 };
    scrollSpring(d).set(v, { token: 'makeRoom' });
  }
  /* The scroll itself runs in the drag's per-frame driver, by the time that really passed: the same distance on a
   * 60, 144 or 240 Hz screen and on the motion clock. Whole pixels only; what is left over is carried to the next
   * frame. */
  function autoScrollStep(d, dt) {
    var a = d.autoScroll, sv = d.scrollV;
    if (!a || !sv) return;
    if (sv.done && !sv.x) { d.autoScroll = null; return; }      /* it has coasted out */
    a.acc += sv.x * dt;
    var whole = a.acc < 0 ? Math.ceil(a.acc) : Math.floor(a.acc);
    if (!whole) return;
    a.acc -= whole;
    var before = a.card.scrollTop;
    a.card.scrollTop = before + whole;
    if (a.card.scrollTop === before) stopAutoScroll(d);         /* the end of the card: it stops there */
  }

  /* spring-open: hold a dragged section over a closed pill for SPRING_MS and its drawer opens. The pill shows its
   * normal hover look meanwhile (.is-spring), nothing else. */
  function clearSpring(d) {
    if (!d || !d.spring) return;
    d.spring.timer.cancel();
    Dolly.rail.springHint(d.spring.did, false);
    d.spring = null;
  }
  function updateSpring(hit) {
    var did = hit.type === 'pill' ? hit.drawer : null;
    if (drag.spring && drag.spring.did === did) return;
    clearSpring(drag);
    if (!did) return;
    /* the pill answers at once with its hover drop (the hint), the drawer opens after the dwell */
    Dolly.rail.springHint(did, true);
    var d = drag;
    d.spring = {
      did: did,
      timer: M.after(SPRING_MS / 1000, function () {
        if (drag !== d || !d.spring || d.spring.did !== did) return;
        Dolly.rail.springHint(did, false);
        Dolly.rail.open(did);                /* the per-frame driver keeps the gap under the pointer while it slides in */
      })
    };
  }
  /* over a two-column drawer its empty column shows (with its "Drag a section here" zone) so it can be a target */
  function updateReveal(hit) {
    var want = hit.type === 'dock' && drawerById[hit.drawer].columns > 1 ? hit.drawer : null;
    if (want === drag.reveal) return;
    var prev = drag.reveal;
    drag.reveal = want;
    if (prev) { mountDrawer(prev); markStale(drag, prev); repaintDrawer(prev); }
    if (want) { mountDrawer(want); markStale(drag, want); repaintDrawer(want); }
    Dolly.rail.refresh();
  }
  function repaintDrawer(did) {
    Dolly.rail.item(did).colEls.forEach(function (colEl) {
      var i, k;
      for (i = 0; i < colEl.children.length; i++) { k = colEl.children[i]; if (k.classList.contains('dl-divider')) k.style.transform = ''; }
      for (i = 0; i < colEl.children.length; i++) {
        k = colEl.children[i];
        var sid = k.getAttribute('data-section-id');
        if (sid && S[sid] && S[sid].ty && S[sid].ty.x) paintUnit(k, S[sid].ty.x);
        else if (drag && k === drag.ph && drag.phTy.x) paintUnit(k, drag.phTy.x);
      }
    });
  }

  function snapFloat(id, x, y, w, hgt) {
    var W = window.innerWidth, H = window.innerHeight;
    var bx = null, bdx = SNAP + 1, by = null, bdy = SNAP + 1;
    function tx(target, edge) { var d = Math.abs(edge - target); if (d <= SNAP && d < bdx) { bdx = d; bx = x + (target - edge); } }
    function tyy(target, edge) { var d = Math.abs(edge - target); if (d <= SNAP && d < bdy) { bdy = d; by = y + (target - edge); } }
    tx(0, x); tx(W, x + w);
    tyy(0, y); tyy(H, y + hgt);
    state.floatZ.forEach(function (o) {
      if (o === id || state.hidden[o]) return;
      var f = S[o].floatEl;
      if (!f || !f.parentNode) return;
      var r = f.getBoundingClientRect();
      if (y < r.bottom + SNAP && y + hgt > r.top - SNAP) { tx(r.left, x); tx(r.right, x); tx(r.left, x + w); tx(r.right, x + w); }
      if (x < r.right + SNAP && x + w > r.left - SNAP) { tyy(r.top, y); tyy(r.bottom, y); tyy(r.top, y + hgt); tyy(r.bottom, y + hgt); }
    });
    return { x: bx === null ? x : bx, y: by === null ? y : by };
  }
  layout._snap = function (id, x, y, w, hgt) { return snapFloat(id, x, y, w, hgt); };

  /* ---------------------------------------------------------------- the move */
  function sectionDragMove(x, y, fromFrame) {
    var d = drag;
    if (!d || d.kind !== 'section') return;
    var hit = hitTest(d, x, y);
    updateSpring(hit);
    updateReveal(hit);
    if (!fromFrame) updateAutoScroll(hit.type === 'dock' ? hit.drawer : null, y);
    var t = hit;
    if (hit.type === 'dock') {
      var c = pickColumn(d, hit.drawer, x);
      if (c < 0) t = { type: 'float' };
      else {
        var key = hit.drawer + ':' + c;
        if (d.cols[key] && !(d.target && d.target.key === key)) d.cols[key].stale = true;   /* entering a column: measure it */
        var m = model(d, hit.drawer, c), T = y - d.grabY + PAD - m.el.getBoundingClientRect().top;
        t = { type: 'dock', drawer: hit.drawer, column: c, index: pickIndex(d, m, T, T + d.H), key: key };
      }
    }
    setTarget(d, t);
    if (t.type === 'float') {
      var p = snapFloat(d.id, x - d.grabX, y - d.grabY, FLOAT_W, d.boxH);
      p = clampPos(p.x, p.y, FLOAT_W, d.boxH);
      d.floatPos = p;
      var free = clampPos(x - d.grabX, y - d.grabY, FLOAT_W, d.boxH), e = magnet(d, p, free.x, free.y);    /* free: where it would be without the magnet */
      d.cx = p.x + e.x; d.cy = p.y + e.y;
    } else {
      if (d.mag) { d.mag.sx.stop(); d.mag.sy.stop(); d.mag = null; }
      d.cx = x - d.grabX; d.cy = y - d.grabY;
    }
    paintCarrier(d);
  }
  /* UX5, the magnet's catch. snapFloat puts a held panel on a line up to SNAP px away and lets it off again: two
   * jumps of up to 8 px. Each jump is taken up by a spring per axis (makeRoom): at the moment the panel is caught
   * or let off it stays where it was drawn, and what is left between there and where it belongs eases to 0. On the
   * line it is on the line and free it is under the hand: nothing lags. -> what to add to the snapped place. */
  function magnet(d, p, rawX, rawY) {
    var m = d.mag;
    if (!m) m = d.mag = { sx: M.spring({ token: 'makeRoom', value: 0 }), sy: M.spring({ token: 'makeRoom', value: 0 }), offX: 0, offY: 0, rawX: rawX, rawY: rawY };
    var axis = function (s, off, was, moved) {
      /* free, the offset stays 0; on a line, it changes by what the hand moves. Anything else is a jump. */
      var jump = off - (Math.abs(was) < 0.01 ? 0 : was - moved);
      if (Math.abs(jump) > 0.01) { s.x = (s.done ? 0 : s.x) - jump; s.set(0, { token: 'makeRoom' }); }
      return s.done ? 0 : s.x;
    };
    var ex = axis(m.sx, p.x - rawX, m.offX, rawX - m.rawX), ey = axis(m.sy, p.y - rawY, m.offY, rawY - m.rawY);
    m.offX = p.x - rawX; m.offY = p.y - rawY; m.rawX = rawX; m.rawY = rawY;
    return { x: ex, y: ey };
  }
  function setTarget(d, t) {
    var prev = d.target && d.target.type === 'dock' ? d.target.key : null, key = t.type === 'dock' ? t.key : null;
    if (prev && prev !== key) { var pm = d.cols[prev]; pm.open = false; layoutModel(d, pm); }
    if (key) {
      var m = d.cols[key];
      if (!m.open || m.k !== t.index) { m.open = true; m.k = t.index; layoutModel(d, m); }
      t.noop = m.home && t.index === m.phIndex;
    }
    d.target = t;
    /* outside every drawer the held section takes the floating panel's rim and shadow: a release makes a panel */
    if (d.sRim) d.sRim.set(t.type === 'float' ? 1 : 0);
  }

  /* ---------------------------------------------------------------- release, landing */
  function finishSectionDrag() {
    var d = drag, t = d.target || { type: 'float' }, id = d.id, v = d.vel.get();
    if (t.type === 'dock' && t.noop) { returnSection('drop'); return; }
    var snap = flipFirst();
    var L = landing = { kind: 'section', id: id, d: d, ph: null, float: t.type === 'float' };
    endDrag(d);
    killExtras(d);                       /* the landing placeholder takes over the gap */
    if (d.phTy) d.phTy.stop();
    if (t.type === 'float') {
      /* Released over empty space the panel keeps the hand's speed and glides to rest: a critically damped spring
       * aimed at x + v / w is a pure exponential glide (the speed only falls, nothing swings out and back). The
       * magnet and the screen edges apply to the place where it comes to rest. */
      var cap = M.maxSpeed, w = 2 * Math.PI / M.token('float').T;
      v = M.instant || M.reduced ? { x: 0, y: 0 } : { x: clampN(v.x, -cap, cap), y: clampN(v.y, -cap, cap) };
      var rest = snapFloat(id, d.floatPos.x + v.x / w, d.floatPos.y + v.y / w, FLOAT_W, d.boxH);
      rest = clampPos(rest.x, rest.y, FLOAT_W, d.boxH);
      floatTo(id, rest.x, rest.y);
      floatPanel(id).classList.add('is-landing');
    } else {
      L.ph = makePh(id, d.H);
      delete state.hidden[id];
      if (t.type === 'dock') {
        var m = d.cols[t.key];
        dockTo(id, t.drawer, t.column, m.sibs[t.index] ? m.sibs[t.index].id : null);
      } else dockTo(id, t.drawer, 0, null);
    }
    commit(t.type === 'float' ? 'float' : 'dock', { keep: t.type === 'float' ? null : t.drawer, flip: snap });
    if (t.type === 'pill') Dolly.rail.open(t.drawer);
    fly(L, 'drop', v);
  }
  /* Esc / blur / a drop on the same spot: back to the slot it came from; every gap closes, the home gap reopens */
  function returnSection(mode) {
    var d = drag, v = d.vel.get(), rev = d.reveal;
    var L = landing = { kind: 'section', id: d.id, d: d, ph: d.ph, float: d.src === 'float' };
    endDrag(d);
    Object.keys(d.cols).forEach(function (key) {
      var m = d.cols[key];
      m.open = m.home;
      if (m.home) m.k = m.phIndex;
      layoutModel(d, m);
    });
    if (rev) { mountDrawer(rev); repaintDrawer(rev); Dolly.rail.refresh(); }
    fly(L, mode, v);
  }
  function endDrag(d) {
    if (drag === d) drag = null;
    kit.pauseTooltips(false);
    clearSpring(d);
    stopAutoScroll(d);
    if (d.mag) { d.mag.sx.stop(); d.mag.sy.stop(); d.mag = null; }
    document.removeEventListener('scroll', onDragScroll, true);
    document.body.classList.remove('dl-dragging');
    Dolly.rail.syncHover();
    if (d.driver) { M.removeDriver(d.driver); d.driver = null; }
    d.reveal = null;
  }
  /* The flight: from where it is, with the speed it was thrown at, to its slot (or, released over empty space, to
   * where it is: it only settles). Shadow, scale and tilt settle ~50 ms after the move starts, so it visibly lands. */
  function fly(L, mode, v) {
    var d = L.d;
    var goal = function () {
      if (L.float) { var p = state.floats[L.id]; return p ? { x: p.x, y: p.y } : { x: d.cx, y: d.cy }; }
      if (L.ph && L.ph.parentNode) { var q = L.ph.getBoundingClientRect(); return { x: q.left - PAD, y: q.top - PAD }; }
      return { x: d.cx, y: d.cy };
    };
    L.goal = goal;
    L.mode = mode;
    L.held = false;
    L.settled = false;
    /* on its way nobody holds it any more: it takes the pointer again (a press on its title row catches it, a
     * press on one of its controls lands it and acts); a section that is fading away (Hide) does not */
    if (d.carrier && !L.hide) d.carrier.classList.add('is-landing');
    var g = goal(), dist = Math.sqrt((g.x - d.cx) * (g.x - d.cx) + (g.y - d.cy) * (g.y - d.cy)), speed = Math.sqrt(v.x * v.x + v.y * v.y);
    /* into a slot: the drop spring (longer for far drops, a little bounce only when thrown); a floating panel
     * and everything that travels by itself: float (never bounces) */
    var tok = mode === 'cancel' ? 'cancel' : (L.float || L.travel) ? 'float' : M.dropToken(dist, speed), check = function () { tryLand(L); };
    var paint = function () { paintCarrier(d); };
    d.sX = M.spring({ token: tok, value: d.cx, render: function (val) { d.cx = val; paint(); }, onRest: check });
    d.sY = M.spring({ token: tok, value: d.cy, render: function (val) { d.cy = val; paint(); }, onRest: check });
    if (L.float && !L.travel) {            /* a thrown panel never leaves the screen: the edges are walls */
      var lo = clampPos(-1e6, -1e6, FLOAT_W, d.boxH), hi = clampPos(1e6, 1e6, FLOAT_W, d.boxH);
      d.sX.walls(Math.min(lo.x, d.cx), Math.max(hi.x, d.cx));
      d.sY.walls(Math.min(lo.y, d.cy), Math.max(hi.y, d.cy));
    }
    [d.sLift, d.sScale, d.sTilt, d.sRim, d.sFade].forEach(function (s) { if (s) s.onRest = check; });
    L.started = true;
    d.sX.set(g.x, { v: v.x });
    d.sY.set(g.y, { v: v.y });
    /* let go from standstill (or sent off by a button): it starts at once instead of from rest; a release that
     * carries the hand's speed keeps that speed */
    var kickTok = mode === 'cancel' ? M.tokens.cancel : (L.float || L.travel) ? M.tokens.float : M.tokens.drop;
    if (speed < M.tokens.drop.stillBelow && kickTok.kick) { d.sX.kick(kickTok.kick); d.sY.kick(kickTok.kick); }
    var settle = function () {
      d.sLift.set(0);
      d.sScale.set(1);
      d.sTilt.set(0);
      if (d.sRim) d.sRim.set(L.rimTo !== undefined ? L.rimTo : (L.float ? 1 : 0));
      L.settled = true;
      tryLand(L);
    };
    /* A thing that travels by itself stays lifted for most of its way. One that hardly moves (Pop out floats a
     * section where it is) settles at once: held up for the whole 200 ms its lift would be a pulse on the spot. */
    var lt = M.tokens.lift, hold = L.travel ? lt.settleDelay + (lt.travelSettle - lt.settleDelay) * Math.min(dist / lt.travelAt, 1) : lt.settleDelay;
    if (M.instant) settle(); else L.timer = M.after(hold, settle);
    /* follow a slot that moves (a drawer sliding open, a card scrolling, a rail slot making room) */
    L.driver = M.addDriver(function () {
      if (landing !== L) return false;
      var p = goal();
      if (Math.abs(p.x - d.sX.to) > 0.01) d.sX.set(p.x);
      if (Math.abs(p.y - d.sY.to) > 0.01) d.sY.set(p.y);
    });
    tryLand(L);
  }
  function tryLand(L) {
    if (landing !== L || !L.settled) return;
    var d = L.d, all = [d.sX, d.sY, d.sLift, d.sScale, d.sTilt, d.sRim, d.sFade];
    for (var i = 0; i < all.length; i++) if (all[i] && !all[i].done) return;
    land(L);
  }
  function land(L) {
    if (landing !== L) return;
    landing = null;
    if (L.timer) L.timer.cancel();
    var d = L.d;
    [d.sX, d.sY, d.sLift, d.sScale, d.sTilt, d.sRim, d.sFade].forEach(function (s) { if (s) { s.onRest = null; s.stop(); } });
    if (L.driver) M.removeDriver(L.driver);
    var rt = S[L.id], el = rt.el;
    el.classList.remove('is-held');
    if (L.ph && L.ph.parentNode) {
      var ph = L.ph;
      ph.parentNode.replaceChild(el, ph);
      /* the home placeholder may still be sliding back: the section takes over its motion (and its divider) */
      if (ph === d.ph && d.phTy && d.phTy.x) {
        var sp = secSpring(L.id);
        sp.x = d.phTy.x; sp.v = d.phTy.v;
        d.phTy.stop();
        sp.set(0, { token: 'makeRoom' });
      }
      if (d.phTy) d.phTy.stop();
    } else mount();                     /* a floating panel, or a drawer that was rebuilt meanwhile */
    if (rt.floatEl) rt.floatEl.classList.remove('is-drag-source', 'is-landing');
    if (!L.hide) holdTools(rt);         /* its grip and tools do not blink or get cut off as it lands */
    if (d.carrier && d.carrier.parentNode) d.carrier.parentNode.removeChild(d.carrier);
  }
  /* land whatever is still flying, now (a new pick-up, a commit, load / reset) */
  function finishLanding() {
    var L = landing;
    if (!L) return;
    if (L.goal) { var g = L.goal(); L.d.cx = g.x; L.d.cy = g.y; }
    land(L);
  }
  /* ---------------------------------------------------------------- catching a section in flight
   * A section on its way takes the pointer again (.is-landing). How far it still has to go decides what a press on
   * its title row means: within CATCH_NEAR px it is as good as there (a critically damped spring spends a long time
   * on its last pixels), so it lands and the press is an ordinary one. Further out the hand catches it: the flight
   * stops where it is and the section is lifted again; a move past the drag threshold carries it on from that very
   * place (no jump), a release without a move lets it fly on to where it was going. */
  var CATCH_NEAR = 3;
  function flightLeft(L) {
    if (!L.goal) return 0;
    var g = L.goal();
    return Math.max(Math.abs(g.x - L.d.cx), Math.abs(g.y - L.d.cy));
  }
  function holdFlight(L) {
    var d = L.d;
    if (L.timer) { L.timer.cancel(); L.timer = null; }
    if (L.driver) { M.removeDriver(L.driver); L.driver = null; }
    [d.sX, d.sY].forEach(function (s) { if (s) { s.onRest = null; s.stop(); } });
    L.settled = false;
    L.held = true;
    d.sLift.set(1);
    d.sScale.set(M.liftScale(d.w));
    d.sTilt.set(0);
  }
  function releaseFlight(L) {
    if (landing !== L || !L.held) return;
    fly(L, L.mode || 'drop', { x: 0, y: 0 });
  }
  /* A press on a control inside something that still flies (a slider or a button in the section's body; a pill).
   * Title rows are handled above (catch); their tools act on the flying section as it is (Pop out, Return and Hide
   * go on from where it is drawn). As good as there: it lands now, and the control acts from where it really is.
   * Still on its way: the press does nothing. The control is moving, so landing it would pull it out from under
   * the pointer and a slider would read the pointer against a track that is somewhere else. (Until now the press
   * went straight through the flying section to whatever lay under it.) */
  var eatClick = false;
  function onFlightPress(e) {
    eatClick = false;
    var L = landing;
    if (!L || !L.started || !L.d.carrier || !e.target || !L.d.carrier.contains(e.target)) return;
    if (e.target.closest && e.target.closest('.dl-trow')) return;
    if (flightLeft(L) <= CATCH_NEAR) { finishLanding(); return; }
    eatClick = true;
    e.preventDefault();
    e.stopPropagation();
  }
  function onFlightClick(e) {
    if (!eatClick) return;
    eatClick = false;
    e.preventDefault();
    e.stopPropagation();
  }
  /* the click of that press comes right after its pointerup; a click that comes later (a key) is not that click */
  function onFlightUp() { if (eatClick) setTimeout(function () { eatClick = false; }, 0); }

  /* ---------------------------------------------------------------- travel without a hand
   * Pop out, Return and Hide (buttons, menus, the API) are never a jump cut: the section goes the way a dropped one
   * does, in the same carrier with the same landing, only nobody holds it. It lifts (shadow, scale; the floating
   * rim fades in or out on the way), flies on the float spring to its new place and settles there; the gap it
   * leaves and the room it needs are the columns' own FLIP on makeRoom. Hide: it fades where it is while the gap
   * closes. Show: it fades in while the room opens. An action on a section that is still flying starts from where
   * it is drawn, at the speed it has. Reduced motion: at once (Show and Hide keep their fade). */
  function travelFrom(id) {
    var rt = S[id], from = null;
    if (landing && landing.id === id && landing.started) {
      var d0 = landing.d;
      from = { x: d0.cx, y: d0.cy, vx: d0.sX ? d0.sX.v : 0, vy: d0.sY ? d0.sY.v : 0, H: d0.H, rim: d0.sRim ? d0.sRim.x : 0,
        lift: d0.sLift ? d0.sLift.x : 0, scale: d0.sScale ? d0.sScale.x : 1, opacity: d0.sFade ? d0.sFade.x : 1, float: false,
        liftV: d0.sLift ? d0.sLift.v : 0, scaleV: d0.sScale ? d0.sScale.v : 0, ox: d0.grabX, oy: d0.grabY };
    }
    if (landing) finishLanding();
    var op = 1;
    if (rt.fadeS && !rt.fadeS.done) op = rt.fadeS.x;
    clearFade(rt);
    if (from || state.hidden[id] || (drag && drag.id === id)) return from;
    var r = rt.el.getBoundingClientRect();
    if (!r.width || !r.height || r.bottom <= 0) return null;        /* not on screen (a closed drawer): nothing to see */
    var fl = !!state.floats[id];
    return { x: r.left - PAD, y: r.top - PAD, vx: 0, vy: 0, H: r.height, rim: fl ? 1 : 0, lift: 0, scale: 1, opacity: op, float: fl };
  }
  function travel(id, from, mode, belowId) {
    if (!from || (drag && drag.id === id)) return;
    var rt = S[id], el = rt.el, loc = layout.locate(id), hide = mode === 'hide';
    var toFloat = !hide && !!loc && loc.type === 'float';
    if (M.reduced && !hide) return;
    if (!hide && !toFloat && !el.getClientRects().length) return;
    if (landing) finishLanding();
    var boxH = from.H + PAD * 2;
    var d = { kind: 'section', id: id, src: from.float ? 'float' : 'dock', H: from.H, w: FLOAT_W, boxH: boxH,
      grabX: FLOAT_W / 2, grabY: boxH / 2, cx: from.x, cy: from.y, cols: {}, ph: null, phTy: null };
    var L = landing = { kind: 'section', id: id, d: d, ph: null, float: toFloat, travel: true, hide: hide, rimTo: hide ? from.rim : (toFloat ? 1 : 0) };
    if (toFloat) floatPanel(id).classList.add('is-landing');
    else if (!hide) { L.ph = makePh(id, el.getBoundingClientRect().height); el.parentNode.replaceChild(L.ph, el); }
    if (rt.ty) rt.ty.jump(0);
    el.style.transform = '';
    dropTools(rt);
    d.carrier = makeCarrier();
    d.carrier.appendChild(el);
    el.classList.add('is-held');
    liftSprings(d, from.rim);
    if (!M.instant) { d.sLift.x = Math.max(d.sLift.x, from.lift); d.sScale.x = Math.max(d.sScale.x, from.scale); }
    if (hide) {
      d.sLift.set(0);
      d.sScale.set(1);
      d.sFade = M.spring({ token: 'fade', value: from.opacity, kind: 'opacity', render: function (v) { d.carrier.style.opacity = String(clampN(v, 0, 1)); } });
      d.carrier.style.opacity = String(from.opacity);
      d.sFade.set(0);
      /* The section below slides up into this place while this one fades there: it covers it. What fades is cut
       * off 41 px (the pitch between two sections) above the title that comes up, on that section's own spring,
       * so the two are never drawn through each other (the mirror image of Show, see fadeIn). */
      var below = belowId && !from.float ? S[belowId] : null;
      if (below && below.ty && !below.ty.done && below.ty.x > 0.5 && !M.instant) {
        var car = d.carrier, rest = below.el.getBoundingClientRect().top - below.ty.x - PITCH - d.cy;
        below.uncover = function (x) {
          if (landing !== L || !car.parentNode) { below.uncover = null; return; }
          car.style.clipPath = 'inset(0 0 ' + (Math.round(Math.max(0, boxH - rest - x) * 100) / 100) + 'px 0)';
          if (x <= 0.5 || below.ty.done) below.uncover = null;
        };
        below.uncover(below.ty.x);
      }
    } else if (d.sRim) d.sRim.set(L.rimTo);
    fly(L, 'travel', { x: from.vx, y: from.vy });
  }
  /* Show: the section (or its floating panel) fades in while the room for it opens.
   * In a column the room opens by the section below sliding down from where it was, and that place is the very
   * place the shown section fades in at: for the length of the slide two sections were drawn through each other.
   * So the shown one is uncovered by the one below: it is clipped at the edge of the room that has opened so far
   * (41 px above the title below, the pitch between two sections), and the divider under it travels with the
   * section below. Both follow that section's own spring; nothing is left at rest. */
  function clearFade(rt) {
    if (rt.fadeS) rt.fadeS.stop();
    if (rt.fadeNode) { rt.fadeNode.style.opacity = ''; rt.fadeNode.style.clipPath = ''; }
    if (rt.fadeBelow) { rt.fadeBelow.uncover = null; rt.fadeBelow = null; }
    if (rt.fadeDiv) { rt.fadeDiv.style.transform = ''; rt.fadeDiv = null; }
  }
  function fadeIn(id) {
    var rt = S[id], loc = layout.locate(id), node = loc && loc.type === 'float' ? rt.floatEl : rt.el;
    if (M.instant || !node) return;
    clearFade(rt);
    rt.fadeNode = node;
    rt.fadeS = M.spring({ token: 'fade', value: 0, kind: 'opacity',
      render: function (v) { node.style.opacity = String(clampN(v, 0, 1)); },
      onRest: function () { node.style.opacity = ''; } });
    node.style.opacity = '0';
    rt.fadeS.set(1);
    if (node !== rt.el) return;
    var div = node.nextElementSibling, below = null;
    if (!div || !div.classList.contains('dl-divider')) div = null;
    for (var n = node.nextElementSibling; n && !below; n = n.nextElementSibling) { var sid = n.getAttribute('data-section-id'); if (sid) below = S[sid]; }
    if (!below || !below.ty || below.ty.done || below.ty.x > -0.5) return;
    rt.fadeBelow = below;
    rt.fadeDiv = div;
    below.uncover = function (x) {
      var open = x < -0.5 && !below.ty.done && below.el.parentNode === node.parentNode;
      node.style.clipPath = open ? 'inset(0 0 ' + (Math.round(-x * 100) / 100) + 'px 0)' : '';
      if (div) div.style.transform = open ? ty(x) : '';
      if (!open) { below.uncover = null; rt.fadeBelow = null; rt.fadeDiv = null; }
    };
    below.uncover(below.ty.x);
  }

  /* ---------------------------------------------------------------- FLIP inside columns (drops and menu moves) */
  function eachColumn(fn) {
    drawerDefs.forEach(function (dd) { Dolly.rail.item(dd.id).colEls.forEach(function (colEl, c) { fn(dd.id, c, colEl); }); });
  }
  function flipFirst() {
    var snap = { pos: {}, h: {}, card: {} };
    drawerDefs.forEach(function (dd) { if (Dolly.rail.isOpen(dd.id)) snap.card[dd.id] = Dolly.rail.item(dd.id).card.getBoundingClientRect().height; });
    eachColumn(function (did, c, colEl) {
      if (!Dolly.rail.isOpen(did) || colEl.classList.contains('is-hidden')) return;
      var cr = colEl.getBoundingClientRect(), key = did + ':' + c;
      snap.h[key] = cr.height;
      for (var i = 0; i < colEl.children.length; i++) {
        var el = colEl.children[i], sid = el.getAttribute('data-section-id');
        if (sid) snap.pos[sid] = { key: key, y: el.getBoundingClientRect().top - cr.top };
      }
    });
    return snap;
  }
  /* after the DOM changed: each section that stayed in its column slides from where it was drawn to its new place;
   * a column that got shorter shrinks on a spacer instead of jumping */
  function flipLast(snap) {
    eachColumn(function (did, c, colEl) {
      var i, k, key = did + ':' + c, shown = Dolly.rail.isOpen(did) && !colEl.classList.contains('is-hidden');
      for (i = 0; i < colEl.children.length; i++) { k = colEl.children[i]; if (k.classList.contains('dl-divider')) k.style.transform = ''; }
      var cr = shown ? colEl.getBoundingClientRect() : null;
      for (i = 0; i < colEl.children.length; i++) {
        var el = colEl.children[i], sid = el.getAttribute('data-section-id');
        if (!sid) continue;
        var sp = S[sid].ty, was = snap.pos[sid];
        if (shown && was && was.key === key) {
          var x = sp ? sp.x : 0, dy = was.y - (el.getBoundingClientRect().top - cr.top - x);
          if (Math.abs(dy) >= 0.5 || x) { sp = secSpring(sid); sp.x = dy; sp.set(0, { token: 'makeRoom' }); }
        } else if (sp && sp.x) sp.jump(0);
        if (sp && sp.x) paintUnit(el, sp.x);
      }
      if (shown && snap.h[key] !== undefined) {
        var lost = snap.h[key] - cr.height;
        if (lost >= 0.5) shrinkSpacer(colEl, lost);
      }
    });
    /* a drawer that got taller (a section came back, was shown or moved in): its lower edge comes down with the
     * room that opens, instead of being there at once */
    drawerDefs.forEach(function (dd) {
      if (snap.card[dd.id] === undefined || !Dolly.rail.isOpen(dd.id)) return;
      var gained = Dolly.rail.item(dd.id).card.getBoundingClientRect().height - snap.card[dd.id];
      if (gained >= 0.5) growDrawer(dd.id, gained);
    });
  }
  /* The card takes its new height at once in the layout (the sections inside slide to their places by FLIP). What
   * is drawn follows on the same spring: the card is clipped by what is still to come and the handle rides that
   * much higher, so the drawer's lower edge and the sections move as one thing. Only clip-path and a transform
   * change, nothing is laid out again; both are gone at rest. */
  var growS = Object.create(null);
  function paintGrow(did, x) {
    var it = Dolly.rail.item(did);
    x = x > 0 ? x : 0;
    var r = Math.round(x * 100) / 100;
    if (Dolly.rail.edges && Dolly.rail.edges()) {
      /* side edges (OVERLAY-SPEC A3): the handle strip runs beside the card, full height: the whole drawer is clipped
       * by what is still to come, its outer corners keep their radius */
      var right = Dolly.rail.sideOf(did) === 'right';
      it.drawer.style.clipPath = x ? 'inset(0 0 ' + r + 'px 0 round ' + (right ? '31px 0 0 31px' : '0 31px 31px 0') + ')' : '';
      return;
    }
    it.card.style.clipPath = x ? 'inset(0 0 ' + r + 'px 0)' : '';
    it.handle.style.transform = x ? 'translate3d(0,' + (-r) + 'px,0)' : '';
  }
  function growDrawer(did, gained) {
    var s = growS[did];
    if (!s) s = growS[did] = M.spring({ token: 'makeRoom', value: 0, min: 0, render: function (x) { paintGrow(did, x); }, onRest: function () { paintGrow(did, 0); } });
    s.x = (s.done ? 0 : Math.max(0, s.x)) + gained;       /* one that is still coming down keeps its speed */
    if (s.done) s.v = 0;
    s.set(0, { token: 'makeRoom' });
  }
  function shrinkSpacer(colEl, lost) {
    var sp = h('div', { 'class': 'dl-spacer dl-keep', 'aria-hidden': 'true' });
    var grow = function (v) { sp.style.height = Math.round(Math.max(0, v)) + 'px'; };
    grow(lost);
    colEl.appendChild(sp);
    M.spring({ token: 'makeRoom', value: lost, render: grow, onRest: function () { if (sp.parentNode) sp.parentNode.removeChild(sp); } }).set(0);
  }

  /* ---------------------------------------------------------------- UX5 controls builder: ctx.reflow(fn), the hook
   * for a section whose own content changes its height (the Campaths list gets or loses a row; drawers/campaths.js).
   * The section runs its rebuild through this. The new height is in the layout at once, and everything outside the
   * section follows on makeRoom, in the frame the rows inside start to slide:
   *   docked: the columns' own FLIP (flipFirst / flipLast): the sections below slide, a column that got shorter
   *     shrinks on its spacer, a drawer that got taller comes down with growDrawer; and the divider under this
   *     section, which flipLast leaves alone because the section itself did not move, rides the same way (the
   *     section's tail spring, painted by paintUnit).
   *   floating: the panel's height goes from what is drawn to the new one (whole pixels, clipped meanwhile).
   * Returns true when it animates. It does not (fn simply runs, false) with motion.instant, reduced motion, a closed
   * drawer, a hidden or collapsed section, and while anything is dragged or still landing. */
  function reflowSection(id, fn) {
    var rt = S[id], el = rt.el, loc = state ? layout.locate(id) : null;
    var live = !!loc && !loc.hidden && !M.instant && !M.reduced && !drag && !landing && !railSettle && !state.collapsed[id] && !rt.animating &&
      !stage.classList.contains('no-anim') && (loc.type === 'float' || Dolly.rail.isOpen(loc.drawer)) && el.getClientRects().length > 0;
    if (!live) {
      fn();
      if (drag && drag.kind === 'section') { markStale(drag); sectionDragMove(drag.lastX, drag.lastY); }     /* its slots have new sizes */
      return false;
    }
    if (loc.type === 'float') {
      var f = rt.floatEl, s = rt.floatH, h0 = f.getBoundingClientRect().height;
      fn();
      f.style.height = '';
      var h1 = f.getBoundingClientRect().height;
      if (!s) {
        s = rt.floatH = M.spring({ token: 'makeRoom', value: h1, kind: 'px',
          render: function (x) { f.style.height = Math.round(x) + 'px'; f.style.overflow = 'hidden'; },
          onRest: function () { f.style.height = ''; f.style.overflow = ''; } });
      }
      if (s.done) s.v = 0;
      s.x = h0;
      s.set(h1, { token: 'makeRoom' });
      return true;
    }
    var snap = flipFirst(), was = el.getBoundingClientRect().height, t = rt.tailS;
    fn();
    flipLast(snap);
    if (!t) {
      t = rt.tailS = M.spring({ token: 'makeRoom', value: 0,
        render: function (x) { el._dlTail = x; paintUnit(el, rt.ty ? rt.ty.x : 0); },
        onRest: function () { el._dlTail = 0; paintUnit(el, rt.ty ? rt.ty.x : 0); } });
    }
    if (t.done) { t.x = 0; t.v = 0; }
    t.x += was - el.getBoundingClientRect().height;      /* its lower edge is drawn where it was, and goes from there */
    t.set(0, { token: 'makeRoom' });
    return true;
  }

  /* ---------------------------------------------------------------- rail drag (UX5): slide on the rail
   * Kara: "when you take the drawer i want it to be attached not detached." A pill or an open drawer that is dragged
   * never leaves the top edge. It stays in its own slot, and the slot slides along the edge with the hand, 1:1 in x
   * (its slot spring is put where the hand is). Nothing is lifted, scaled, shaded or tilted and nothing moves in y.
   * An open drawer stays open and slides as one body. A closed pill hangs in its hover shape while it is held.
   *
   * The whole top edge is one track with walls at x 59 and innerWidth - 59; the left and the right group are two
   * stacks on it. The held thing belongs to the half of the screen its centre is in and takes the place whose gap
   * is nearest to it; the gap is as wide as the thing itself (65, 400 or 810). So a neighbour of width w gives way
   * when the held thing has moved (w + 5) / 2 toward it: a pill after 35 px, an open drawer after 202.5 px, a wide
   * one after 407.5 px (heavy things move late). After a change of place the next change waits until the pointer
   * has moved max(4, w / 15) px, so nothing flickers at a threshold. The neighbours pass behind the held thing.
   * Past a wall the hand gets a little give (the railWall token) and no more.
   *
   * Contact (the push token): the held slot is a rigid block. A neighbour stays put until the block's edge has
   * closed the 5 px gap to 2 px, then the hand carries it; it gives less and less (giveOf) and at the hop it slips to
   * the other side with a kick. The slots behind it are shoved by contact: paintSide draws a whole side once per
   * frame, outward from the gap, and lets no gap get smaller than 2 px. Contact is worked out from the places things
   * rest in (railLayout), never from what is drawn, so it cannot feed back into itself. A slot is drawn at its
   * spring plus its push (rail.pushSlot). When the places change, what is drawn is folded into the springs first
   * (foldPushes / unfoldDirect), so nothing jumps. Heavy neighbours give less and hop slower.
   * A slot that comes to be next to the held thing (a hop, a change of side, Esc) while the held thing already
   * overlaps it only counts the depth beyond that overlap (d.rearm): the pill that was just passed is not shoved the
   * other way, past its new place, while the hand goes on (it used to be, by up to 7.6 px, and drifted back). Pushed
   * slots stop at the rail ends (a neighbour never goes past x 59), and the row rule only holds apart two slots that
   * are in order: a slot that a drawer's open or close slides across another is not pushed by it.
   *
   * Release: the order is committed at once (layout.moveDrawer), every slot goes on from where it is drawn, and the
   * held slot slides into its place on the drop spring with the hand's speed; the rail ends are walls for it.
   * Cancel: home on the cancel spring, and a drawer this drag had to close opens again. The slot stays above
   * everything else (.is-held) until it rests. With reduced motion the held thing still follows the hand; the
   * neighbours and the release jump. */
  var railSettle = null;       // a pill or drawer that was let go and still slides into its slot (its drag record)
  function slotW(id) {
    return Dolly.rail.isOpen(id) ? Dolly.rail.widthOf(id) : PILL_W;
  }
  /* where the slots of one side sit (page x, computed, never measured), with a gap gapW wide at gapAt (or none) */
  function railLayout(side, ids, gapAt, gapW) {
    var n = ids.length, w = ids.map(slotW), total = 0, i, lefts = [], gapLeft = null;
    if (gapAt === undefined) gapAt = null;
    gapW = gapW || PILL_W;
    for (i = 0; i < n; i++) total += w[i] + (i ? RAIL_GAP : 0);
    if (gapAt !== null) total += gapW + (n ? RAIL_GAP : 0);
    var x = side === 'left' ? RAIL_EDGE : window.innerWidth - RAIL_EDGE - total;
    for (i = 0; i <= n; i++) {
      if (i === gapAt) { gapLeft = x; x += gapW + RAIL_GAP; }
      if (i === n) break;
      lefts.push(x);
      x += w[i] + RAIL_GAP;
    }
    return { lefts: lefts, w: w, gapLeft: gapLeft };
  }
  /* where the page lays every slot of a side out right now (the DOM order, no gap), by drawer id */
  function restLefts(side) {
    var ids = state.rail[side], l = railLayout(side, ids, null), o = {};
    ids.forEach(function (id, i) { o[id] = l.lefts[i]; });
    return o;
  }
  function others(side, id) { return state.rail[side].filter(function (o) { return o !== id; }); }
  /* the place on `side` whose gap is nearest to the held thing */
  function nearestPlace(d, side) {
    var ids = others(side, d.id), best = 0, bestD = Infinity;
    for (var k = 0; k <= ids.length; k++) {
      var dist = Math.abs(d.hx - railLayout(side, ids, k, d.W).gapLeft);
      if (dist < bestD - 1e-6) { bestD = dist; best = k; }
    }
    return best;
  }
  /* The two groups never overlap. A held open drawer that makes its side too long closes the open drawer of the
   * other side (widths from the places things are going to, as rail.fit does at rest). The drag remembers it. */
  /* A drawer that this drag closes or opens again moves slots by itself (rail.js aims them at their new places in
   * the row and gives them the click's push). During a drag the places are this drag's: every slot keeps the speed
   * it had, and railRetarget aims it. */
  function quietly(fn) {
    var R = Dolly.rail, v = {};
    drawerDefs.forEach(function (dd) { v[dd.id] = R.slotSpring(dd.id).v; });
    fn();
    drawerDefs.forEach(function (dd) { var sp = R.slotSpring(dd.id); if (!sp.done) sp.v = v[dd.id]; });
  }
  /* the place the held thing has: where the hand has it, or (let go) where it is in the row now */
  function heldPlace(d) {
    if (drag === d) return { side: d.pside, k: d.pk };
    var side = Dolly.rail.sideOf(d.id);
    return { side: side, k: state.rail[side].indexOf(d.id) };
  }
  /* where the held slot is drawn (page x). In the hand an open drawer moves by whole pixels: its text stays sharp. */
  function heldLeft(d) {
    if (drag !== d) return restLefts(Dolly.rail.sideOf(d.id))[d.id] + Dolly.rail.slotSpring(d.id).x;
    var rest = restLefts(d.side0)[d.id], off = d.cx - rest;
    return rest + (d.open ? Math.round(off) : off);
  }
  /* a neighbour's weight: a pill moves on makeRoom, an open drawer as slowly as one that closes */
  function weightToken(w) { return w > 400 ? 'drawerClose810' : w > PILL_W ? 'drawerClose' : 'makeRoom'; }
  /* how far a neighbour of width w has given way when the held edge is e px past the point of contact. It starts
   * 1:1 with the hand and ends at a few percent of its speed; never more than the give. Whole pixels for an open
   * drawer (a slow hand must not make its text shimmer). */
  function giveOf(e, w) {
    var P = M.tokens.push;
    if (e <= 0 || M.instant || M.reduced) return 0;
    var G = w > 400 ? P.giveWide : w > PILL_W ? P.giveDrawer : P.give, u = G > 0 ? e * G / (G + e) : 0;
    return w > PILL_W ? Math.round(u) : u;
  }
  /* every other slot goes to its place in the row the held thing would leave behind (translateX springs).
   * -> the slots that got a new place on `hopSide` (the side on which the held thing just changed places): they
   * slip to its other side, and railHop gives them the push of the hand. */
  function railRetarget(d, hopSide) {
    var R = Dolly.rail, pl = heldPlace(d), hopped = [];
    ['left', 'right'].forEach(function (side) {
      var ids = others(side, d.id), now = restLefts(side), want = railLayout(side, ids, pl.side === side ? pl.k : null, d.W);
      ids.forEach(function (o, i) {
        var sp = R.slotSpring(o), to = want.lefts[i] - now[o];
        if (Math.abs(to - sp.to) < 0.01) return;
        sp.walls();
        sp.set(to, { token: weightToken(want.w[i]) });
        if (hopSide === side) hopped.push({ sp: sp, w: want.w[i] });
      });
    });
    return hopped;
  }
  /* The held thing has a new place. What is drawn is folded into the springs, the slots are aimed at their new
   * places, the give the hand still holds is taken out again, and only then the slot that changes side gets its
   * kick: its first frame already moves (about 10 px for a pill), with no jump, and its speed only falls from there.
   * A hop longer than kickWithin (a pill behind a held drawer) starts from standstill. */
  function railHop(d, hopSide, before) {
    var P = M.tokens.push;
    foldPushes();
    var hopped = railRetarget(d, hopSide);
    rearm(d, before);
    unfoldDirect(d);
    hopped.forEach(function (hp) {
      if (Math.abs(hp.sp.to - hp.sp.x) <= P.kickWithin) hp.sp.kick(hp.w > PILL_W ? M.tokens[weightToken(hp.w)].kick : P.hopKick);
    });
  }
  /* what is drawn becomes the springs' own (push 0): after this the places may change and nothing jumps */
  function foldPushes() {
    var R = Dolly.rail;
    drawerDefs.forEach(function (dd) {
      var u = R.slotPush(dd.id);
      if (!u) return;
      var sp = R.slotSpring(dd.id);
      sp.x += u;
      R.pushSlot(dd.id, 0);
      sp.set(sp.to, { token: weightToken(slotW(dd.id)) });       /* it goes back by itself unless the next paint holds it */
    });
  }
  /* and the give the next paint adds again for the two slots the held thing touches is taken out of their springs */
  function unfoldDirect(d) {
    var R = Dolly.rail, P = M.tokens.push, pl = heldPlace(d), ids = others(pl.side, d.id), lay = railLayout(pl.side, ids, pl.k, d.W);
    var p = heldLeft(d) - lay.gapLeft, take = function (i, g) {
      if (!g) return;
      var sp = R.slotSpring(ids[i]);
      sp.x -= g;
      sp.set(sp.to);
    };
    if (pl.k < ids.length) take(pl.k, contactGive(d, ids[pl.k], p - P.slack, lay.w[pl.k]));
    if (pl.k > 0) take(pl.k - 1, -contactGive(d, ids[pl.k - 1], -p - P.slack, lay.w[pl.k - 1]));
  }
  /* the two groups with drawer o open as well do not overlap (rail.js rail.overlaps, from the model's places) */
  function fitsOpen(o) {
    if (edgesOn()) return true;                          /* the side edges never reach each other (rail.overlaps) */
    var R = Dolly.rail, r = layout.getRail(), ext = function (ids) {
      return ids.reduce(function (s, id, i) { return s + (id === o || R.isOpen(id) ? R.widthOf(id) : PILL_W) + (i ? RAIL_GAP : 0); }, 0);
    };
    return RAIL_EDGE + ext(r.left) + RAIL_GAP <= window.innerWidth - RAIL_EDGE - ext(r.right);
  }
  /* the give of a slot next to the held thing, e px deep in contact; a slot that came there already overlapped only
   * counts what goes beyond that, until the contact has ended once */
  function contactGive(d, id, e, w) {
    var r = d.rearm && d.rearm[id];
    if (r) { if (e <= 0) delete d.rearm[id]; else e -= r; }
    return giveOf(e, w);
  }
  /* the two slots next to the gap of the held thing, with how deep the held thing is in them (px, before the give) */
  function adjacent(d) {
    var P = M.tokens.push, pl = heldPlace(d), ids = others(pl.side, d.id), lay = railLayout(pl.side, ids, pl.k, d.W), p = heldLeft(d) - lay.gapLeft, o = {};
    if (pl.k < ids.length) o[ids[pl.k]] = { e: p - P.slack, dir: 1 };          /* the slot after the gap */
    if (pl.k > 0) o[ids[pl.k - 1]] = { e: -p - P.slack, dir: -1 };             /* the slot before it */
    return o;
  }
  /* the held thing has a new place: a slot that is next to it now and was not before, or was on its other side (the
   * pill it just passed), counts from where it is */
  function rearm(d, before) {
    var now = adjacent(d);
    if (!d.rearm) d.rearm = {};
    Object.keys(now).forEach(function (id) {
      var b = before && Object.prototype.hasOwnProperty.call(before, id) ? before[id] : null;
      if (b && b.dir === now[id].dir) return;
      if (now[id].e > 0) d.rearm[id] = now[id].e; else delete d.rearm[id];
    });
  }
  /* One side, drawn once, outward from the gap: slot = its place + its spring + the give of the hand (the two slots
   * the held thing touches), and never closer than minGap to the slot before it (so a row closes up like blocks
   * pushed together, and a slow drawer holds back a pill that follows it). */
  function paintSide(d, side, hl) {
    var R = Dolly.rail, P = M.tokens.push, ids = others(side, d.id), n = ids.length, live = !(M.instant || M.reduced);
    if (!n) return;
    var pl = heldPlace(d), k = pl.side === side ? pl.k : null, now = restLefts(side), lay = railLayout(side, ids, k, d.W);
    var p = k === null ? 0 : hl - lay.gapLeft, i, w, base, left, u, edge = null, prevLeft = null, hit, acc;
    /* the ends of the rail: a push never takes a slot past the left group's start or the right group's end, and the
     * slots between keep the 2 px row gap there too: a row pushed against an end stops there as one (loAt / hiAt:
     * the furthest a slot may go; a flat end let the gap behind the end slot close to 0.5 px and less: railcross) */
    var loAt = [], hiAt = [];
    for (i = 0, acc = RAIL_EDGE; i < n; i++) { loAt[i] = side === 'left' ? acc : -Infinity; acc += lay.w[i] + P.minGap; }
    for (i = n - 1, acc = window.innerWidth - RAIL_EDGE; i >= 0; i--) { hiAt[i] = side === 'right' ? acc : Infinity; acc -= lay.w[i] + P.minGap; }
    for (i = k === null ? 0 : k; i < n; i++) {                 /* right of the gap */
      w = lay.w[i]; base = now[ids[i]] + R.slotSpring(ids[i]).x; left = base; hit = false;
      if (i === k) left += contactGive(d, ids[i], p - P.slack, w);
      if (live && edge !== null && left < edge + P.minGap && left > prevLeft) { left = edge + P.minGap; hit = true; }
      if (left + w > hiAt[i]) left = Math.max(base, hiAt[i] - w);
      u = live ? left - base : 0;
      if (hit && w > PILL_W) u = Math.ceil(u - 1e-6);
      R.pushSlot(ids[i], u);
      edge = base + u + w; prevLeft = base + u;
    }
    edge = null;
    for (i = (k === null ? 0 : k) - 1; i >= 0; i--) {          /* left of the gap */
      w = lay.w[i]; base = now[ids[i]] + R.slotSpring(ids[i]).x; left = base; hit = false;
      if (i === k - 1) left -= contactGive(d, ids[i], -p - P.slack, w);
      if (live && edge !== null && left + w > edge - P.minGap && left < edge) { left = edge - P.minGap - w; hit = true; }
      if (left < loAt[i]) left = Math.min(base, loAt[i]);
      u = live ? left - base : 0;
      if (hit && w > PILL_W) u = Math.floor(u + 1e-6);
      R.pushSlot(ids[i], u);
      edge = base + u;
    }
  }
  function paintSides(d) { var hl = heldLeft(d); paintSide(d, 'left', hl); paintSide(d, 'right', hl); }
  /* the held slot is where the hand is, and the rows are drawn against it */
  function paintHeld(d) {
    Dolly.rail.slotSpring(d.id).jump(heldLeft(d) - restLefts(d.side0)[d.id]);
    paintSides(d);
  }
  /* After the springs of a frame the rows are drawn again: a slot is never a frame behind the one that pushes it.
   * In the hand: if anything else moved the rail meanwhile (a drawer opened or closed by a key), the held slot is
   * still with the hand and the others still go where this drag wants them. Let go: the slot that slides into its
   * place still pushes what it touches (a thrown one swings a little past its place and nudges its neighbour). */
  function railFrame(d) {
    if (drag === d) { railRetarget(d); paintHeld(d); return; }
    if (railSettle !== d) return;
    paintSides(d);
    if (d.landed && railAtRest()) railDone(d);
  }
  function railAtRest() { return drawerDefs.every(function (dd) { return Dolly.rail.slotSpring(dd.id).done; }); }
  /* ---------------------------------------------------------------- Stage side edges: reorder a button by drag
   * Kara 12-18. The held button follows the pointer 1:1 along its edge (a soft give past the first and last place);
   * the others make room on the makeRoom spring as it passes half a place; on release the order is saved
   * (layout.moveDrawer) and rail.flip carries every button from where it is drawn into its place. Esc, a second
   * button or pointercancel send everything home. Only while no drawer of that edge is open: an open drawer has its
   * edge to itself (the other buttons are out of sight), so there is nothing to reorder against. */
  var edgeSettle = null;
  function edgeIds(side) {
    var g = Dolly.rail.group(side);
    return g ? Array.prototype.filter.call(g.children, function (c) { return !c.classList.contains('is-off') && c.getAttribute('data-drawer'); })
      .map(function (c) { return c.getAttribute('data-drawer'); }) : [];
  }
  function edgeCanDrag(id) {
    var R = Dolly.rail, side = R.sideOf(id);
    if (edgeIds(side).length < 2) return false;
    return !R.openIds().some(function (o) { return R.sideOf(o) === side; });
  }
  function startEdgeDrag(p) {
    kit.closeMenus();
    kit.pauseTooltips(true);
    var R = Dolly.rail, id = p.id, side = R.sideOf(id), ids = edgeIds(side), k0 = ids.indexOf(id);
    var tops = ids.map(function (o) { return R.item(o).slot.getBoundingClientRect().top - R.slotSpring(o).x; });
    var pitch = ids.length > 1 ? (tops[ids.length - 1] - tops[0]) / (ids.length - 1) : 70;
    R.press(id, false);
    var sp = R.slotSpring(id);
    sp.onRest = null;
    sp.walls();
    var d = drag = { kind: 'edge', id: id, side: side, ids: ids, k0: k0, k: k0, pitch: pitch, y0: p.y0, base: sp.x,
      lastX: p.x0, lastY: p.y0, vel: M.tracker(), moved: false };
    d.vel.add(p.x0, p.y0);
    R.item(id).slot.classList.add('is-held');
    stage.classList.add('dl-rail-drag');
    R.raise();
    document.body.classList.add('dl-dragging');
    R.holdPill(id, true);
    R.syncHover(true, id);
  }
  function edgeDragMove(y) {
    var d = drag, R = Dolly.rail, n = d.ids.length;
    var dy = y - d.y0 + d.base, lo = -d.k0 * d.pitch, hi = (n - 1 - d.k0) * d.pitch;
    var inside = clampN(dy, lo, hi), over = dy - inside;
    /* past the first or last place it gives a little (at most 14 px), it never leaves its edge */
    var drawn = inside + (over ? (over > 0 ? 1 : -1) * 14 * (1 - Math.exp(-Math.abs(over) / 40)) : 0);
    R.slotSpring(d.id).jump(Math.round(drawn * 100) / 100);
    var k = Math.max(0, Math.min(n - 1, Math.round(d.k0 + inside / d.pitch)));
    if (k === d.k) return;
    d.k = k;
    d.ids.forEach(function (o, i) {
      if (o === d.id) return;
      var t = k > d.k0 && i > d.k0 && i <= k ? -d.pitch : k < d.k0 && i >= k && i < d.k0 ? d.pitch : 0;
      var s = R.slotSpring(o);
      if (s.to !== t) { s.walls(); s.set(t, { token: 'makeRoom' }); s.kick(M.tokens.drop ? M.tokens.drop.kick : 0); }
    });
  }
  function finishEdgeDrag(cancel) {
    var d = drag, R = Dolly.rail, it = R.item(d.id), sp = R.slotSpring(d.id), vy = d.vel.get().y || 0;
    endDrag(d);
    R.holdPill(d.id, false);
    edgeSettle = d;
    var done = function () {
      sp.onRest = null;
      it.slot.classList.remove('is-held');
      if (edgeSettle === d) { edgeSettle = null; if (!drag) stage.classList.remove('dl-rail-drag'); }
    };
    if (!cancel && d.k !== d.k0) {
      var order = d.ids.slice();
      order.splice(d.k0, 1);
      order.splice(d.k, 0, d.id);
      var full = state.rail[d.side].filter(function (o) { return o !== d.id; }), next = order[d.k + 1];
      var idx = next ? full.indexOf(next) : full.indexOf(order[d.k - 1]) + 1;
      layout.moveDrawer(d.id, d.side, idx, { force: true });        /* saved; rail.flip springs every slot home */
    } else {
      d.ids.forEach(function (o) { if (o !== d.id) R.slotSpring(o).set(0, { token: cancel ? 'cancel' : 'makeRoom' }); });
      sp.set(0, { token: cancel ? 'cancel' : M.dropToken(Math.abs(sp.x), Math.abs(vy)), v: vy });
    }
    if (sp.done) done(); else sp.onRest = done;
  }

  /* Kara 12-18: an open Stage drawer dragged up or down by its handle (rail.moveDrawerY: 1:1, snaps at the middle;
   * Esc or a second button puts it back) */
  function startDrawerY(p) {
    kit.closeMenus();
    kit.pauseTooltips(true);
    var d = drag = { kind: 'drawerY', id: p.id, y0: p.y0, off0: Dolly.rail.drawerY(p.id), lastX: p.x0, lastY: p.y0, vel: M.tracker(), moved: false };
    d.vel.add(p.x0, p.y0);
    Dolly.rail.raise();
    document.body.classList.add('dl-dragging', 'dl-drag-y');
  }
  function drawerYMove(y) { Dolly.rail.moveDrawerY(drag.id, drag.off0 + (y - drag.y0), 'drag'); }
  function finishDrawerY(cancel) {
    var d = drag;
    endDrag(d);
    document.body.classList.remove('dl-drag-y');
    Dolly.rail.moveDrawerY(d.id, cancel ? d.off0 : d.off0 + (d.lastY - d.y0), cancel ? 'cancel' : 'end');
  }

  function startPillDrag(p) {
    kit.closeMenus();
    kit.pauseTooltips(true);
    endRailSettle();                      /* one that was let go a moment ago is an ordinary neighbour now */
    foldPushes();                         /* (slots a drawer was still shoving: from where they are seen) */
    var R = Dolly.rail, id = p.id, it = R.item(id), side = R.sideOf(id), sp = R.slotSpring(id);
    R.press(id, false);
    /* where its slot is drawn now (it may still slide): the hand takes it from there, nothing jumps under it */
    var left = restLefts(side)[id] + sp.x, i0 = state.rail[side].indexOf(id), W = slotW(id);
    var d = drag = {
      kind: 'pill', id: id, it: it, side0: side, index0: i0, pside: side, pk: i0, W: W, w: W, open: R.isOpen(id), closed: [],
      grabX: p.x0 - left, grabY: 0, hx: left, cx: left, cy: 0, guard: null, lastX: p.x0, lastY: p.y0, vel: M.tracker(), moved: false,
      target: { side: side, index: i0, noop: true }
    };
    d.vel.add(p.x0, p.y0);
    sp.onRest = null;
    sp.walls();
    it.slot.classList.add('is-held');     /* above every other pill and drawer until it rests again */
    stage.classList.add('dl-rail-drag');  /* sliding pills stay above floating panels meanwhile (overlay.css) */
    R.raise();
    document.body.classList.add('dl-dragging');
    R.holdPill(id, true);                 /* a closed pill keeps its hover shape for the whole drag */
    R.syncHover(true, id);                /* no other pill hovers while something is held */
    rearm(d, null);                       /* taken while it still overlaps a neighbour (it was sliding): no jump */
    d.painter = M.addPainter(function () { railFrame(d); });
  }
  function pillDragMove(x) {
    var d = drag, R = Dolly.rail, W = window.innerWidth, wall = M.tokens.railWall;
    var lo = RAIL_EDGE, hi = Math.max(lo, W - RAIL_EDGE - d.W), raw = x - d.grabX;
    var over = raw < lo ? lo - raw : raw > hi ? raw - hi : 0;
    d.hx = clampN(raw, lo, hi);           /* inside the walls: this decides the place */
    d.cx = d.hx + (raw < lo ? -1 : 1) * (over ? over * wall.give * wall.rate / (wall.give + wall.rate * over) : 0);     /* what is drawn */
    if (!d.guard || Math.abs(x - d.guard.x) >= d.guard.w) {
      var side = d.hx + d.W / 2 < W / 2 ? 'left' : 'right', k0 = d.pk, moved = 0, before = adjacent(d);
      if (side !== d.pside) {
        /* an open drawer that joins a side with an open drawer: that one closes now, and the drag remembers it */
        if (d.open) others(side, d.id).forEach(function (o) { if (R.isOpen(o)) { quietly(function () { R.close(o); }); d.closed.push(o); } });
        d.pside = side;
        k0 = -1;
        moved = d.W;
        /* (fitHeld, which closed drawers of the other side when the two would overlap, is gone: each side has one open
         * drawer at most, the side left behind has none, so it never closed anything; fixer 12-11, C1) */
      }
      var k = nearestPlace(d, side);
      if (k !== k0) {
        /* the widest neighbour that just gave way sets how far the pointer must go before the next change */
        if (k0 >= 0) others(side, d.id).slice(Math.min(k0, k), Math.max(k0, k)).forEach(function (o) { moved = Math.max(moved, slotW(o)); });
        d.pk = k;
        d.guard = { x: x, w: Math.max(DRAG_THRESHOLD, moved / 15) };
        railHop(d, k0 >= 0 ? side : null, before);
      }
    }
    d.target = { side: d.pside, index: d.pk, noop: d.pside === d.side0 && d.pk === d.index0 };
    paintHeld(d);
  }
  function finishPillDrag() {
    var d = drag, t = d.target;
    releaseRail(d, t && !t.noop ? t : null, 'drop', d.vel.get().x);
  }
  /* Esc, blur, a second button, pointercancel, lock: home, and nothing in the saved layout changes */
  function returnPill(mode) {
    var d = drag;
    releaseRail(d, null, mode, d.vel.get().x);
  }
  function releaseRail(d, t, mode, vx) {
    var R = Dolly.rail, sp = R.slotSpring(d.id), near0 = adjacent(d);
    foldPushes();
    endDrag(d);
    if (t) layout.moveDrawer(d.id, t.side, t.index, { force: true });     /* committed; every slot goes on from where it is drawn (FLIP) */
    else {
      d.pside = d.side0; d.pk = d.index0;
      railRetarget(d);                    /* the neighbours close up again on makeRoom */
      /* a drawer that made way opens again if it still fits beside the held one (the window may have got narrower
       * during the drag; opening it anyway made rail.fit close the held drawer: fixer 12-11, B5) */
      if (mode === 'cancel') d.closed.slice().reverse().forEach(function (o) { if (!d.open || fitsOpen(o)) R.open(o); });
      rearm(d, near0);                    /* (the held thing still overlaps them: that is no push) */
    }
    /* the held slot: from where the hand left it into its place, at the hand's speed; it never swings past a
     * rail end (and from the give beyond a wall it only comes back) */
    var rest = restLefts(R.sideOf(d.id))[d.id], lo = RAIL_EDGE - rest, hi = Math.max(lo, window.innerWidth - RAIL_EDGE - d.W - rest);
    var cancel = mode === 'cancel';
    /* a pill's drop goes back, unless the pointer is on the place the pill comes to rest in (it slides out from
     * under a pointer that does not move, and no event would tell) */
    if (!d.open) {
      var slop = DRAG_THRESHOLD, onIt = d.lastX >= rest - slop && d.lastX <= rest + PILL_W + slop && d.lastY >= -slop && d.lastY <= PILL_W + 25 + slop;
      if (!onIt) R.hover(d.id, false);
    }
    R.holdPill(d.id, false);
    railSettle = d;
    /* walls: the rail ends, and `land` px past its place on the side it swings to (push token) */
    var L = M.tokens.push.land, wlo = Math.min(lo, sp.x), whi = Math.max(hi, sp.x);
    if (sp.x >= 0) wlo = Math.max(wlo, -L);
    if (sp.x <= 0) whi = Math.min(whi, L);
    sp.walls(wlo, whi);
    sp.onRest = function () { railSettled(d); };
    sp.set(0, { token: cancel ? 'cancel' : M.dropToken(Math.abs(sp.x), Math.abs(vx)), v: vx });
    if (Math.abs(vx) < M.tokens.drop.stillBelow) sp.kick(cancel ? M.tokens.cancel.kick : M.tokens.drop.kick);
    /* it still touches what it touched: the rows go on being drawn against it until everything rests */
    if (railSettle === d) { unfoldDirect(d); paintSides(d); }
  }
  /* the slot that was held rests in its place: it is a slot like any other again */
  function railSettled(d) {
    var sp = Dolly.rail.slotSpring(d.id);
    sp.onRest = null;
    sp.walls();
    d.it.slot.classList.remove('is-held');
    d.landed = true;
    if (railSettle === d) paintSides(d);  /* it touches nothing any more */
    if (railAtRest()) railDone(d);        /* else the painter ends it when the last neighbour rests */
  }
  /* and every other slot rests too: nothing of the drag is left */
  function railDone(d) {
    if (d.painter) { M.removePainter(d.painter); d.painter = null; }
    if (railSettle !== d) return;
    railSettle = null;
    foldPushes();                         /* (none is left when everything rests) */
    stage.classList.remove('dl-rail-drag');
  }
  /* a new rail drag starts while the last one still settles: that one is over, its slots go on as they are */
  function endRailSettle() { var d = railSettle; if (d) { foldPushes(); railSettled(d); railDone(d); } }
  /* there now (load, reset, the self test) */
  function finishRailSettle() {
    var d = railSettle;
    if (!d) return;
    drawerDefs.forEach(function (dd) { var sp = Dolly.rail.slotSpring(dd.id); if (!sp.done && dd.id !== d.id) sp.jump(sp.to); });
    Dolly.rail.slotSpring(d.id).jump(0);
    if (railSettle === d) { railSettled(d); railDone(d); }
  }

  /* ================================================================== context menus */
  function hideFromUI(id) {
    if (!layout.hide(id)) return;
    kit.toast(sectionById[id].title + ' hidden');
  }
  /* The section menu: at the pointer (right-click or the Menu key on a title row), or under `anchor` (the grip).
   *   docked   : Collapse / Expand, Pop out, Move up, Move down, Move to >, [Return to <home>, only away from home], -, Hide
   *   floating : Collapse / Expand, Return to <home>, Move to >, -, Hide
   * opts.keyboard: opened from the keyboard (first row active, focus goes back to the anchor when it closes). */
  function sectionMenu(id, x, y, anchor, opts) {
    var rt = S[id], loc = layout.locate(id), locked = state.locked, home = drawerById[sectionById[id].drawer];
    var floating = loc.type === 'float', collapsed = !!state.collapsed[id], keyboard = !!(opts && opts.keyboard);
    /* only the drawers of this mode, never an action pill (OVERLAY-SPEC A1) */
    var targets = drawerDefs.filter(function (d) { return !d.action && drawerIn(d.id) && !(loc.type === 'dock' && loc.drawer === d.id); });
    var goHome = { label: 'Return to ' + home.title, icon: 'dock-in', disabled: locked, onSelect: function () { layout.returnHome(id); } };
    var items = [{ label: collapsed ? 'Expand' : 'Collapse', icon: collapsed ? 'chevron-right-16' : 'chevron-down', onSelect: function () { toggleCollapsed(id); } }];
    if (floating) items.push(goHome);
    else {
      var vis = visibleIn(state.docks[loc.drawer][loc.column]), i = vis.indexOf(id);
      items.push({ label: 'Pop out', icon: 'pop-out', disabled: locked, onSelect: function () { layout.popOut(id); } });
      items.push({ label: 'Move up', icon: 'arrow-up', disabled: locked || i <= 0, onSelect: function () { layout.moveInColumn(id, -1); } });
      items.push({ label: 'Move down', icon: 'arrow-down', disabled: locked || i < 0 || i >= vis.length - 1, onSelect: function () { layout.moveInColumn(id, 1); } });
    }
    items.push({ label: 'Move to', disabled: locked || !targets.length, submenu: function () {
      return targets.map(function (d) {
        return { label: d.title, icon: d.icon, onSelect: function () { if (layout.moveSection(id, { drawer: d.id, column: 0 })) Dolly.rail.open(d.id); } };
      });
    } });
    /* docked in another drawer: the way back to its own place stays one click away */
    if (!floating && loc.drawer !== home.id) items.push(goHome);
    items.push({ separator: true });
    items.push({ label: 'Hide', icon: 'eye-off', disabled: locked, onSelect: function () { hideFromUI(id); } });

    kit.closeMenus();                         /* first: the old menu's onClose must not undo the marks set below */
    rt.el.classList.add('is-menu-open');      /* the section keeps its tools on while its menu is open */
    if (anchor) { anchor.classList.add('is-open'); anchor.setAttribute('aria-expanded', 'true'); }
    var menu = kit.openMenu({
      x: x, y: y, anchor: anchor || null, minWidth: 200, focusFirst: keyboard, items: items,
      onClose: function () {
        rt.el.classList.remove('is-menu-open');
        rt.menu = null; rt.menuAnchor = null;
        if (!anchor) return;
        anchor.classList.remove('is-open');
        anchor.setAttribute('aria-expanded', 'false');
        if (keyboard) { try { anchor.focus({ preventScroll: true }); } catch (e) { /* ignore */ } }
      }
    });
    rt.menu = menu; rt.menuAnchor = anchor || null;
    return menu;
  }
  /* A click on the grip opens the section menu under it; a second click closes it. (The More tool is gone, 12-10.) */
  function toggleSectionMenu(id, btn, e) {
    var rt = S[id];
    if (rt.menu && rt.menuAnchor === btn && rt.menu.isOpen()) { rt.menu.close(); return; }
    sectionMenu(id, 0, 0, btn, { keyboard: !!e && e.detail === 0 });
  }
  function railMenu(x, y) {
    var hidden = layout.hiddenIds();
    return kit.openMenu({
      x: x, y: y, minWidth: 200,
      items: [
        { label: 'Show hidden', icon: 'eye', submenu: function () {
          if (!hidden.length) return [{ label: 'No hidden sections', disabled: true }];
          return hidden.map(function (id) { return { label: sectionById[id].title, onSelect: function () { layout.show(id); } }; });
        } },
        { label: 'Lock layout', checked: !!state.locked, onSelect: function () {
          layout.setLocked(!state.locked);
          kit.toast(state.locked ? 'Layout locked' : 'Layout unlocked');
        } },
        { label: 'Reset layout\u2026', icon: 'reset', disabled: !!state.locked, onSelect: function () { layout.reset(); kit.toast('Layout reset'); } }
      ]
    });
  }
  layout.openSectionMenu = sectionMenu;
  layout.openRailMenu = railMenu;

  function onContextMenu(e) {
    var t = e.target;
    if (t.closest && t.closest('input, textarea')) return;
    e.preventDefault();
    if (drag) return;
    if (!t.closest || !stage.contains(t)) return;
    var trow = t.closest('.dl-trow');
    if (trow) { sectionMenu(trow.closest('.dl-section').getAttribute('data-section-id'), e.clientX, e.clientY); return; }
    var onRail = t.closest('.dl-pill, .dl-handle, .dl-rail');
    var inPanel = t.closest('.dl-card, .dl-float');
    if ((onRail && !inPanel) || (!edgesOn() && e.clientY < 65 && !inPanel)) railMenu(e.clientX, e.clientY);
  }

  /* ================================================================== init */
  layout.init = function (stageEl, opts) {
    if (inited) return;
    opts = opts || {};
    stage = stageEl;
    sectionDefs = sectionDefs.filter(function (s) {
      if (drawerById[s.drawer]) return true;
      console.warn('Section "' + s.id + '" points at unknown drawer "' + s.drawer + '" and was skipped');
      delete sectionById[s.id];
      return false;
    });
    inited = true;
    if (MODES.indexOf(opts.mode) >= 0) mode = opts.mode;
    if (kit.pressable) kit.pressable('.dl-tool');          /* the header tools give under the pointer like the kit's buttons */
    Dolly.rail.build(stage, drawerDefs);
    floatLayer = h('div', { 'class': 'dl-floats' });
    holder = h('div', { 'class': 'dl-holder', 'aria-hidden': 'true' });
    stage.appendChild(floatLayer);
    stage.appendChild(holder);
    dragLayer = h('div', { 'class': 'dl-draglayer', 'aria-hidden': 'true' });
    document.body.appendChild(dragLayer);

    state = normalize(defaultState());
    defaultJSON = JSON.stringify(serialize());
    sectionDefs.forEach(buildSection);

    if (opts.reset) layout.clearAllSaved();
    var saved = opts.reset ? null : readSaved();
    if (saved) { try { state = normalize(saved); } catch (e) { console.warn('Saved layout ignored', e); state = normalize(defaultState()); } }
    sectionDefs.forEach(function (s) { applyCollapsed(s.id, false); });
    document.body.classList.toggle('dl-locked', !!state.locked);

    drawerDefs.forEach(function (d) {
      var it = Dolly.rail.item(d.id);
      it.pill.addEventListener('pointerdown', function (e) { onRailPointerDown(e, d.id, false); });
      if (it.handle) it.handle.addEventListener('pointerdown', function (e) { onRailPointerDown(e, d.id, true); });
    });
    document.addEventListener('contextmenu', onContextMenu);
    window.addEventListener('pointerdown', onFlightPress, true);
    window.addEventListener('click', onFlightClick, true);
    window.addEventListener('pointerup', onFlightUp, true);
    window.addEventListener('pointercancel', onFlightUp, true);
    window.addEventListener('resize', function () { if (clampFloats()) save(); });

    mount();
    Dolly.rail.setEdges(edgesOn());
    Dolly.rail.render(state.rail);
    if (clampFloats()) save();
    notifyMoves(true);
  };
})();
