/* Dolly overlay prototype - drawers/library.js
 * The Library drawer (Stage layout, left edge), from the "Library, recommended" frame [F] 2976:6272.
 *
 * Section library.assets "Asset browser": four underlined tabs.
 *   Props, Characters: search + filter, a grid of tiles (115 x 143: picture 115 x 115, name band 28), 3 a row, two rows
 *     on screen, then it scrolls; a star on a tile keeps it under Favorites.
 *   Lights: the same grid, no search (five lights).
 *   Audio: search + what + whose, a summary line, flat hero rows. A row (or a hero in the list of heroes) goes into
 *     that hero: "< All heroes / Apollo", a search among the partners, one row per partner. A partner row adds the
 *     conversations of the two to the Voice track at the playhead (store event 'library-audio').
 *   Under the first three: Placement options.
 * Placing: a press on a tile starts a placement at once (the app has no threshold). The tile shows held, the chrome
 * fades to 14 % (Dolly.chrome.fade). Release over the empty screen places the object (Dolly.scene.add: a new row in
 * Scene objects, selected, one Undo step); release over the chrome, or Esc, cancels. While held the wheel pushes or
 * pulls the depth, R / Shift+R turn the yaw by the snap angle. A double-click places at the screen centre.
 *
 * Store 'library' { source, filter, search, favorites: [names], waiting, audio: { what, hero }, placement: { mode,
 * snapGrid, snapAngle, distance } }. waiting: true shows "Waiting for the model catalog..." instead of the props.
 * Store 'playhead' (seconds, optional) is the time the audio line names; 0 without it.
 * Dolly.library.place(name, x, y) / tiles() are for the self test.
 */
(function () {
  'use strict';
  var Dolly = window.Dolly;
  var k = Dolly.kit, h = k.h, store = Dolly.store, M = Dolly.motion;
  var KEY = 'library';

  var CSS = [
    '.lib { display: flex; flex-direction: column; gap: 15px; padding-top: 5px; }',
    '.lib [hidden] { display: none; }',
    '.lib-top { display: flex; flex-direction: column; gap: 10px; }',
    /* Tabs: 26 tall, 20 apart, on a 1 px line; the selected one is white with a 2 px line under it. At rest the tab
     * draws its own line; while the selection travels one bar carries it (as the kit does with its segments). */
    '.lib .dl-search { font-weight: 500; }',
    /* a list that scrolls keeps its bar in the card's own margin, so the content is always 360 wide */
    '.lib-scroll { width: 376px; overflow-x: hidden; overflow-y: auto; scrollbar-width: thin; scrollbar-color: var(--c-secondary) transparent; }',
    '.lib-grid { display: grid; width: 360px; grid-template-columns: repeat(3, minmax(0, 1fr)); gap: 6px 7px; }',
    '.lib-scroll--tiles { max-height: 292px; }',
    '.lib-tile { position: relative; display: flex; flex-direction: column; height: 143px; background: var(--c-field-soft); border-radius: var(--r-control); overflow: hidden; cursor: grab; user-select: none; outline: none; }',   /* Kara 12-18: a little round corner */
    '.lib-tile__thumb { display: flex; flex: none; align-items: center; justify-content: center; height: 115px; background: var(--c-thumb); color: var(--c-text-muted); overflow: hidden; }',
    '.lib-tile__thumb img { align-self: flex-end; width: 103px; height: 103px; object-fit: contain; display: block; pointer-events: none; }',
    '.lib-tile__name { padding: 7px 6px; color: var(--c-text-label); font: 400 11px/14px var(--font-ui); text-align: center; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }',
    '.lib-tile::after { content: ""; position: absolute; inset: 0; border-radius: inherit; box-shadow: inset 0 0 0 1px var(--c-text-muted); opacity: 0; pointer-events: none; transition: opacity var(--t-hover-out) var(--ease-soft); }',
    '@media (hover: hover) and (pointer: fine) { .lib-tile:hover::after { opacity: 1; transition: opacity var(--t-hover-in) var(--ease-out); } .lib-tile:hover .lib-tile__name { color: var(--c-text); } }',
    '.lib-tile.is-held { cursor: grabbing; }',
    '.lib-tile.is-held::after, .lib-tile:focus-visible::after { opacity: 1; }',
    '.lib-tile.is-held .lib-tile__name { color: var(--c-text); }',
    '.lib-tile:focus-visible::after { box-shadow: inset 0 0 0 1px var(--c-accent); }',
    '.lib-star { position: absolute; z-index: 1; top: 0; right: 0; width: 27px; height: 27px; padding: 7px; border: 0; background: transparent; cursor: pointer; opacity: 0; }',
    '.lib-star svg { display: block; fill: none; stroke: var(--c-text-label); stroke-width: 1; }',
    '.lib-star.is-on { opacity: 1; }',
    '.lib-star.is-on svg { fill: var(--c-mark-gold); stroke: var(--c-mark-gold); }',
    '.lib-star:focus-visible { opacity: 1; outline: 1px solid var(--c-accent); outline-offset: -3px; }',
    '@media (hover: hover) and (pointer: fine) { .lib-tile:hover .lib-star { opacity: 1; } .lib-star:not(.is-on):hover svg { stroke: var(--c-text); } }',
    /* Notice: 32 tall, info icon and one line */
    '.lib-notice { box-sizing: border-box; display: flex; align-items: center; gap: 8px; height: 32px; padding: 0 10px; background: var(--c-field-soft);',
    '  border: 1px solid var(--c-field-border); border-radius: var(--r-control); color: var(--c-text-muted); font: 400 12px/16px var(--font-ui); }',
    /* Audio */
    '.lib-crumb { display: flex; align-items: center; gap: 6px; height: 18px; color: var(--c-text-muted); font: 400 12px/16px var(--font-ui); }',
    '.lib-crumb button { -webkit-appearance: none; appearance: none; margin: 0; padding: 0; border: 0; background: transparent; color: var(--c-text-label); font: inherit; cursor: pointer; }',
    '@media (hover: hover) and (pointer: fine) { .lib-crumb button:hover { color: var(--c-text); } }',
    '.lib-crumb button:focus-visible { outline: 1px solid var(--c-accent); outline-offset: 2px; border-radius: 2px; }',
    '.lib-crumb b { color: var(--c-text); font-weight: 500; }',
    '.lib-audio { display: flex; flex-direction: column; gap: 10px; }',
    '.lib-sum { display: flex; align-items: center; justify-content: space-between; height: 18px; color: var(--c-text-muted); font: 400 11px/16px var(--font-ui); }',
    /* Kara 12-18 "i like how its done in fx": the sound list sits in the kit's well like the FX list (rim, scroll thumb inside) */
    '.lib-scroll--rows { width: 360px; max-height: 234px; scrollbar-width: auto; scrollbar-color: auto; }',
    /* Dec 18: the kit's list row with a portrait (.dk-lrow--portrait, 40 high, 8 / 8) */
    '.lib-row { color: var(--c-text); font: 400 12px/16px var(--font-ui); }',
    '.lib-row img { flex: none; width: 22px; height: 22px; border-radius: 50%; object-fit: cover; }',
    '.lib-row__name { flex: 1 1 auto; min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }',
    '.lib-row__n { color: var(--c-text-label); }',
    '.lib-row__go { display: flex; align-items: center; justify-content: center; width: 12px; height: 12px; margin-left: 2px; color: var(--c-text-label); }',
    /* Placement options: 20 under the list, a line, 20 */
    /* its checkboxes look like the other Stage checkboxes (Weather, Settings) */
    '.lib-place .dk-check { gap: 5px; }',
    '.lib-place { margin-top: 5px; padding-top: 20px; border-top: 1px solid var(--c-field-border); }'
  ].join('\n');
  if (!document.getElementById('dr-library')) document.head.appendChild(h('style', { id: 'dr-library', text: CSS }));

  var PROPS = [
    { name: 'Citi Crate 01', cat: 'Street', path: 'models/props/citi_crate_01.vmdl' },
    { name: 'Citi Crate 02', cat: 'Street', path: 'models/props/citi_crate_02.vmdl' },
    { name: 'Barrel 01 \u00b7 Street', cat: 'Street', path: 'models/props/barrel_01_street.vmdl' },
    { name: 'Bin', cat: 'Street', path: 'models/props/bin_01.vmdl' },
    { name: 'Citi Trashcan 01', cat: 'Street', path: 'models/props/citi_trashcan_01.vmdl' },
    { name: 'AC Tall', cat: 'Architecture', path: 'models/props/ac_tall_01.vmdl' },
    { name: 'ATM Default 01', cat: 'Misc', path: 'models/props/atm_default_01.vmdl' },
    { name: 'Car 01', cat: 'Vehicles', path: 'models/props/car_01.vmdl' },
    { name: 'Bus Front 01', cat: 'Vehicles', path: 'models/props/bus_front_01.vmdl' }
  ];
  var LIGHTS = ['Omni', 'Spot', 'Directional', 'Ortho', 'Barn'];
  var FILTERS = { Props: ['All', 'Favorites', 'Street', 'Architecture', 'Vehicles', 'Foliage', 'Misc'], Characters: ['All', 'Favorites'] };
  var SOURCES = ['Props', 'Characters', 'Lights', 'Audio'];
  var DIST_MIN = 48, DIST_MAX = 4000;

  /* ---- Audio: conversations by hero: { hero: [[partner, how many], ...] } (demo content, as in the Figma frames) */
  var TALKS = {
    'Abrams': [['Bebop', 1]], 'Bebop': [['Abrams', 1]], 'Haze': [['Apollo', 1], ['Ivy', 1]], 'Ivy': [['Haze', 1]], 'Kelvin': [['Lash', 1]], 'Lash': [['Kelvin', 1]],
    'Apollo': [['Abrams', 4], ['Bebop', 3], ['Billy', 3], ['Calico', 3], ['Grey Talon', 2], ['Haze', 2]].concat(
      ['Holliday', 'Infernus', 'Ivy', 'Kelvin', 'Lady Geist', 'Lash', 'McGinnis', 'Mina', 'Mirage', 'Mo & Krill', 'Paige', 'Paradox', 'Pocket', 'Rem', 'Seven', 'Shiv',
        'Silver', 'Sinclair', 'The Doorman', 'Venator', 'Victor', 'Vindicta', 'Violet', 'Viscous', 'Vyper', 'Warden', 'Wraith', 'Yamato']
        .map(function (n, i) { return [n, i % 10 === 4 ? 2 : 3]; }))
  };
  var TALKERS = ['Abrams', 'Bebop', 'Haze', 'Ivy', 'Kelvin', 'Lash'];      /* the rows under All heroes */
  var WHAT = {
    Convos: { bus: 'Voice' },
    VO: { bus: 'Voice', unit: 'line', items: ['Selected', 'Spotted', 'Thanks', 'Victory'] },
    Abilities: { bus: 'SFX', unit: 'sound', items: ['Ability 1', 'Ability 2', 'Ability 3', 'Ultimate'] },
    Weapons: { bus: 'SFX', unit: 'sound', items: ['Fire', 'Reload', 'Melee'] }
  };
  function sum(list) { return list.reduce(function (n, p) { return n + p[1]; }, 0); }
  function many(n, one) { return n + ' ' + one + (n === 1 ? '' : 's'); }

  if (!store.get(KEY)) {
    store.set(KEY, { source: 'Props', filter: 'All', search: '', favorites: [], waiting: false, audio: { what: 'Convos', hero: null },
      placement: { mode: 'Surface', snapGrid: true, snapAngle: true, distance: 600 } });
  }
  function S() { return store.get(KEY); }
  function patch(p, label) {
    var s = JSON.parse(JSON.stringify(S()));
    for (var key in p) if (Object.prototype.hasOwnProperty.call(p, key)) s[key] = p[key];
    store.set(KEY, s, label ? { history: true, label: label } : null);
  }
  function placementSummary(p) { return p.mode + ' \u00b7 ' + (p.snapGrid ? 'Snap 16 units' : 'Snap off'); }
  function playhead() { var t = store.get('playhead'); return typeof t === 'number' && isFinite(t) ? t : 0; }
  function atPlayhead() { return playhead().toFixed(2) + ' s'; }

  /* the tiles the current tab, search and filter show */
  function tiles() {
    var s = S(), q = (s.search || '').trim().toLowerCase();
    var list;
    if (s.source === 'Audio') return [];
    if (s.source === 'Lights') return LIGHTS.map(function (n) { return { name: n, source: 'Lights' }; });
    if (s.source === 'Characters') list = (Dolly.heroes || []).map(function (hh) { return { name: hh.name, source: 'Characters', src: hh.src }; });
    else list = PROPS.map(function (p) { return { name: p.name, cat: p.cat, source: 'Props', path: p.path }; });
    if (s.filter === 'Favorites') list = list.filter(function (t) { return s.favorites.indexOf(t.name) >= 0; });
    else if (s.source === 'Props' && s.filter !== 'All') list = list.filter(function (t) { return t.cat === s.filter; });
    if (q) list = list.filter(function (t) { return t.name.toLowerCase().indexOf(q) >= 0; });
    return list;
  }
  function objectFor(t, x, y, yaw) {
    var W = window.innerWidth, H = window.innerHeight;
    var pos = [Math.round((x - W / 2) * 2), Math.round((H / 2 - y) * 2), 0];
    var p = S().placement;
    if (p.snapGrid) pos = pos.map(function (v) { return Math.round(v / 16) * 16; });
    if (t.source === 'Lights') {
      return { name: t.name, kind: 'light', type: t.name, color: '#F4F7FF', intensity: 6.5, radius: 220, inner: 22, outer: 42,
        rot: [0, yaw, 0], shadows: true, pos: pos, players: false };
    }
    if (t.source === 'Characters') {
      return { name: t.name, kind: 'character', type: 'Character', path: 'models/heroes/' + t.name.toLowerCase().replace(/[^a-z0-9]+/g, '_') + '.vmdl',
        scale: 1, pos: pos, rot: [0, yaw, 0], shadows: true, players: false, pose: 'Idle' };
    }
    return { name: t.name, kind: 'prop', type: 'Prop', path: t.path, scale: 1, pos: pos, rot: [0, yaw, 0], shadows: true, players: false };
  }
  function place(t, x, y, yaw) {
    if (!Dolly.scene) return null;
    var o = objectFor(t, x, y, yaw || 0);
    o.at = [Math.round(x), Math.round(y), o.pos[0], o.pos[1], o.pos[2]];     /* its screen point */
    return Dolly.scene.add(o, { label: 'Place ' + t.name });
  }

  /* stand-in pictures: a 22 px line cube for a model, a lamp for a light */
  var CUBE = '<svg width="22" height="22" viewBox="0 0 22 22" fill="none" stroke="currentColor" stroke-width="1.2" stroke-linejoin="round">' +
    '<path d="M11 2.5 19 6.5v9L11 19.5 3 15.5v-9z"/><path d="M3 6.5 11 10.5 19 6.5M11 10.5v9"/></svg>';
  var LAMP = '<svg width="22" height="22" viewBox="0 0 22 22" fill="none" stroke="currentColor" stroke-width="1.2" stroke-linecap="round"><circle cx="11" cy="11" r="3.6"/>' +
    '<path d="M11 2.5v2M11 17.5v2M2.5 11h2M17.5 11h2M5 5l1.4 1.4M15.6 15.6 17 17M17 5l-1.4 1.4M6.4 15.6 5 17"/></svg>';
  var STAR = '<svg width="13" height="13" viewBox="0 0 13 13"><path d="M6.5 .8 8.2 4.4 12.1 4.8 9.2 7.4 10 11.3 6.5 9.3 3 11.3 3.8 7.4 .9 4.8 4.8 4.4z"/></svg>';

  /* ---- underlined tabs: the kit's (kit.tabs, shared with the Rig drawer since 12-18) */
  function tabs(o) { return k.tabs(o); }

  /* Rail icon, Figma: Icon / Library, 23 px. The kit still has the older 20 px glyph and keeps its icon table to itself, so
   * the drawer is registered with an element (the 16 px form the Move to list shows) and kit.icon draws the 23 px form for
   * the rail, as drawers/fx.js does. When the kit's own 'library' is 23 px wide this steps aside. */
  var ICON = 'library';
  (function () {
    var kit = Dolly.kit, kitIcon = kit.icon, GLYPH = '<path d="M3 3H9.5V9.5H3V3ZM13.5 3H20V9.5H13.5V3ZM3 13.5H9.5V20H3V13.5ZM13.5 13.5H20V20H13.5V13.5Z"/>';
    if (kitIcon('library').getAttribute('width') !== '20') return;
    function drawn(size) {
      var svg = kitIcon('library', { size: size });
      svg.setAttribute('viewBox', '0 0 23 23');
      svg.innerHTML = '<g stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round">' + GLYPH + '</g>';
      return svg;
    }
    var el = ICON = kit.h('span', { 'class': 'dk-menu__glyph' }, [drawn(16)]);
    kit.icon = function (n, o) { return n === el ? drawn((o && o.size) || 23) : kitIcon(n, o); };
  })();
  Dolly.registerDrawer({ id: 'library', title: 'Library', icon: ICON, side: 'left', columns: 1, modes: ['stage'] });

  var held = null;              /* the placement in progress: { tile, el, yaw, depth, end() } */
  Dolly.library = {
    tiles: tiles,
    place: function (name, x, y) { var t = tiles().filter(function (q) { return q.name === name; })[0]; return t ? place(t, x, y, 0) : null; },
    holding: function () { return held ? { name: held.tile.name, yaw: held.yaw, depth: held.depth, wheeled: !!held.wheeled } : null; },
    cancel: function () { if (held) held.end(null, true); }
  };

  Dolly.registerSection({
    id: 'library.assets', drawer: 'library', column: 0, order: 0,
    title: 'Asset browser', info: 'Drag a model, character or light into the scene, or double-click to place it. Sounds go to the timeline at the playhead.',
    render: function (body, ctx) {
      var tabRow = tabs({ options: SOURCES, value: S().source, title: 'Asset browser',
        onChange: function (v) { patch({ source: v, search: '', filter: 'All', audio: { what: S().audio.what, hero: null } }); } });

      /* "< All heroes / Apollo" */
      var back = h('button', { type: 'button', text: '\u2039 All heroes' });
      back.addEventListener('click', function () { goHero(null); });
      var here = h('b');
      var crumb = h('div', { 'class': 'lib-crumb' }, [back, h('span', { text: '/' }), here]);

      var search = h('input', { type: 'text', 'class': 'dl-search', spellcheck: 'false' });
      search.value = S().search || '';
      search.addEventListener('input', function () { patch({ search: search.value }); });
      search.addEventListener('keydown', function (e) {
        if (e.key === 'Escape' && search.value) { e.preventDefault(); e.stopPropagation(); search.value = ''; patch({ search: '' }); }
        else if (e.key === 'Escape') search.blur();
      });
      var filter = k.dropdown({ options: FILTERS.Props, value: S().filter, title: 'Filter', menuWidth: 140, onChange: function (v) { patch({ filter: v }); } });
      var what = k.dropdown({ options: Object.keys(WHAT), value: S().audio.what, title: 'Kind of sound', menuWidth: 140,
        onChange: function (v) { patch({ audio: { what: v, hero: S().audio.hero }, search: '' }); } });
      var whose = k.dropdown({ options: ['All heroes'].concat(Object.keys(TALKS).sort()), value: 'All heroes', title: 'Hero', menuWidth: 160,
        onChange: function (v) { goHero(v === 'All heroes' ? null : v); } });
      var searchRow = k.row({ gap: 8 }, [search, filter, what, whose]);
      function goHero(name) { patch({ audio: { what: S().audio.what, hero: name }, search: '' }); }

      var grid = h('div', { 'class': 'lib-grid', role: 'listbox', 'aria-label': 'Assets' });
      var gridBox = h('div', { 'class': 'lib-scroll lib-scroll--tiles' }, [grid]);
      var noticeText = h('span');
      var notice = h('div', { 'class': 'lib-notice' }, [k.icon('info', { size: 13 }), noticeText]);

      var sumLeft = h('span', { 'class': 'dk-tnum' }), sumRight = h('span', { 'class': 'dk-tnum' });
      var rows = h('div', { 'class': 'lib-scroll lib-scroll--rows dk-well', role: 'list', 'aria-label': 'Sounds' });
      var audio = h('div', { 'class': 'lib-audio' }, [h('div', { 'class': 'lib-sum' }, [sumLeft, sumRight]), rows]);

      var pControls = null;
      var placement = k.disclosure({ label: 'Placement options', open: false, summary: placementSummary(S().placement), gap: 15, content: function () {
        var p = S().placement;
        var mode = k.segmented({ options: ['Surface', 'Distance'], value: p.mode, title: 'Placement',
          onChange: function (v) { setP({ mode: v }, 'Placement'); } });
        k.tooltip(mode.children[0], 'Lands on roofs, stairs, props and streets using live scene depth, falling back to map ground.', { delay: 500 });
        var grid16 = hug(k.checkbox({ label: 'Snap grid (16 units)', checked: p.snapGrid, onChange: function (on) { setP({ snapGrid: on }, 'Snap grid'); } }));
        var ang = hug(k.checkbox({ label: 'Snap angle (15\u00b0)', checked: p.snapAngle, onChange: function (on) { setP({ snapAngle: on }, 'Snap angle'); } }));
        var dist = k.slider({ label: 'Distance', min: DIST_MIN, max: DIST_MAX, value: p.distance, default: 600, map: 'log', format: '%.0f u',
          labelWidth: 76, onChange: function (v) { setP({ distance: v }); } });
        pControls = { mode: mode, grid: grid16, angle: ang, dist: dist };
        return k.stack({ gap: 10 }, [mode, grid16, ang, dist]);
      } });
      function setP(p, label) {
        var next = JSON.parse(JSON.stringify(S().placement));
        for (var key in p) if (Object.prototype.hasOwnProperty.call(p, key)) next[key] = p[key];
        patch({ placement: next }, label);
      }
      var placeBox = h('div', { 'class': 'lib-place' }, [placement]);

      body.appendChild(h('div', { 'class': 'lib' }, [h('div', { 'class': 'lib-top' }, [tabRow, crumb, searchRow]), gridBox, notice, audio, placeBox]));

      /* ---- tiles */
      function tileEl(t, favs) {
        var thumb = h('span', { 'class': 'lib-tile__thumb' });
        if (t.src) thumb.appendChild(h('img', { src: t.src, alt: '', draggable: 'false' }));
        else thumb.innerHTML = t.source === 'Lights' ? LAMP : CUBE;
        var el = h('div', { 'class': 'lib-tile' + (held && held.tile.name === t.name ? ' is-held' : ''), role: 'option', tabindex: '0', 'data-name': t.name, 'aria-label': t.name }, [
          thumb, h('span', { 'class': 'lib-tile__name', text: t.name })
        ]);
        if (t.source !== 'Lights') {
          var star = h('button', { type: 'button', 'class': 'lib-star' });
          star.innerHTML = STAR;
          el.markFavorite = function (fav) {
            star.classList.toggle('is-on', fav);
            star.setAttribute('aria-pressed', String(fav));
            star.setAttribute('aria-label', (fav ? 'Remove ' : 'Add ') + t.name + (fav ? ' from' : ' to') + ' favorites');
          };
          el.markFavorite(favs.indexOf(t.name) >= 0);
          ['pointerdown', 'dblclick', 'keydown'].forEach(function (type) { star.addEventListener(type, function (e) { e.stopPropagation(); }); });
          star.addEventListener('click', function (e) {
            e.stopPropagation();
            var f = S().favorites.slice(), i = f.indexOf(t.name);
            if (i >= 0) f.splice(i, 1); else f.push(t.name);
            patch({ favorites: f }, 'Favorite');
          });
          el.appendChild(star);
        }
        el.addEventListener('pointerdown', function (e) { if (e.button === 0) startPlace(t, el, e); });
        el.addEventListener('dblclick', function () { place(t, window.innerWidth / 2, window.innerHeight / 2, 0); });
        el.addEventListener('keydown', function (e) { if (e.key === 'Enter') { e.preventDefault(); place(t, window.innerWidth / 2, window.innerHeight / 2, 0); } });
        return el;
      }

      function startPlace(t, el, e) {
        if (held) held.end(null, true);
        e.preventDefault();
        k.hideTooltip();
        var p = S().placement;
        var st = { tile: t, el: el, yaw: 0, depth: p.distance };
        el.classList.add('is-held');
        if (Dolly.chrome) Dolly.chrome.fade(true);
        function wheel(ev) {
          ev.preventDefault();
          st.wheeled = true;                    /* the drop now goes by Distance */
          st.depth = Math.max(DIST_MIN, Math.min(DIST_MAX, st.depth * Math.pow(1.1, ev.deltaY > 0 ? -1 : 1)));
          if (Dolly.marks && Dolly.marks.render) Dolly.marks.render();
        }
        function key(ev) {
          if (ev.key === 'Escape') { ev.preventDefault(); ev.stopPropagation(); end(null, true); }
          else if (ev.key === 'r' || ev.key === 'R') {
            ev.preventDefault();
            var stepDeg = S().placement.snapAngle ? 15 : 5;
            st.yaw = ((st.yaw + (ev.shiftKey ? -stepDeg : stepDeg) + 540) % 360) - 180;
          }
        }
        var stopTrack = k.trackPointer(function () {}, function (ev, cancelled) { end(ev, cancelled); });
        window.addEventListener('wheel', wheel, { passive: false, capture: true });
        window.addEventListener('keydown', key, true);
        function end(ev, cancelled) {
          if (held !== st) return;
          held = null;
          stopTrack();
          window.removeEventListener('wheel', wheel, true);
          window.removeEventListener('keydown', key, true);
          el.classList.remove('is-held');
          if (Dolly.chrome) Dolly.chrome.fade(false);
          if (!cancelled && ev && Dolly.chrome && Dolly.chrome.isEmptyAt(ev.clientX, ev.clientY)) place(t, ev.clientX, ev.clientY, st.yaw);
          if (Dolly.marks && Dolly.marks.render) Dolly.marks.render();      /* the reticle and the drop label go with the hold */
        }
        st.end = end;
        held = st;
      }

      /* ---- audio rows: portrait, name, how many, > */
      function rowEl(name, icon, n, go, act) {
        var r = h('div', { 'class': 'lib-row dk-lrow dk-lrow--portrait', role: 'listitem', tabindex: '0', 'data-name': name }, [
          h('img', { src: icon || '', alt: '', draggable: 'false' }), h('span', { 'class': 'lib-row__name', text: name }),
          n === null ? null : h('span', { 'class': 'lib-row__n dk-tnum', text: String(n) }),
          go ? h('span', { 'class': 'lib-row__go' }, k.icon('chevron-right')) : null
        ]);
        r.addEventListener('click', act);
        r.addEventListener('keydown', function (e) { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); act(); } });
        return r;
      }
      function addSound(p, label) {
        p.bus = WHAT[p.what].bus; p.at = playhead();
        store.emit('library-audio', p);
        k.toast(label + ' added to ' + p.bus + ' at ' + atPlayhead());
      }
      function target(s) { return s.audio.what === 'Convos' && s.audio.hero ? '' : 'Adds to ' + WHAT[s.audio.what].bus + ' at playhead ' + atPlayhead(); }
      /* what the Audio tab shows now: { left, none, rows: [...] } */
      function audioRows(s) {
        var w = WHAT[s.audio.what], convos = s.audio.what === 'Convos', hero = s.audio.hero, q = (s.search || '').trim().toLowerCase();
        function match(n) { return !q || n.toLowerCase().indexOf(q) >= 0; }
        function count(n) { return convos ? sum(TALKS[n]) : w.items.length; }
        if (!hero) {
          var total = TALKERS.reduce(function (n, x) { return n + count(x); }, 0);
          /* a conversation has two sides: seven sides here and one of Apollo's are four conversations */
          return { left: convos ? many(Math.ceil(total / 2), 'conversation') : many(total, w.unit), none: 'No heroes match this search.',
            rows: TALKERS.filter(match).map(function (n) { return rowEl(n, Dolly.heroIcon(n), count(n), true, function () { goHero(n); }); }) };
        }
        if (!convos) {
          return { left: many(w.items.length, w.unit), none: 'No sounds match this search.',
            rows: w.items.filter(match).map(function (n) {
              return rowEl(n, Dolly.heroIcon(hero), null, false, function () { addSound({ what: s.audio.what, hero: hero, name: n }, hero + ' \u00b7 ' + n); });
            }) };
        }
        return { left: many(TALKS[hero].length, 'partner') + ' \u00b7 ' + many(sum(TALKS[hero]), 'convo'), none: 'No partners match this search.',
          rows: TALKS[hero].filter(function (p) { return match(p[0]); }).map(function (p) {
            return rowEl(p[0], Dolly.heroIcon(p[0]), p[1], true, function () { addSound({ what: 'Convos', hero: hero, partner: p[0], count: p[1] }, hero + ' and ' + p[0]); });
          }) };
      }

      function hint(s) {
        if (s.source === 'Characters') return 'Search characters';
        if (s.source !== 'Audio') return 'Search models';
        if (!s.audio.hero) return 'Search quotes...';
        return 'Search ' + s.audio.hero + '\'s ' + (s.audio.what === 'Convos' ? 'partners' : WHAT[s.audio.what].unit + 's');
      }
      function nothing(s) {
        if (s.source === 'Props' && s.waiting) return 'Waiting for the model catalog...';
        if (s.filter === 'Favorites' && !s.search) return 'No favorites yet. The star on a tile adds it.';
        return 'No ' + (s.source === 'Characters' ? 'characters' : 'models') + (s.search ? ' match this search.' : ' of this kind.');
      }
      function fill(box, kids) { while (box.firstChild) box.removeChild(box.firstChild); kids.forEach(function (c) { box.appendChild(c); }); }

      function build(s, list) {
        var a = s.source === 'Audio' ? audioRows(s) : null, some = a ? a.rows.length > 0 : list.length > 0;
        crumb.hidden = !a || !s.audio.hero;
        here.textContent = s.audio.hero || '';
        searchRow.hidden = s.source === 'Lights';
        search.placeholder = hint(s);
        search.setAttribute('aria-label', hint(s));
        filter.hidden = !!a;
        if (FILTERS[s.source]) filter.setOptions(FILTERS[s.source], s.filter);
        what.hidden = !a;
        what.setValue(s.audio.what);
        whose.hidden = !a || !!s.audio.hero;
        whose.setValue('All heroes');
        fill(grid, list.map(function (t) { return tileEl(t, s.favorites); }));
        gridBox.hidden = !!a || !some;
        audio.hidden = !a;
        fill(rows, a ? a.rows : []);
        if (a) { sumLeft.textContent = a.left; sumRight.textContent = target(s); rows.hidden = !some; }
        notice.hidden = some;
        noticeText.textContent = a ? a.none : nothing(s);
        placeBox.hidden = !!a;
        gridBox.scrollTop = 0; rows.scrollTop = 0;
      }
      var lastSig = null, lastPage = null;
      function sync() {
        var s = S(), list = s.source === 'Props' && s.waiting ? [] : tiles();
        tabRow.setValue(s.source);
        if (search.value !== (s.search || '')) search.value = s.search || '';
        if (pControls) {
          var p = s.placement;
          pControls.mode.setValue(p.mode); pControls.grid.setValue(p.snapGrid); pControls.angle.setValue(p.snapAngle); pControls.dist.setValue(p.distance);
        }
        placement.setSummary(placementSummary(s.placement));
        Array.prototype.forEach.call(grid.children, function (el) { if (el.markFavorite) el.markFavorite(s.favorites.indexOf(el.getAttribute('data-name')) >= 0); });
        var sig = JSON.stringify([s.source, s.filter, s.search, !!s.waiting, s.audio, list.map(function (t) { return t.name; })]);
        if (sig === lastSig) return;
        var first = lastSig === null;
        lastSig = sig;
        var page = JSON.stringify([s.source, s.audio.hero]), turned = !first && page !== lastPage;
        lastPage = page;
        if (first) build(s, list); else ctx.reflow(function () { build(s, list); });
        if (turned) { k.enter(gridBox); k.enter(audio); k.enter(notice); }
      }
      store.subscribe(KEY, sync);
      store.subscribe('playhead', function () { sumRight.textContent = target(S()); });
      sync();
    }
  });
  function hug(el) { el.style.alignSelf = 'flex-start'; return el; }
})();
