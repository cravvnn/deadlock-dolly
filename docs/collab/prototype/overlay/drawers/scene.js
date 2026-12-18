/* Dolly overlay prototype - drawers/scene.js
 * The Scene drawer (Stage layout, left edge, first). Figma: Drawer / Scene 2499:89, light colour states 2940:6122.
 *
 * Section scene.objects "Scene objects": its title row ends with the count ("4/64"), + (a small list: prop, character,
 * light) and ... (Save scene, Clear all). A row = visibility dot, name, and on the right the type; the selected row
 * (and the one under the pointer) shows Focus, Duplicate, Delete there instead. The list scrolls past five rows.
 * Section scene.inspector: its title is the selected object's name (ctx.setTitle; "Inspector" with nothing selected).
 * Props and characters: tool, Aim from camera + Drop to ground, Model, Attached to, Scale, Transform and layers (closed),
 * Constraints (closed). Lights: tool, Aim from camera + Drop to ground, Light type, Colour, Temp, Intensity, Radius,
 * Beam and shadows, Transform and layers, Constraints.
 * Kara 12-18 "okay do": the app's object panel lives here, not in a popup. Drop to ground is the safe gray action
 * beside the blue one ([Primary fill] [Secondary hug]). Constraints follow the app (Parent / Point / Orient / Aim,
 * Target, Anchor for a hero, Maintain world offset on, Add, Hand off here, Bake to Move keys) by our rules: one blue
 * per panel, so Hand off is gray and half width beside Add; labels beside fields; Anchor is a short 79 px field;
 * the right-click Remove of the app is a visible trash button. Item { cons: [{ id, kind, target, anchor, keep,
 * weight 0..1, muted, keys: [ticks] }], consNext }.
 *
 * Store 'scene' { items: [{ id, name, kind: 'prop' | 'character' | 'light', type, visible, ... }], selected: id | null,
 * tool: 'Move' | 'Rotate' | 'Scale' } - every edit is one Undo step (a slider drag is one step).
 * Dolly.scene.add(obj) / remove(id) / select(id) / duplicate(id) / clear() are used by the Library and the Rig.
 * Focus tells the 3D view: store.emit('scene-focus', id).
 */
(function () {
  'use strict';
  var Dolly = window.Dolly;
  var k = Dolly.kit, h = k.h, store = Dolly.store;
  var KEY = 'scene', MAX = 64;

  var LIGHT_TYPES = ['Spot', 'Omni', 'Barn', 'Directional', 'Ortho'];
  var CONE = { Spot: 1, Barn: 1 };
  var PARALLEL = { Directional: 1, Ortho: 1 };
  var LABEL_W = 76, GAP = 10, TRACK_W = 220;
  var DEG = '\u00b0', DOT = ' \u00b7 ', DOTS = '\u2026';

  /* the models + and Swap offer (the Library has the rest) */
  var MODELS = [
    { name: 'Citi Crate 01', path: 'models/props/citi_crate_01.vmdl_c' },
    { name: 'Citi Crate 02', path: 'models/props/citi_crate_02.vmdl_c' },
    { name: 'Barrel 01', path: 'models/props/barrel_01_street.vmdl_c' },
    { name: 'Bin', path: 'models/props/bin_01.vmdl_c' },
    { name: 'Car 01', path: 'models/props/car_01.vmdl_c' }
  ];
  var SOCKETS = ['right hand', 'left hand', 'head'];
  /* where the paused camera looks from (Aim from camera puts the object there) */
  var VIEW = { pos: [212, -164, 96], rot: [-8, 142, 0] };

  /* the four light temperatures of the current design (the dots and the popup's presets read this shared list) */
  var TEMPS = [
    { label: '2800K', hex: '#FFAA5F', tip: 'Warm 2800K' }, { label: '3400K', hex: '#FFBE87', tip: 'Tungsten 3400K' },
    { label: '5600K', hex: '#FFEFE1', tip: 'Daylight 5600K' }, { label: '7500K', hex: '#E6EBFF', tip: 'Cool 7500K' }
  ];
  k.TEMPS.length = 0;
  TEMPS.forEach(function (t) { k.TEMPS.push(t); });

  if (!store.get(KEY)) {
    store.set(KEY, {
      selected: 'haze', tool: 'Move', next: 1,
      items: [
        { id: 'haze', name: 'Haze', kind: 'character', type: 'Character', visible: true, path: 'models/heroes_staging/haze/haze.vmdl_c', scale: 1,
          pos: [0, 0, 0], rot: [0, 180, 0], shadows: true, players: false, pose: 'Posed' },
        { id: 'abrams', name: 'Abrams', kind: 'character', type: 'Character', visible: true, path: 'models/heroes_staging/abrams/abrams.vmdl_c', scale: 1,
          pos: [128, 64, 0], rot: [0, -150, 0], shadows: true, players: false, pose: 'Idle' },
        { id: 'crate', name: 'Citi Crate 01', kind: 'prop', type: 'Prop', visible: true, path: MODELS[0].path, scale: 1,
          pos: [-112, 148, 0], rot: [0, 35, 0], shadows: true, players: false },
        { id: 'key', name: 'Key Spot', kind: 'light', type: 'Spot', visible: true, color: '#FFBE87', temp: 3400, intensity: 6.5, radius: 220, inner: 22, outer: 42,
          pos: [96, -210, 184], rot: [-35, 120, 0], shadows: true, players: false }
      ]
    });
  }

  /* ---------------------------------------------------------------- looks (what the kit does not have; Figma values) */
  /* the popup's hue marks: a small black arrow with a white middle at each side of the bar */
  function arrow(outer, inner) {
    return 'url("data:image/svg+xml,' + encodeURIComponent('<svg xmlns="http://www.w3.org/2000/svg" width="7" height="10"><path d="' + outer + '"/><path fill="#fff" d="' + inner + '"/></svg>') + '")';
  }
  var CSS = [
    /* Figma draws the divider between two sections in the field stroke colour (the last one lies on the card's edge) */
    '.dl-drawer[data-drawer="scene"] .dl-divider:not(.is-end) { background: var(--c-field-border); }',
    /* the checkboxes of the folded rows look like the other Stage checkboxes (Weather, Settings) */
    '.scene-check.dk-check, .scene-check .dk-check { gap: 5px; }',
    '.scene-check.dk-checkrow { gap: 6px; }',
    /* title row with 28 px buttons: 28 tall, the grip stays on the title's middle */
    '.dk-stitle.scene-trow { height: 28px; }',
    '.scene-trow .dl-grip { top: 2px; }',
    '.scene-actions { display: flex; align-items: center; gap: 4px; flex: none; }',
    '.scene-count { font: 400 12px/18px var(--font-ui); color: var(--c-text-muted); white-space: nowrap; }',
    '.scene-add.dk-ibtn { background: var(--c-secondary); transition: color var(--dk-tc) var(--dk-te), background-color var(--dk-tc) var(--dk-te), transform var(--dk-tp) var(--ease-out); }',
    '.scene-add.dk-ibtn:disabled { background: var(--c-disabled); }',
    '@media (hover: hover) and (pointer: fine) { .scene-add.dk-ibtn:hover:not(:disabled) { background: var(--c-secondary-hover); } }',
    '.scene-add.dk-ibtn.is-open, .scene-more.dk-ibtn.is-open { background: var(--c-secondary-hover); color: var(--c-text); }',
    '.scene-danger.dk-menu__row { color: var(--c-danger); }',
    /* list */
    /* Dec 18: the kit's list rows (.dk-lrow: 34 high, 8 / 8, a line under each, #1F2027 selected); five rows and a
     * half show, so the cut row says it scrolls */
    /* Kara 12-18: in the kit's well like the FX list */
    '.scene-list { display: flex; flex-direction: column; max-height: 187px; }',
    '.scene-row { height: 34px; }',
    '.scene-row__name { flex: 1 1 auto; min-width: 0; font: 500 12px/16px var(--font-ui); color: var(--c-text-label); white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }',
    '.scene-row.is-selected .scene-row__name { color: var(--c-text); }',
    '.scene-eye { position: relative; box-sizing: border-box; width: 12px; height: 12px; flex: none; margin: 0; padding: 0; border: 1px solid var(--c-icon-disabled); border-radius: 50%; background: transparent; cursor: pointer; outline: none; }',
    '.scene-eye::before { content: ""; position: absolute; left: -10px; right: -7px; top: -10px; bottom: -10px; }',
    '.scene-eye::after { content: ""; position: absolute; left: 2px; top: 2px; width: 6px; height: 6px; border-radius: 50%; background: var(--c-text-label); }',
    '.scene-eye.is-off::after { left: 4.5px; top: -2px; width: 1px; height: 14px; border-radius: 0; transform: rotate(45deg); }',
    '@media (hover: hover) and (pointer: fine) { .scene-eye:hover { border-color: var(--c-text); } .scene-eye:hover::after { background: var(--c-text); } }',
    '.scene-eye:focus-visible { outline: 1px solid var(--c-accent); outline-offset: 2px; }',
    '.scene-row__right { display: grid; flex: none; align-items: center; justify-items: end; }',
    '.scene-row__type { grid-area: 1 / 1; font: 400 11px/14px var(--font-ui); color: var(--c-text-muted); transition: opacity var(--t-hover-out) var(--ease-soft); }',
    '.scene-row__acts { grid-area: 1 / 1; display: flex; opacity: 0; visibility: hidden; transition: opacity var(--t-hover-out) var(--ease-soft), visibility 0s var(--ease-soft) var(--t-hover-out); }',
    '.scene-row.is-selected .scene-row__acts, .scene-row:focus-visible .scene-row__acts { opacity: 1; visibility: visible; transition: opacity var(--t-hover-in) var(--ease-out), visibility 0s; }',
    '.scene-row:has(:focus-visible) .scene-row__acts { opacity: 1; visibility: visible; }',
    '.scene-row.is-selected .scene-row__type, .scene-row:focus-visible .scene-row__type { opacity: 0; }',
    '.scene-row:has(:focus-visible) .scene-row__type { opacity: 0; }',
    '@media (hover: hover) and (pointer: fine) {',
    '  .scene-row:hover .scene-row__acts { opacity: 1; visibility: visible; transition: opacity var(--t-hover-in) var(--ease-out), visibility 0s; }',
    '  .scene-row:hover .scene-row__type { opacity: 0; transition: opacity var(--t-hover-in) var(--ease-out); }',
    '}',
    /* model field: the path and its swap button in one box */
    '.dk-field.scene-field { display: flex; width: 100%; }',
    '.scene-model { box-sizing: border-box; display: flex; align-items: center; flex: 1 1 auto; min-width: 0; height: 34px; padding: 0 5px 0 13px; background: var(--c-field); border: 1px solid var(--c-field-border); border-radius: var(--r-control); }',
    '.scene-model__path { flex: 1 1 auto; min-width: 0; font: 500 12px/18px var(--font-ui); color: var(--c-text-label); white-space: nowrap; overflow: hidden; }',
    '.scene-model .dk-ibtn { color: var(--c-text); }',
    /* Transform and layers: the key diamond after the summary */
    '.scene-disc { position: relative; }',
    '.scene-disc > .dk-disc-wrap > .dk-disc { box-sizing: border-box; padding-right: 20px; }',
    '.scene-key { position: absolute; right: 0; top: 0; width: 14px; height: 18px; margin: 0; padding: 0; border: 0; border-radius: 2px; background: transparent; color: var(--c-icon-disabled); cursor: pointer; outline: none; transition: color var(--t-hover-out) var(--ease-soft); }',
    '.scene-key::before { content: ""; position: absolute; left: -3px; right: -8px; top: -6px; bottom: -6px; }',
    '.scene-key svg { display: block; }',
    '.scene-key.is-animated { color: var(--c-text-label); }',
    '.scene-key.is-keyed { color: var(--c-key); }',
    '.scene-key.is-animated path, .scene-key.is-keyed path { fill: currentColor; }',
    '@media (hover: hover) and (pointer: fine) { .scene-key:not(.is-keyed):hover { color: var(--c-text); transition: color var(--t-hover-in) var(--ease-out); } }',
    '.scene-key:focus-visible { outline: 1px solid var(--c-accent); outline-offset: 2px; }',
    /* Constraints: one row per constraint = its on/off box and name, then the weight key and Remove */
    '.scene-con { display: flex; align-items: center; gap: 10px; min-height: 24px; }',
    '.scene-con > .dk-check { flex: 0 1 auto; min-width: 0; }',
    '.scene-con .dk-check__label { white-space: nowrap; overflow: hidden; text-overflow: ellipsis; min-width: 0; }',
    '.scene-con__acts { display: flex; align-items: center; gap: 6px; margin-left: auto; flex: none; }',
    '.scene-con .scene-key { position: relative; right: auto; top: auto; }',
    /* light colour: swatch, dots, popup */
    '.scene-colour .dk-temp { border-color: var(--c-secondary); }',
    '.scene-colour .dk-temp.is-selected { border-color: var(--c-text); }',
    '.scene-colour .dk-temp::after { content: ""; position: absolute; left: -7px; right: -7px; top: -8px; bottom: -8px; }',
    '.scene-colour .dk-temp__dot { width: 9px; height: 9px; transition: transform var(--t-hover-out) var(--ease-soft); }',
    '@media (hover: hover) and (pointer: fine) {',
    '  .scene-colour .dk-temp:hover .dk-temp__dot { transform: scale(1.22); transition: transform var(--t-hover-in) var(--ease-out); }',
    '}',
    '.scene-hsv .dk-hsv__top { height: 210px; }',
    '.scene-hsv .dk-hsv__hueknob { height: 10px; margin-top: -5px; border-radius: 0; box-shadow: none; background: ' + arrow('M0 0 7 5 0 10z', 'M1 1.7 5.4 5 1 8.3z') + ' left / 7px 10px no-repeat, ' + arrow('M7 0 0 5 7 10z', 'M6 1.7 1.6 5 6 8.3z') + ' right / 7px 10px no-repeat; }',
    '.scene-hsv .dk-hsv__hex { height: 30px; padding: 0 9px; border-radius: var(--r-list); }',
    '.scene-hsv .dk-hsv__presets { margin-top: 8px; }',
    '.scene-hsv .dk-hsv__preset { background: var(--c-field-soft); color: var(--c-text); }',
    '@media (hover: hover) and (pointer: fine) { .scene-hsv .dk-hsv__preset:hover { background: var(--c-secondary-hover); } }'
  ].join('\n');
  function addStyle() {
    if (document.getElementById('dr-scene')) return;
    var s = document.createElement('style');
    s.id = 'dr-scene';
    s.textContent = CSS;
    document.head.appendChild(s);
  }

  /* icons the kit does not have (Figma: Icon / Plus, Focus, Copy, Swap) */
  var GLYPHS = {
    plus: '<path d="M8 3.333V12.667M3.333 8H12.667"/>',
    focus: '<circle cx="8" cy="8" r=".333"/><circle cx="8" cy="8" r="4.667"/><path d="M8 2V3.333M8 12.667V14M12.667 8H14M2 8H3.333"/>',
    copy: '<rect x="4.667" y="4.667" width="9.333" height="9.333" rx="1.778"/><path d="M2.675 11.158A1.34 1.34 0 0 1 2 10V3.333C2 2.6 2.6 2 3.333 2H10C10.5 2 10.772 2.257 11 2.667"/>',
    swap: '<path d="M4.667 6.667H14L11.333 4M11.333 9.333H2L4.667 12"/>'
  };
  function glyph(name) {
    var t = document.createElement('span');
    t.innerHTML = '<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true" focusable="false" class="dk-icon">' + GLYPHS[name] + '</svg>';
    return t.firstChild;
  }
  function iconButton(name, title, fn) {
    var own = !!GLYPHS[name];
    var b = k.iconButton({ icon: own ? 'more' : name, title: title, onClick: function (e) { e.stopPropagation(); fn(e); } });
    if (own) b.replaceChild(glyph(name), b.firstChild);
    return b;
  }

  /* ---------------------------------------------------------------- data */
  function S() { return store.get(KEY); }
  function find(id) { var it = S().items; for (var i = 0; i < it.length; i++) if (it[i].id === id) return it[i]; return null; }
  function copy(o) { return JSON.parse(JSON.stringify(o)); }
  function put(next, label) { store.set(KEY, next, label ? { history: true, label: label } : null); }
  /* one Undo step per gesture: the first change of a drag is recorded, the rest of it replaces the value */
  var gesture = null;
  function edit(id, patch, label, phase) {
    var s = copy(S()), i;
    for (i = 0; i < s.items.length; i++) if (s.items[i].id === id) break;
    if (i >= s.items.length) return;
    for (var key in patch) if (Object.prototype.hasOwnProperty.call(patch, key)) s.items[i][key] = patch[key];
    var g = id + ':' + label;
    var record = !(phase === 'drag' || phase === 'end') || gesture !== g;
    if (phase === 'drag') gesture = g; else if (phase === 'end') gesture = null;
    put(s, record ? label : null);
  }
  /* "Haze", then "Haze (2)", "Haze (3)" */
  function plainName(name) { return String(name).replace(/ \(\d+\)$/, ''); }
  function freeName(name, items) {
    function taken(n) { return items.some(function (o) { return o.name === n; }); }
    var base = plainName(name), n = 2;
    if (!taken(name)) return name;
    while (taken(base + ' (' + n + ')')) n++;
    return base + ' (' + n + ')';
  }
  function freeId(s) {
    var n = s.next || s.items.length + 1;
    function taken(id) { return s.items.some(function (o) { return o.id === id; }); }
    while (taken('o' + n)) n++;
    s.next = n + 1;
    return 'o' + n;
  }
  function isFull() {
    if (S().items.length < MAX) return false;
    k.toast('The scene is full: ' + MAX + ' objects');
    return true;
  }
  var api = Dolly.scene = {
    items: function () { return S().items.slice(); },
    selected: function () { return find(S().selected); },
    select: function (id) { var s = copy(S()); s.selected = find(id) ? id : null; put(s); },
    add: function (o, opts) {
      if (isFull()) return null;
      var s = copy(S()), obj = copy(o);
      obj.id = freeId(s);
      obj.name = freeName(obj.name, s.items);
      if (obj.visible === undefined) obj.visible = true;
      s.items.push(obj);
      s.selected = obj.id;
      put(s, (opts && opts.label) || 'Place ' + obj.name);
      return obj.id;
    },
    remove: function (id) {
      var s = copy(S()), n = s.items.length;
      s.items = s.items.filter(function (o) { return o.id !== id; });
      if (s.items.length === n) return false;
      s.items.forEach(function (o) {
        if (o.attachedTo && o.attachedTo.split(':')[0] === id) detach(o);
        if (o.cons) o.cons = o.cons.filter(function (c) { return c.target !== id; });
      });
      if (s.selected === id) s.selected = null;
      put(s, 'Delete object');
      return true;
    },
    duplicate: function (id) {
      var o = find(id);
      if (!o || isFull()) return null;
      var s = copy(S()), d = copy(o), at = 0;
      d.id = freeId(s);
      d.name = freeName(o.name, s.items);
      if (d.keys) d.keys = [];
      if (d.cons) d.cons = [];
      if (d.pos) d.pos = [d.pos[0] + 32, d.pos[1], d.pos[2]];
      for (var i = 0; i < s.items.length; i++) if (s.items[i].id === id) at = i + 1;
      s.items.splice(at, 0, d);
      s.selected = d.id;
      put(s, 'Duplicate object');
      return d.id;
    },
    clear: function () { var s = copy(S()); if (!s.items.length) return false; s.items = []; s.selected = null; put(s, 'Clear scene'); return true; },
    setVisible: function (id, on) { edit(id, { visible: !!on }, 'Visibility'); },
    edit: function (id, patch, label) { edit(id, patch, label || 'Edit object'); },
    focus: function (id) { if (find(id)) store.emit('scene-focus', id); }
  };

  /* Attached to: 'id:socket'. While attached the position is the offset from the socket; Free gives the old one back. */
  function detach(o) { o.attachedTo = null; if (o.freePos) o.pos = o.freePos; o.freePos = null; }
  function attachOptions(o) {
    var list = [{ value: 'free', label: 'Free' }];
    S().items.forEach(function (c) {
      if (c.kind !== 'character' || c.id === o.id) return;
      SOCKETS.forEach(function (w) { list.push({ value: c.id + ':' + w, label: c.name + ', ' + w }); });
    });
    return list;
  }
  function attachValue(o) { return o.attachedTo && find(o.attachedTo.split(':')[0]) ? o.attachedTo : 'free'; }
  function attach(id, v) {
    var o = copy(find(id));
    if (v === 'free') detach(o);
    else { if (!o.attachedTo) { o.freePos = o.pos; o.pos = [0, 0, 0]; } o.attachedTo = v; }
    edit(id, { attachedTo: o.attachedTo, pos: o.pos, freePos: o.freePos }, 'Attach object');
  }

  /* colour temperature to colour and back (the usual black body fit; it gives the four preset colours) */
  function tempHex(kelvin) {
    var t = kelvin / 100, r, g, b;
    if (t <= 66) { r = 255; g = 99.4708 * Math.log(t) - 161.1196; b = t <= 19 ? 0 : 138.5177 * Math.log(t - 10) - 305.0448; }
    else { r = 329.6987 * Math.pow(t - 60, -0.1332); g = 288.1222 * Math.pow(t - 60, -0.0755); b = 255; }
    return '#' + [r, g, b].map(function (v) { v = Math.round(k.clamp(v, 0, 255)).toString(16).toUpperCase(); return v.length < 2 ? '0' + v : v; }).join('');
  }
  function rgb(hex) { return [1, 3, 5].map(function (i) { return parseInt(hex.substr(i, 2), 16); }); }
  var T_MIN = 2000, T_MAX = 10000;
  function nearestTemp(hex) {
    for (var i = 0; i < TEMPS.length; i++) if (TEMPS[i].hex === hex) return parseInt(TEMPS[i].label, 10);
    var c = rgb(hex), best = T_MIN, bestD = Infinity;
    for (var t = T_MIN; t <= T_MAX; t += 50) {
      var q = rgb(tempHex(t)), d = Math.pow(q[0] - c[0], 2) + Math.pow(q[1] - c[1], 2) + Math.pow(q[2] - c[2], 2);
      if (d < bestD) { bestD = d; best = t; }
    }
    return best;
  }
  function tempOf(o) { return o.temp || nearestTemp(o.color); }
  function colourPatch(hex) { return { color: hex, temp: nearestTemp(hex) }; }

  /* models */
  function fileOf(path) { return String(path || '').split('/').pop().replace(/\.[a-z_]+$/, ''); }
  /* the first folder and the file stay, the middle goes; a very long file name loses its own middle */
  function cutPath(path) {
    var p = String(path || '').split('/'), file = p[p.length - 1];
    if (file.length > 28) file = file.slice(0, 13) + DOTS + file.slice(-13);
    return p.length > 2 ? p[0] + '/' + DOTS + '/' + file : p.slice(0, -1).concat(file).join('/');
  }
  function heroModels() {
    return (Dolly.heroes || []).map(function (x) {
      var slug = x.name.toLowerCase().replace(/[^a-z0-9]+/g, '_');
      return { name: x.name, icon: x.src, path: 'models/heroes_staging/' + slug + '/' + slug + '.vmdl_c' };
    });
  }
  function modelsFor(o) { return o.kind === 'character' ? heroModels() : MODELS; }
  function swapModel(id, m, models) {
    var o = find(id), patch = { path: m.path };
    if (!o) return;
    /* a name that came from the old model follows the new one; a name of its own stays */
    var base = plainName(o.name);
    if (models.some(function (x) { return x.name === base; })) patch.name = freeName(m.name, S().items.filter(function (x) { return x.id !== id; }));
    edit(id, patch, 'Swap model');
  }
  /* + : the next model or hero that is not in the scene yet, or a daylight spot */
  function addNew(kind) {
    var names = S().items.map(function (o) { return o.name; }), x = 48 * (names.length % 8) - 144;
    function next(list) { for (var i = 0; i < list.length; i++) if (names.indexOf(list[i].name) < 0) return list[i]; return list[0]; }
    if (kind === 'light') {
      api.add({ name: 'Light', kind: 'light', type: 'Spot', visible: true, color: '#FFEFE1', temp: 5600, intensity: 6.5, radius: 220, inner: 22, outer: 42,
        pos: [x, -96, 160], rot: [-35, 90, 0], shadows: true, players: false });
      return;
    }
    var hero = kind === 'character', m = next(hero ? heroModels() : MODELS);
    var o = { name: m.name, kind: kind, type: hero ? 'Character' : 'Prop', visible: true, path: m.path, scale: 1, pos: [x, -96, 0], rot: [0, 0, 0], shadows: true, players: false };
    if (hero) o.pose = 'Idle';
    api.add(o);
  }

  function hug(el) { el.style.alignSelf = 'flex-start'; return el; }
  function muted(text) { return h('div', { 'class': 'dl-note', text: text }); }
  function field(label, control) {
    var f = k.field({ label: label, control: control, gap: GAP, labelWidth: LABEL_W });
    f.classList.add('scene-field');
    return f;
  }
  /* a small list under one of the title row's buttons */
  function openList(btn, items) {
    if (btn.classList.contains('is-open')) { k.closeMenus(); return; }
    var m = k.openMenu({ anchor: btn, width: 170, items: items,
      onClose: function () { btn.classList.remove('is-open'); btn.setAttribute('aria-expanded', 'false'); } });
    btn.classList.add('is-open');
    btn.setAttribute('aria-expanded', 'true');
    items.forEach(function (it, i) { if (it.danger && !it.disabled) m.levels[0].rows[i].classList.add('scene-danger'); });
  }

  /* Rail icon, Figma: Icon / Scene cube, 23 px. The kit still has the older 20 px glyph and keeps its icon table to itself, so
   * the drawer is registered with an element (the 16 px form the Move to list shows) and kit.icon draws the 23 px form for
   * the rail, as drawers/fx.js does. When the kit's own 'scene' is 23 px wide this steps aside. */
  var ICON = 'scene';
  (function () {
    var kit = Dolly.kit, kitIcon = kit.icon, GLYPH = '<path d="M3.9 6.9V16.1L11.5 20.3L19.1 16.1V6.9L11.5 2.7L3.9 6.9ZM19.1 6.9L11.5 11.5M11.5 20.3V11.5M3.9 6.9L11.5 11.5"/>';
    if (kitIcon('scene').getAttribute('width') !== '20') return;
    function drawn(size) {
      var svg = kitIcon('scene', { size: size });
      svg.setAttribute('viewBox', '0 0 23 23');
      svg.innerHTML = '<g stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round">' + GLYPH + '</g>';
      return svg;
    }
    var el = ICON = kit.h('span', { 'class': 'dk-menu__glyph' }, [drawn(16)]);
    kit.icon = function (n, o) { return n === el ? drawn((o && o.size) || 23) : kitIcon(n, o); };
  })();
  Dolly.registerDrawer({ id: 'scene', title: 'Scene', icon: ICON, side: 'left', columns: 1, modes: ['stage'] });

  /* ================================================================ Scene objects */
  Dolly.registerSection({
    id: 'scene.objects', drawer: 'scene', column: 0, order: 0,
    title: 'Scene objects', info: 'Saved with the shot. Lights and props stay out of Players matte by default.',
    render: function (body, ctx) {
      addStyle();
      /* ---- title row: count, +, ... (after the engine's own tools, so they stand at the right end and never move) */
      var count = h('span', { 'class': 'scene-count' });
      var add = iconButton('plus', 'Add to scene', function () {
        openList(add, [
          { label: 'Add prop', onSelect: function () { addNew('prop'); } },
          { label: 'Add character', onSelect: function () { addNew('character'); } },
          { label: 'Add light', onSelect: function () { addNew('light'); } }
        ]);
      });
      add.classList.add('scene-add');
      var more = iconButton('more', 'More scene actions', function () {
        var n = S().items.length;
        openList(more, [
          { label: 'Save scene', onSelect: function () { store.set('scene.saved', copy(S())); k.toast('Scene saved'); } },
          { label: 'Clear all' + DOTS, danger: true, disabled: !n, onSelect: function () {
            openList(more, [
              { label: n === 1 ? 'Clear 1 object' : 'Clear ' + n + ' objects', danger: true, onSelect: function () { api.clear(); } },
              { label: 'Cancel' }
            ]);
          } }
        ]);
      });
      more.classList.add('scene-more');
      [add, more].forEach(function (b) { b.setAttribute('aria-haspopup', 'menu'); b.setAttribute('aria-expanded', 'false'); });
      var actions = h('span', { 'class': 'scene-actions' }, [count, add, more]);
      /* a press here is not a press on the title row (that would drag or collapse the section) */
      actions.addEventListener('pointerdown', function (e) { e.stopPropagation(); });
      var trow = ctx.el.querySelector('.dl-trow');
      trow.classList.add('scene-trow');
      trow.appendChild(actions);

      /* ---- list: one element per object, kept while the object lives (focus and hover stay where they are) */
      var list = h('div', { 'class': 'scene-list dk-well', role: 'listbox', 'aria-label': 'Scene objects' });
      var empty = k.reveal(muted('Nothing here yet. Press + to add a prop, a character or a light.'), { gap: 0, shown: false });
      body.appendChild(h('div', null, [list, empty]));
      var rows = {};

      function makeRow(id) {
        var eye = h('button', { type: 'button', 'class': 'scene-eye' });
        eye.addEventListener('click', function (e) { e.stopPropagation(); var o = find(id); if (o) api.setVisible(id, !o.visible); });
        var name = h('span', { 'class': 'scene-row__name' }), type = h('span', { 'class': 'scene-row__type' });
        var foc = iconButton('focus', 'Focus', function () { api.focus(id); });
        var dup = iconButton('copy', 'Duplicate', function () { api.duplicate(id); });
        var del = iconButton('trash', 'Delete', function () { k.hideTooltip(); api.remove(id); });
        var r = h('div', { 'class': 'scene-row dk-lrow', role: 'option', tabindex: '0', 'data-obj': id }, [
          eye, name, h('span', { 'class': 'scene-row__right' }, [type, h('span', { 'class': 'scene-row__acts' }, [foc, dup, del])])
        ]);
        r.addEventListener('click', function () { if (S().selected !== id) api.select(id); });
        r.addEventListener('keydown', function (e) { if (e.target === r && (e.key === 'Enter' || e.key === ' ')) { e.preventDefault(); api.select(id); } });
        k.reveal(r, { gap: 4, shown: false });
        r.paint = function (o, selected) {
          name.textContent = o.name;
          type.textContent = o.type;
          eye.classList.toggle('is-off', !o.visible);
          eye.setAttribute('aria-label', (o.visible ? 'Hide ' : 'Show ') + o.name);
          eye.setAttribute('aria-pressed', String(!!o.visible));
          foc.setAttribute('aria-label', 'Focus ' + o.name);
          dup.setAttribute('aria-label', 'Duplicate ' + o.name);
          del.setAttribute('aria-label', 'Delete ' + o.name);
          r.classList.toggle('is-selected', selected);
          r.setAttribute('aria-selected', String(selected));
        };
        return r;
      }
      function drop(id) {
        var r = rows[id];
        delete rows[id];
        r.gone = true;
        r.style.pointerEvents = 'none';
        r.classList.remove('is-selected');
        r.setShown(false);
        Dolly.motion.after(0.8, function () { if (r.parentNode) r.parentNode.removeChild(r); });
      }
      var lastSig = null, lastSel = null;
      function sync() {
        var s = S(), sig = JSON.stringify([s.items.map(function (o) { return [o.id, o.name, o.type, o.visible]; }), s.selected]);
        if (sig === lastSig) return;
        var first = lastSig === null, n = s.items.length, seen = {}, prev = null;
        lastSig = sig;
        s.items.forEach(function (o) { seen[o.id] = true; });
        Object.keys(rows).forEach(function (id) { if (!seen[id]) drop(id); });
        s.items.forEach(function (o) {
          var r = rows[o.id], fresh = !r;
          if (fresh) r = rows[o.id] = makeRow(o.id);
          r.paint(o, o.id === s.selected);
          var ref = prev ? prev.nextSibling : list.firstChild;
          while (ref && ref.gone) ref = ref.nextSibling;
          if (ref !== r) list.insertBefore(r, ref);
          if (fresh) r.setShown(true, !first && n <= 5);
          prev = r;
        });
        empty.setShown(!n, !first);
        count.textContent = n + '/' + MAX;
        add.setDisabled(n >= MAX);
        if (s.selected !== lastSel) {
          lastSel = s.selected;
          var r = rows[s.selected];
          if (r && n > 5 && r.offsetHeight) {              /* a long list: bring the selected row into its window */
            var top = r.offsetTop - list.offsetTop;
            if (top < list.scrollTop) list.scrollTop = top;
            else if (top + r.offsetHeight > list.scrollTop + list.clientHeight) list.scrollTop = top + r.offsetHeight - list.clientHeight;
          }
        }
      }
      store.subscribe(KEY, sync);
      sync();
    }
  });

  /* ================================================================ Inspector */
  var INFO_LIGHT = 'Drawn by Dolly and saved with the shot.', INFO_PROP = 'Places the stock model in the scene.';
  Dolly.registerSection({
    id: 'scene.inspector', drawer: 'scene', column: 0, order: 1,
    title: 'Inspector', info: INFO_LIGHT,
    render: function (body, ctx) {
      addStyle();
      var box = h('div', { 'class': 'dl-inspector' });
      body.appendChild(box);
      var built = null, ctl = {};
      var open = { beam: false, layers: false, cons: false }; /* stays as it is while you go from object to object */
      var form = { kind: 'Parent', target: null, anchor: 'Origin', keep: true };   /* the app's defaults */

      function tick() { var r = store.get('replay'); return r ? r.tick : 0; }
      function tools(o) {
        var seg = k.segmented({ options: ['Move', 'Rotate', 'Scale'], value: S().tool, width: 360, title: 'Gizmo',
          onChange: function (v) { var s = copy(S()); s.tool = v; put(s); } });
        ctl.tool = { el: seg, get: function () { return S().tool; } };
        var aim = k.button({ label: 'Aim from camera', type: 'primary', width: 'fill', onClick: function () {
          var cur = find(o.id);
          if (!cur) return;
          edit(o.id, { pos: VIEW.pos.slice(), rot: VIEW.rot.slice(), attachedTo: null, freePos: null }, 'Aim from camera');
          k.toast(cur.name + ' aimed from the camera');
        } });
        k.tooltip(aim, o.kind === 'light' ? 'Moves the light to the camera and points it along the current view, so a spot, barn or directional light shines where you are looking.'
          : 'Moves the object to the camera and keeps the current view angles, so it frames exactly what you see.', { delay: 500 });
        /* the app lands it on the floor right below it (End or Shift+D there); attached objects follow their socket */
        var free = attachValue(o) === 'free';
        var drop = k.button({ label: 'Drop to ground', disabled: !free, onClick: function () {
          var cur = find(o.id);
          if (!cur || attachValue(cur) !== 'free') return;
          if (Math.abs(cur.pos[2]) < 0.05) { k.toast(cur.name + ' is already on the ground'); return; }
          var p = cur.pos.slice();
          p[2] = 0;
          edit(o.id, { pos: p }, 'Drop to ground');
        } });
        k.tooltip(drop, free ? 'Lands it on the ground right below it, in one undo step.' : 'It follows its socket while it is attached.', { delay: 500 });
        return k.stack({ gap: 10 }, [seg, k.row({ gap: 8 }, [aim, drop])]);
      }
      function slider(o, key, label, opts) {
        var s = k.slider({ label: label, min: opts.min, max: opts.max, step: opts.step || 0, value: opts.get ? opts.get(o) : o[key], default: opts.def,
          format: opts.format, map: opts.map, snapStep: opts.snap, labelWidth: LABEL_W + GAP, trackWidth: TRACK_W,
          onChange: function (v, phase) {
            var cur = find(o.id);
            if (!cur) return;
            var p = {};
            if (opts.set) p = opts.set(cur, v); else p[key] = v;
            edit(o.id, p, label, phase);
          } });
        ctl[key + (opts.ix !== undefined ? opts.ix : '')] = { el: s, get: opts.get || function (x) { return x[key]; } };
        return s;
      }
      function vec(o, key, ix, label, min, max, format) {
        return slider(o, key, label, { min: min, max: max, format: format, ix: ix, def: 0,
          get: function (x) { return x[key][ix]; },
          set: function (x, v) { var a = x[key].slice(); a[ix] = v; var p = {}; p[key] = a; return p; } });
      }
      function angles(o) {
        return [vec(o, 'rot', 0, 'Pitch', -90, 90, '%.0f' + DEG), vec(o, 'rot', 1, 'Yaw', -180, 180, '%.0f' + DEG), vec(o, 'rot', 2, 'Roll', -180, 180, '%.0f' + DEG)];
      }
      function check(o, key, label, tip) {
        var c = hug(k.checkbox({ label: label, checked: !!o[key], info: tip, onChange: function (on) { var p = {}; p[key] = on; edit(o.id, p, label); } }));
        c.classList.add('scene-check');
        ctl[key] = { el: c, get: function (x) { return !!x[key]; } };
        return c;
      }
      function beamSummary(o) {
        var sh = o.shadows ? 'Shadows on' : 'Shadows off';
        if (CONE[o.type]) return Math.round(o.inner) + DEG + ' / ' + Math.round(o.outer) + DEG + DOT + sh;
        if (PARALLEL[o.type]) return 'Parallel' + DOT + sh;
        return sh;
      }
      function layersSummary(o) {
        var parts = [o.visible ? 'Visible' : 'Hidden'];
        if (o.kind !== 'light') parts.push(o.shadows ? 'Shadows on' : 'Shadows off');
        parts.push(o.players ? 'Players and world' : 'World only');
        return parts.join(DOT);
      }

      /* ---- light */
      function colourRow(o) {
        var dots = k.tempDots({ value: o.color, onPick: function (hex) { edit(o.id, colourPatch(hex), 'Light colour'); } });
        Array.prototype.forEach.call(dots.children, function (b, i) { b.setTooltip(TEMPS[i].tip); b.setAttribute('aria-label', TEMPS[i].tip); });
        var sw = k.swatch({ value: o.color, title: 'Light colour', onClick: function (e, el) {
          k.hideTooltip();
          var p = k.colorPicker({ anchor: el, value: find(o.id).color,
            onPreview: function (hex) { el.setValue(hex); dots.setValue(hex); },
            onCommit: function (hex) { edit(o.id, colourPatch(hex), 'Light colour'); } });
          p.el.classList.add('scene-hsv');
          /* it opened above the swatch: its own height counts there */
          var top = el.getBoundingClientRect().top;
          if (parseFloat(p.el.style.top) < top) p.el.style.top = Math.max(8, Math.round(top - 6 - p.el.offsetHeight)) + 'px';
          Array.prototype.forEach.call(p.el.querySelectorAll('.dk-hsv__preset'), function (b, i) { k.tooltip(b, TEMPS[i].tip, { delay: 500 }); });
        } });
        k.tooltip(sw, 'Pick a light colour', { delay: 500 });
        ctl.color = { el: sw, get: function (x) { return x.color; }, also: dots };
        var r = field('Colour', k.row({ gap: 9, align: 'center' }, [sw, dots]));
        r.classList.add('scene-colour');
        return r;
      }
      function lightRows(o) {
        var type = k.dropdown({ options: LIGHT_TYPES, value: o.type, title: 'Light type', onChange: function (v) { edit(o.id, { type: v }, 'Light type'); } });
        ctl.type = { el: type, get: function (x) { return x.type; } };
        var beam = k.disclosure({ label: 'Beam and shadows', open: open.beam, summary: beamSummary(o), gap: 15, onToggle: function (on) { open.beam = on; }, content: function () {
          var cur = find(o.id) || o, rows = [];
          if (CONE[cur.type]) {
            rows.push(slider(cur, 'inner', 'Inner cone', { min: 0, max: 89, format: '%.1f' + DEG, def: 22 }));
            rows.push(slider(cur, 'outer', 'Outer cone', { min: 1, max: 89.5, format: '%.1f' + DEG, def: 42 }));
          }
          return k.stack({ gap: 10 }, rows.concat(angles(cur), [check(cur, 'shadows', 'Cast shadows')]));
        } });
        ctl.beam = { el: { setValue: beam.setSummary }, get: beamSummary };
        return [
          k.stack({ gap: 10 }, [field('Light type', type), colourRow(o),
            slider(o, 'temp', 'Temp', { min: T_MIN, max: T_MAX, step: 10, snap: 200, format: '%.0f K', def: 5600, get: tempOf,
              set: function (x, v) { return { temp: v, color: tempHex(v) }; } }),
            slider(o, 'intensity', 'Intensity', { min: 0, max: 100, map: 'log1p', format: '%.1f', def: 6.5 }),
            slider(o, 'radius', 'Radius', { min: 16, max: 16384, map: 'log', format: '%.0f u', def: 220 })]),
          beam, layersRow(o), consRow(o)];
      }

      /* ---- prop and character */
      function modelRow(o) {
        var path = h('span', { 'class': 'scene-model__path' }), listOpen = false;
        var swap = iconButton('swap', 'Swap model', function () {
          if (listOpen) { k.closeMenus(); return; }
          var cur = find(o.id), models = modelsFor(cur), file = fileOf(cur.path);
          k.openMenu({ anchor: modelBox, width: 274, focusFirst: true, keyboard: false,
            items: models.map(function (m) { return { label: m.name, icon: m.icon, selected: fileOf(m.path) === file, model: m }; }),
            onSelect: function (it) { if (!it.selected) swapModel(o.id, it.model, models); },
            onClose: function () { listOpen = false; } });
          listOpen = true;
        });
        var modelBox = h('div', { 'class': 'scene-model' }, [path, swap]);
        k.tooltip(path, o.path || '', { delay: 500 });
        function set(p) { path.textContent = cutPath(p); path.setTooltip(p || ''); }
        set(o.path);
        ctl.path = { el: { setValue: set }, get: function (x) { return x.path; } };
        return field('Model', modelBox);
      }
      function attachRow(o) {
        var opts = attachOptions(o), sig = JSON.stringify(opts);
        var dd = k.dropdown({ options: opts, value: attachValue(o), width: 274, menuWidth: 274, title: 'Attached to', onChange: function (v) { attach(o.id, v); } });
        /* its choices are the other characters of the scene: they come, go and change their names */
        ctl.attached = { el: { setValue: function (v) {
          var now = attachOptions(o), s = JSON.stringify(now);
          if (s !== sig) { sig = s; dd.setOptions(now, v); } else dd.setValue(v);
        } }, get: attachValue };
        return field('Attached to', dd);
      }

      function keyButton(what, onClick) {
        var key = h('button', { type: 'button', 'class': 'scene-key' });
        key.innerHTML = '<svg width="14" height="18" viewBox="0 0 14 18" fill="none" aria-hidden="true"><path d="M7 4.7 11.3 9 7 13.3 2.7 9Z" stroke="currentColor" stroke-linejoin="round"/></svg>';
        k.tooltip(key, '', { delay: 500 });
        key.addEventListener('click', onClick);
        key.setValue = function (v) {
          key.classList.toggle('is-keyed', v === 2);
          key.classList.toggle('is-animated', v === 1);
          key.setTooltip(v === 2 ? 'Keyed here. Click to remove the key' : v === 1 ? 'Animated. Click to key here' : 'Click to key here');
          key.setAttribute('aria-label', v === 2 ? 'Remove the key' : 'Key ' + what);
        };
        return key;
      }
      function keyState(ks) { ks = ks || []; return ks.indexOf(tick()) >= 0 ? 2 : ks.length ? 1 : 0; }
      function toggled(ks) { ks = (ks || []).slice(); var t = tick(), i = ks.indexOf(t); if (i >= 0) ks.splice(i, 1); else ks.push(t); return ks; }

      /* ---- all: Transform and layers, with its key diamond (hollow: no key, filled: keyed elsewhere, gold: keyed here) */
      function layersRow(o) {
        var d = k.disclosure({ label: 'Transform and layers', open: open.layers, summary: layersSummary(o), gap: 15, onToggle: function (on) { open.layers = on; }, content: function () {
          var cur = find(o.id) || o, rows = [], nm = attachValue(cur) === 'free' ? 'Position ' : 'Offset ';
          ['X', 'Y', 'Z'].forEach(function (a, i) { rows.push(vec(cur, 'pos', i, nm + a, -4096, 4096, '%.1f')); });
          if (cur.kind !== 'light') rows = rows.concat(angles(cur));
          rows.push(check(cur, 'visible', 'Visible'));
          if (cur.kind !== 'light') rows.push(check(cur, 'shadows', 'Cast shadows', 'Sun and custom lights draw this object into their shadow maps.'));
          rows.push(check(cur, 'players', 'Include in players', 'Off by default: custom lights and props stay in Color and World, never the Players layer.'));
          return k.stack({ gap: 10 }, rows);
        } });
        ctl.layers = { el: { setValue: d.setSummary }, get: layersSummary };
        var key = keyButton('transform and layers', function () {
          var cur = find(o.id);
          if (cur) edit(o.id, { keys: toggled(cur.keys) }, 'Key transform');
        });
        ctl.key = { tick: true, el: key, get: function (x) { return keyState(x.keys); } };
        key.setValue(ctl.key.get(o));
        return h('div', { 'class': 'scene-disc' }, [d, key]);
      }

      /* ---- all: Constraints (closed, like the app: "Off" or "2 active" in its summary). Each one: its on/off box and
       * name ("Parent → Abrams · Hand R"), Remove, and its weight key in the same column as Transform's, then Weight. Then the new one: Type, Target,
       * Anchor (only when the target is a hero), Maintain world offset, and Add | Hand off here. */
      var KINDS = ['Parent', 'Point', 'Orient', 'Aim'];
      var KIND_TIP = { Parent: 'Follows the target’s position and rotation.', Point: 'Follows the target’s position only.',
        Orient: 'Follows the target’s rotation only.', Aim: 'Turns to face the target.' };
      var ANCHORS = ['Origin', 'Pelvis', 'Chest', 'Head', 'Hand L', 'Hand R'];
      function others(o) { return S().items.filter(function (i) { return i.id !== o.id; }); }
      function consOf(x, cid) { var cs = x.cons || []; for (var i = 0; i < cs.length; i++) if (cs[i].id === cid) return cs[i]; return null; }
      function consWith(x, cid, patch) {
        return (x.cons || []).map(function (c) {
          if (c.id !== cid) return c;
          var n = copy(c);
          for (var key in patch) if (Object.prototype.hasOwnProperty.call(patch, key)) n[key] = patch[key];
          return n;
        });
      }
      function consSummary(o) {
        var cs = o.cons || [], on = cs.filter(function (c) { return !c.muted; }).length;
        if (!cs.length) return 'Off';
        return on + ' active' + (cs.length > on ? DOT + (cs.length - on) + ' muted' : '');
      }
      function consSig(o) {
        return (o.cons || []).map(function (c) { return c.id + '>' + c.target + '/' + c.kind + '/' + c.anchor; }).join(',') + '|' +
          others(o).map(function (i) { return i.id + '=' + i.name + '=' + i.kind; }).join(',');
      }
      function consName(c) {
        var t = find(c.target);
        return c.kind + ' → ' + (t ? t.name : 'Missing object') + (t && t.kind === 'character' ? DOT + c.anchor : '');
      }
      function consItem(o, c) {
        var chk = k.checkbox({ label: consName(c), checked: !c.muted, onChange: function (on) {
          var cur = find(o.id);
          if (cur) edit(o.id, { cons: consWith(cur, c.id, { muted: !on }) }, on ? 'Turn constraint on' : 'Mute constraint');
        } });
        chk.classList.add('scene-check');                    /* centred on its row's buttons (hug() would lift it) */
        k.tooltip(chk, 'Untick to mute it and keep it.', { delay: 500 });
        ctl['cm' + c.id] = { el: chk, get: function (x) { var cc = consOf(x, c.id); return !!cc && !cc.muted; } };
        var key = keyButton('the weight', function () {
          var cur = find(o.id), cc = cur && consOf(cur, c.id);
          if (cc) edit(o.id, { cons: consWith(cur, c.id, { keys: toggled(cc.keys) }) }, 'Key constraint weight');
        });
        ctl['ck' + c.id] = { tick: true, el: key, get: function (x) { return keyState((consOf(x, c.id) || {}).keys); } };
        key.setValue(ctl['ck' + c.id].get(o));
        var del = iconButton('trash', 'Remove constraint', function () {
          k.hideTooltip();
          var cur = find(o.id);
          if (cur) edit(o.id, { cons: (cur.cons || []).filter(function (x) { return x.id !== c.id; }) }, 'Remove constraint');
        });
        var head = h('div', { 'class': 'scene-con' }, [chk, h('span', { 'class': 'scene-con__acts' }, [del, key])]);
        var weight = slider(o, 'cw', 'Weight', { ix: c.id, min: 0, max: 100, format: '%.0f %', def: 100,
          get: function (x) { var cc = consOf(x, c.id); return cc ? Math.round(cc.weight * 100) : 0; },
          set: function (x, v) { return { cons: consWith(x, c.id, { weight: Math.round(v) / 100 }) }; } });
        return k.stack({ gap: 10 }, [head, weight]);
      }
      function addCons(id, handoff) {
        var cur = find(id), t = find(form.target);
        if (!cur || !t || t.id === id) return;
        var n = cur.consNext || 1, list = (cur.cons || []).slice();
        list.push({ id: n, kind: form.kind, target: t.id, anchor: t.kind === 'character' ? form.anchor : 'Origin',
          keep: handoff ? true : form.keep, weight: 1, muted: false, keys: handoff ? [tick()] : [] });
        edit(id, { cons: list, consNext: n + 1 }, handoff ? 'Hand off' : 'Add constraint');
        if (handoff) k.toast(cur.name + ' handed to ' + t.name + ' at the playhead');
      }
      function newCons(o) {
        var list = others(o);
        if (!list.length) return muted('Place another object or hero to constrain to.');
        if (!form.target || form.target === o.id || !find(form.target)) form.target = list[0].id;
        var seg = k.segmented({ options: KINDS, value: form.kind, width: 274, title: 'Constraint type', onChange: function (v) { form.kind = v; } });
        KINDS.forEach(function (name, i) { k.tooltip(seg.children[i], KIND_TIP[name], { delay: 500 }); });
        var anchor = k.dropdown({ options: ANCHORS, value: form.anchor, width: 79, menuWidth: 120, title: 'Anchor', onChange: function (v) { form.anchor = v; } });
        var anchorRow = field('Anchor', anchor);
        function showAnchor() { var t = find(form.target); anchorRow.style.display = t && t.kind === 'character' ? '' : 'none'; }
        var target = k.dropdown({ options: list.map(function (i) { return { value: i.id, label: i.name }; }), value: form.target, width: 274, menuWidth: 274,
          title: 'Target', onChange: function (v) { form.target = v; showAnchor(); } });
        showAnchor();
        var keep = hug(k.checkbox({ label: 'Maintain world offset', checked: form.keep,
          info: 'On: it stays where it is and follows from there. Off: it jumps onto the target.', onChange: function (on) { form.keep = on; } }));
        keep.classList.add('scene-check');
        var add = k.button({ label: 'Add', width: 176, onClick: function () { addCons(o.id, false); } });
        var hand = k.button({ label: 'Hand off here', width: 176, onClick: function () { addCons(o.id, true); } });
        k.tooltip(add, 'Makes this object follow the target. Key its weight to blend it in and out.', { delay: 500 });
        k.tooltip(hand, 'Hands it to the target at the playhead, without a jump.', { delay: 500 });
        return k.stack({ gap: 10 }, [k.label('New constraint', { tone: 'muted' }), field('Type', seg), field('Target', target), anchorRow, keep,
          k.row({ gap: 8 }, [add, hand])]);
      }
      function consRow(o) {
        var d = k.disclosure({ label: 'Constraints', open: open.cons, summary: consSummary(o), gap: 15, onToggle: function (on) { open.cons = on; }, content: function () {
          var cur = find(o.id) || o, cs = cur.cons || [], groups = [];
          if (cs.length) {
            var bake = k.button({ label: 'Bake to Move keys', width: 360, onClick: function () {
              var now = find(o.id);
              if (!now || !(now.cons || []).length) return;
              var keys = (now.keys || []).slice();
              if (keys.indexOf(tick()) < 0) keys.push(tick());
              edit(o.id, { cons: [], keys: keys }, 'Bake to Move keys');
              k.toast(now.name + ': constraints baked into Move keys');
            } });
            k.tooltip(bake, 'Turns what the constraints do into Move keys and removes them, in one undo step.', { delay: 500 });
            groups.push(k.stack({ gap: 15 }, cs.map(function (c) { return consItem(cur, c); }).concat([bake])));
          }
          groups.push(newCons(cur));
          return k.stack({ gap: 15 }, groups);
        } });
        ctl.cons = { el: { setValue: d.setSummary }, get: consSummary };
        return d;
      }

      function build(o) {
        ctl = {};
        while (box.firstChild) box.removeChild(box.firstChild);
        if (!o) {
          ctx.setTitle('Inspector');
          ctx.setInfo(null);
          box.appendChild(muted('Select an object to edit it.'));
          return;
        }
        ctx.setTitle(o.name);
        ctx.setInfo(o.kind === 'light' ? INFO_LIGHT : INFO_PROP);
        var rows = o.kind === 'light' ? lightRows(o)
          : [modelRow(o), attachRow(o), slider(o, 'scale', 'Scale', { min: 0.05, max: 20, map: 'log', format: '%.2f', def: 1 }), layersRow(o), consRow(o)];   /* Kara 12-18 "change order": Attached to before Scale */
        box.appendChild(k.stack({ gap: 15 }, [tools(o)].concat(rows)));
      }
      function update(o) {
        Object.keys(ctl).forEach(function (key) {
          var c = ctl[key], v = c.get(o);
          c.el.setValue(v);
          if (c.also) c.also.setValue(v);
        });
        if (ctx.title() !== o.name) ctx.setTitle(o.name);
      }
      function sync() {
        var o = api.selected(), sig = o ? [o.id, o.kind, o.type, attachValue(o) === 'free', consSig(o)].join(':') : '';
        if (sig !== built) {
          var first = built === null;
          built = sig;
          if (first) build(o); else ctx.reflow(function () { build(o); });
          return;
        }
        if (o) update(o);
      }
      store.subscribe(KEY, sync);
      store.subscribe('replay', function () {
        var o = api.selected();
        if (o) Object.keys(ctl).forEach(function (key) { if (ctl[key].tick) ctl[key].el.setValue(ctl[key].get(o)); });
      });
      sync();
    }
  });
})();
