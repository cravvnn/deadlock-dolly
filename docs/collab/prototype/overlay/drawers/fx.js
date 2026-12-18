/* Dolly overlay prototype - drawers/fx.js
 * The FX drawer (Stage layout, left edge, between Weather and Rig), after the Figma frame Drawer / FX 2994:7464. Two
 * columns:
 *   fx.preview   (column 0)  Preview: the selected effect as a small moving picture, drawn here on a canvas
 *   fx.filter    (column 1)  Live FX filter: search and Hide all, the category tabs and Reset, the list of effects
 *                            (a press on a row selects it, the eye hides or shows it, Solo leaves only it), a footnote
 *
 * Store 'fx' { tab, search, selected, hidden: [ids], solo: id | null }. Hiding, Solo and Reset are one Undo step each.
 * The picture only runs while it can be seen: it stops when the drawer closes, when the section is hidden or collapsed
 * and when the browser tab is in the background. Reduced motion: one still picture.
 */
(function () {
  'use strict';
  var Dolly = window.Dolly;
  var k = Dolly.kit, h = k.h, store = Dolly.store;
  var KEY = 'fx', DRAWER = 'fx';

  /* look = how the preview draws it (see PREVIEW below) */
  var EFFECTS = [
    { id: 'ice-beam', name: 'Ice Beam Dmg', owner: 'Kelvin', file: 'ice_beam_dmg.vpcf', cat: 'Abilities', count: 3, look: ['beam', 'ice'] },
    { id: 'muzzle-flash', name: 'Muzzle Flash', owner: 'Trooper', file: 'trooper_muzzle_flash.vpcf', cat: 'Combat', count: 6, look: ['flash', 'fire'] },
    { id: 'storm-cloud', name: 'Storm Cloud', owner: 'Seven', file: 'seven_storm_cloud.vpcf', cat: 'Abilities', count: 1, look: ['cloud', 'storm'] },
    { id: 'sprint', name: 'Sprint', owner: 'World', file: 'sprint.vpcf', cat: 'World', count: 2, look: ['streaks', 'pale'] },
    { id: 'impact-glass', name: 'Impact Glass', owner: 'Combat', file: 'impact_glass.vpcf', cat: 'Combat', count: 4, look: ['shards', 'ice'] },
    { id: 'headshot', name: 'Headshot', owner: 'Combat', file: 'headshot.vpcf', cat: 'Combat', count: 1, look: ['flash', 'red'] }
  ];
  var TABS = ['All', 'Abilities', 'Combat', 'World', 'Hidden'];

  if (!store.get(KEY)) store.set(KEY, { tab: 'All', search: '', selected: 'muzzle-flash', hidden: ['headshot'], solo: null });
  function S() { return store.get(KEY); }
  function patch(p, label) { store.set(KEY, Object.assign({}, S(), p), label ? { history: true, label: label } : null); }
  function effect(id) { for (var i = 0; i < EFFECTS.length; i++) if (EFFECTS[i].id === id) return EFFECTS[i]; return null; }
  function isHidden(s, id) { return s.hidden.indexOf(id) >= 0; }

  function setHidden(id, on) {
    var s = S(), list = s.hidden.filter(function (x) { return x !== id; });
    if (on) list.push(id);
    patch({ hidden: list, solo: on && s.solo === id ? null : s.solo }, on ? 'Hide effect' : 'Show effect');
  }
  function toggleSolo(id) {
    var s = S();
    if (s.solo === id) patch({ solo: null }, 'Solo effect');
    else patch({ solo: id, hidden: s.hidden.filter(function (x) { return x !== id; }) }, 'Solo effect');
  }
  function toggleAll() {
    var all = S().hidden.length >= EFFECTS.length;
    patch({ hidden: all ? [] : EFFECTS.map(function (e) { return e.id; }), solo: null }, all ? 'Show all effects' : 'Hide all effects');
  }
  function listed(s) {
    var q = (s.search || '').trim().toLowerCase();
    return EFFECTS.filter(function (e) {
      if (s.tab === 'Hidden' ? !isHidden(s, e.id) : s.tab !== 'All' && e.cat !== s.tab) return false;
      return !q || (e.name + ' ' + e.owner + ' ' + e.file).toLowerCase().indexOf(q) >= 0;
    });
  }

  /* ---------------------------------------------------------------- the drawer's icon
   * Figma: Icon / FX, 23 px. The kit has no such glyph and keeps its icon table to itself, so the drawer is registered
   * with an element (the 16 px glyph the Move to list shows) and kit.icon draws that element's 23 px form for the rail.
   * When the kit gets an icon named 'fx' this steps aside. */
  function svg(w, vb, body, cls) {
    var t = document.createElement('span');
    t.innerHTML = '<svg xmlns="http://www.w3.org/2000/svg" width="' + w + '" height="' + w + '" viewBox="0 0 ' + vb + ' ' + vb + '" fill="none" stroke="currentColor" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true" focusable="false" class="' + (cls || 'dk-icon') + '">' + body + '</svg>';
    return t.firstChild;
  }
  var SPARK = '<path stroke-width="1.4" d="M9.5 4.6C10.5 9.4 13.1 12 17.9 13C13.1 14 10.5 16.6 9.5 21.4C8.5 16.6 5.9 14 1.1 13C5.9 12 8.5 9.4 9.5 4.6Z"/>' +
    '<path stroke-width="1.4" d="M18.3 2.6V7.4M15.9 5H20.7M19.6 17.6V20.4M18.2 19H21"/>';
  var ICON = 'fx';
  if (k.iconNames().indexOf('fx') < 0) {
    ICON = h('span', { 'class': 'dk-menu__glyph' }, [svg(16, 23, SPARK)]);
    var kitIcon = k.icon;
    k.icon = function (name, opts) { return name === ICON ? svg((opts && opts.size) || 23, 23, SPARK, 'dk-icon dk-icon--fx') : kitIcon(name, opts); };
  }

  /* ---------------------------------------------------------------- styles of this drawer */
  (function style() {
    if (document.getElementById('dr-fx')) return;
    var s = document.createElement('style');
    s.id = 'dr-fx';
    /* Figma: 265 px of preview, 30, 385 px of list (the engine gives 360, 50, 360). Only while the drawer holds nothing but
     * its own two sections, Preview in the first column and Live FX filter in the second; any other arrangement keeps the
     * engine's columns. Kara 12-18 "rearrangement kinda doesnt work": with both stacked in one column the filter was
     * squeezed to Preview's 265 px and its tabs and Reset were cut off. */
    var own = '.dl-drawer[data-drawer="fx"]:not(:has(:is(.dl-section:not([data-section-id^="fx."]), .dl-ph:not([data-for^="fx."]))))' +
      ':has(.dl-col[data-col="0"] > :is([data-section-id="fx.preview"], [data-for="fx.preview"]))' +
      ':has(.dl-col[data-col="1"] > :is([data-section-id="fx.filter"], [data-for="fx.filter"]))';
    s.textContent = [
      own + ' .dl-cols { gap: 30px; }',
      own + ' .dl-col[data-col="0"], ' + own + ' .dl-col[data-col="0"] > * { width: 265px; }',
      own + ' .dl-col[data-col="1"], ' + own + ' .dl-col[data-col="1"] > * { width: 385px; }',
      '.fx-preview { position: relative; box-sizing: border-box; width: 100%; height: 354px; overflow: hidden; background: var(--c-field); border: 1px solid var(--c-field-border); border-radius: 10px; }',
      '.fx-preview canvas { display: block; width: 100%; height: 100%; object-fit: cover; }',      /* a narrow box cuts the sides, nothing is squeezed */

      '.fx-search { box-sizing: border-box; display: flex; align-items: center; gap: 8px; flex: 1 1 auto; min-width: 0; height: 34px; padding: 0 13px 0 8px;',
      '  background: var(--c-field); border: 1px solid var(--c-field-border); border-radius: var(--r-control); color: var(--c-text-muted); cursor: text; }',
      '.fx-search:focus-within { border-color: var(--c-accent); }',
      '.fx-search input { flex: 1 1 auto; min-width: 0; height: 100%; margin: 0; padding: 0; border: 0; outline: none; background: transparent; color: var(--c-text); font: 500 12px/18px var(--font-ui); }',
      '.fx-search input::placeholder { color: var(--c-text-muted); opacity: 1; }',
      '.fx-all { padding: 0; }',
      /* Kara 12-18 "why paddings are so different": every tab is its name plus the same room each side (the spare
       * width is shared out evenly), selected or not, so All is not wide and Hidden 1 is not tight */
      '.fx-tabs .dk-seg__item, .fx-tabs .dk-seg__item.is-selected { flex: 1 1 auto; padding: 0 8px; }',
      '.fx-tabs .dk-seg__item:last-of-type:not(.is-selected, :hover) { color: var(--c-text-muted); }',      /* Hidden is quieter */

      /* Dec 18: the list sits in the kit's well (five two-line rows, 48 each), rows are the kit's (.dk-lrow--two), no dot */
      '.fx-list { height: 242px; overflow-y: scroll; }',
      '.fx-row__text { flex: 1 1 auto; min-width: 0; }',
      '.fx-row__name, .fx-row__source { display: block; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }',
      '.fx-row__name { font: 500 12px/18px var(--font-ui); color: var(--c-text-label); }',
      '.fx-row__source { font: 400 11px/16px var(--font-ui); color: var(--c-text-muted); }',
      '.fx-row__count { flex: none; margin-left: 8px; font: 400 11px/16px var(--font-ui); color: var(--c-text-muted); }',
      '.fx-row.is-quiet .fx-row__name, .fx-row.is-quiet .fx-row__source, .fx-row.is-quiet .fx-row__count { color: var(--c-icon-disabled); }',
      '.fx-solo, .fx-eye { -webkit-appearance: none; appearance: none; margin: 0; border: 0; padding: 0; flex: none; cursor: pointer; color: var(--c-text-label); outline: none;',
      '  transition: color var(--t-hover-out) var(--ease-soft), background-color var(--t-hover-out) var(--ease-soft); }',
      /* Solo: on the row under the pointer, on the selected one and on the one that is solo; never on a hidden effect */
      '.fx-solo { display: none; height: 20px; margin: 0 -2px 0 8px; padding: 0 7px; border-radius: 10px; background: var(--c-field-soft); font: 500 11px/14px var(--font-ui); }',
      '.fx-row.is-selected .fx-solo, .fx-row:focus-visible .fx-solo, .fx-solo:focus-visible, .fx-solo.is-on { display: block; }',
      '@media (hover: hover) and (pointer: fine) { .fx-row:hover .fx-solo { display: block; } }',
      '.fx-row.is-hidden .fx-solo, .fx-row.is-hidden .fx-row__count { display: none !important; }',
      '.fx-solo.is-on { background: var(--c-secondary); color: var(--c-text); }',
      '.fx-eye { width: 24px; height: 24px; margin-left: 8px; background: transparent; border-radius: var(--r-control); }',
      '.fx-eye svg { display: block; }',
      '.fx-eye .fx-slash { display: none; }',
      '.fx-eye.is-off .fx-slash { display: inline; }',
      '@media (hover: hover) and (pointer: fine) { .fx-solo:hover, .fx-eye:hover { color: var(--c-text); transition-duration: var(--t-hover-in); } }',
      '.fx-solo:focus-visible, .fx-eye:focus-visible { outline: 1px solid var(--c-accent); outline-offset: -1px; }',
      '.fx-none { padding: 10px 0; font: 400 12px/18px var(--font-ui); color: var(--c-text-muted); }',
      '.fx-none[hidden] { display: none; }',
      '.fx-foot { font: 400 11px/16px var(--font-ui); color: var(--c-text-muted); }'
    ].join('\n');
    document.head.appendChild(s);
  })();

  Dolly.registerDrawer({ id: DRAWER, title: 'FX', icon: ICON, side: 'left', columns: 2, modes: ['stage'] });

  /* ================================================================ PREVIEW
   * A small heat picture (180 x 177 points, stretched over the box): every point gets a heat from 0 to 1 and a palette
   * turns heat into colour, from the dark box over the edge colour to white. Shapes: flash (a ragged star), beam,
   * cloud, streaks, shards. All of them move slowly and steadily; nothing blinks. */
  var W = 180, H = 177;
  var ZOOM = 1.35;              /* the shapes are drawn this much smaller, with dark space around them as in Figma */
  var PALETTES = {
    fire: [[0, 13, 13, 13], [0.1, 34, 14, 8], [0.3, 140, 42, 8], [0.5, 238, 120, 18], [0.7, 255, 206, 84], [0.88, 255, 250, 232], [1, 255, 255, 255]],
    red: [[0, 13, 13, 13], [0.1, 34, 10, 12], [0.3, 130, 18, 26], [0.5, 226, 62, 58], [0.72, 255, 160, 140], [0.9, 255, 244, 240], [1, 255, 255, 255]],
    ice: [[0, 13, 13, 13], [0.1, 12, 22, 34], [0.3, 22, 74, 130], [0.5, 66, 156, 226], [0.72, 164, 224, 255], [0.9, 240, 252, 255], [1, 255, 255, 255]],
    storm: [[0, 13, 13, 13], [0.15, 20, 20, 36], [0.4, 50, 54, 106], [0.65, 112, 122, 200], [0.85, 190, 200, 248], [1, 240, 244, 255]],
    pale: [[0, 13, 13, 13], [0.15, 24, 26, 28], [0.45, 88, 96, 104], [0.75, 178, 188, 196], [1, 250, 252, 255]]
  };
  var LUT = {};
  function lut(name) {
    if (LUT[name]) return LUT[name];
    var st = PALETTES[name], out = new Uint8ClampedArray(256 * 3), j = 0;
    for (var i = 0; i < 256; i++) {
      var v = i / 255;
      while (j < st.length - 2 && v > st[j + 1][0]) j++;
      var f = (v - st[j][0]) / (st[j + 1][0] - st[j][0]);
      for (var c = 0; c < 3; c++) out[i * 3 + c] = st[j][c + 1] + (st[j + 1][c + 1] - st[j][c + 1]) * f;
    }
    return (LUT[name] = out);
  }
  /* smooth noise, 0..1, from a fixed table: the same picture on every visit */
  var GRID = 64, RND = new Float32Array(GRID * GRID), seed = 7;
  function rand() { seed = (seed * 16807) % 2147483647; return seed / 2147483647; }
  for (var ri = 0; ri < RND.length; ri++) RND[ri] = rand();
  function noise(x, y) {
    var xi = Math.floor(x), yi = Math.floor(y), fx = x - xi, fy = y - yi;
    fx = fx * fx * (3 - 2 * fx); fy = fy * fy * (3 - 2 * fy);
    var x0 = xi & 63, x1 = (xi + 1) & 63, y0 = (yi & 63) * GRID, y1 = ((yi + 1) & 63) * GRID;
    var a = RND[y0 + x0] + (RND[y0 + x1] - RND[y0 + x0]) * fx, b = RND[y1 + x0] + (RND[y1 + x1] - RND[y1 + x0]) * fx;
    return a + (b - a) * fy;
  }
  function clamp01(v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
  /* inside (s > 0) is white-hot, the edge runs through the palette, outside a faint glow */
  function edge(s, width, glow) { var v = 0.5 + s / width; return v > 0.16 ? clamp01(v) : Math.max(v, 0.16 * Math.exp(s * glow)); }

  /* the star of the Figma frame: [angle, length, half width at the root] */
  var RAYS = [[-86, 0.6, 0.1], [4, 0.67, 0.1], [187, 0.57, 0.09], [128, 0.43, 0.12], [46, 0.44, 0.12], [-38, 0.42, 0.11], [-140, 0.42, 0.12], [92, 0.4, 0.11]].map(function (r) {
    return [Math.cos(r[0] * Math.PI / 180), Math.sin(r[0] * Math.PI / 180), r[1], r[2]];
  });
  var SHARDS = [];
  for (var si = 0; si < 30; si++) SHARDS.push({ a: rand() * 6.283, v: 0.35 + rand() * 0.65, o: rand(), r: 1.6 + rand() * 2.4 });

  var SHAPES = {
    flash: function (x, y, t) {
      var breathe = 1 + 0.035 * Math.sin(t * 2.1), s = 0.265 * breathe - Math.sqrt(x * x + y * y);
      for (var i = 0; i < RAYS.length; i++) {
        var r = RAYS[i], along = x * r[0] + y * r[1], off = Math.abs(y * r[0] - x * r[1]), len = r[2] * (0.94 + 0.1 * noise(i * 7.3, t * 1.4));
        var d = along <= 0 ? -1 : along < len ? r[3] * (1 - along / len) - off : -Math.sqrt((along - len) * (along - len) + off * off);
        if (d > s) s = d;
      }
      s += (noise(x * 10 + 20, y * 10 + 20 - t * 0.9) - 0.5) * 0.04 + (noise(x * 26 + 40 + t * 0.8, y * 26 + 40) - 0.5) * 0.055;
      return edge(s + 0.012, 0.1, 18);
    },
    beam: function (x, y, t) {
      var w = 0.13 * Math.min(1, (x + 0.86) * 3.2, (0.9 - x) * 1.6);       /* below 0 past the two ends: it fades out there */
      var mid = (noise(x * 2.4 - t * 1.8 + 30, 3) - 0.5) * 0.12, s = w - Math.abs(y - mid);
      s += (noise(x * 7 - t * 5 + 60, y * 12 + 30) - 0.5) * 0.14 * clamp01(w * 9) + (noise(x * 22 - t * 8 + 60, y * 22 + 30) - 0.5) * 0.05 * clamp01(w * 30);
      return edge(s, 0.16, 10);
    },
    cloud: function (x, y, t) {
      var r = Math.sqrt(x * x * 0.8 + y * y * 1.15);
      var n = noise(x * 3 + 30 + t * 0.25, y * 3 + 30) * 0.6 + noise(x * 7 + 10 - t * 0.35, y * 7 + 12) * 0.28 + noise(x * 16 + 5, y * 16 + 9 - t * 0.5) * 0.12;
      var v = (0.66 - r) * 1.15 + (n - 0.5) * 1.25;
      return clamp01(v) * 0.92;
    },
    streaks: function (x, y, t) {
      var v = 0;
      for (var i = 0; i < 6; i++) {
        var y0 = -0.5 + i * 0.2 + 0.05 * Math.sin(i * 2.4), head = ((t * (0.42 + 0.09 * (i % 3)) + i * 0.37) % 1) * 3 - 1.2;
        var back = head - x;                             /* the streak runs to the right and thins out behind its head */
        if (back < -0.06 || back > 1.25 || Math.abs(y - y0) > 0.22) continue;
        var w = back < 0 ? 0.045 * (1 + back / 0.06) : 0.045 * (1 - back / 1.25);
        var s = w - Math.abs(y - y0 + (noise(x * 4 + i * 9, t + 4) - 0.5) * 0.05);
        s += (noise(x * 14 - t * 4 + 60, y * 18 + i) - 0.5) * 0.045;
        var e = edge(s, 0.09, 20) * (1 - clamp01(back / 1.25) * 0.65) * clamp01((back + 0.06) / 0.05);
        if (e > v) v = e;
      }
      return v;
    }
  };
  /* shards fly out from the middle and fade: small soft dots set into the picture one by one */
  function shards(heat, t) {
    var i, x, y;
    for (i = 0; i < heat.length; i++) heat[i] = 0;
    SHARDS.forEach(function (p) {
      var life = (t * 0.45 + p.o) % 1, out = 1 - (1 - life) * (1 - life), d = out * p.v * 78 / ZOOM, power = (1 - life) * Math.min(1, life * 12);
      var cx = W / 2 + Math.cos(p.a) * d, cy = H / 2 + Math.sin(p.a) * d + life * life * 15 / ZOOM, r = p.r * (1.2 - 0.5 * life), R = Math.ceil(r * 2.6);
      for (y = Math.max(0, Math.floor(cy - R)); y <= Math.min(H - 1, cy + R); y++) {
        for (x = Math.max(0, Math.floor(cx - R)); x <= Math.min(W - 1, cx + R); x++) {
          var dx = x - cx, dy = y - cy;
          heat[y * W + x] += 1.5 * power * Math.exp(-(dx * dx + dy * dy) / (r * r));
        }
      }
    });
  }

  Dolly.registerSection({
    id: 'fx.preview', drawer: DRAWER, column: 0, order: 0, title: 'Preview', info: null,
    render: function (body, ctx) {
      var canvas = h('canvas', { width: String(W), height: String(H) });
      var box = h('div', { 'class': 'fx-preview', role: 'img' }, [canvas]);
      body.appendChild(box);
      var g = canvas.getContext('2d'), img = g.createImageData(W, H), heat = new Float32Array(W * H);
      var M = Dolly.motion, time = 2, raf = 0, last = 0, shown = null;

      function draw() {
        var e = effect(S().selected) || EFFECTS[0], shape = SHAPES[e.look[0]], colours = lut(e.look[1]), px = img.data, i = 0, x, y;
        if (shape) {
          for (y = 0; y < H; y++) for (x = 0; x < W; x++) heat[i++] = shape((x - W / 2 + 0.5) / (H / 2) * ZOOM, (y - H / 2 + 0.5) / (H / 2) * ZOOM, time);
        } else shards(heat, time);
        for (i = 0; i < heat.length; i++) {
          var c = Math.round(clamp01(heat[i]) * 255) * 3, o = i * 4;
          px[o] = colours[c]; px[o + 1] = colours[c + 1]; px[o + 2] = colours[c + 2]; px[o + 3] = 255;
        }
        g.putImageData(img, 0, 0);
      }
      /* can it be seen? in an open drawer or as a floating panel, not hidden, not collapsed */
      function visible() {
        var l = Dolly.layout.locate(ctx.id);
        if (!l || l.hidden || ctx.isCollapsed() || document.hidden || !canvas.getClientRects().length) return false;
        return l.type === 'float' || Dolly.rail.isOpen(l.drawer);
      }
      function step(now) {
        raf = 0;
        if (M.reduced || !visible()) return;                       /* it stops here and starts again from watch() */
        if (now - last >= 32) {                                    /* about 30 pictures a second are enough */
          time += Math.min(0.1, (now - last) / 1000);
          last = now;
          draw();
        }
        raf = window.requestAnimationFrame(step);
      }
      function watch() {
        if (raf || M.reduced || !visible()) return;
        last = window.performance.now();
        raf = window.requestAnimationFrame(step);
      }
      function soon() { setTimeout(watch, 0); }                    /* after the engine has put everything in its place */
      function select() {
        var id = S().selected;
        if (id === shown) return;
        shown = id;
        box.setAttribute('aria-label', 'Preview of ' + (effect(id) || EFFECTS[0]).name);
        draw();
        soon();
      }
      store.subscribe(KEY, select);
      select();
      Dolly.rail.on(soon);
      Dolly.layout.on('change', soon);
      ctx.onMove(soon);
      if (Dolly.mode) Dolly.mode.on(soon);
      document.addEventListener('visibilitychange', soon);
      var mq = window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)');
      if (mq && mq.addEventListener) mq.addEventListener('change', soon);
      soon();
      Dolly.fx = { isRunning: function () { return !!raf; } };
    }
  });

  /* ================================================================ LIVE FX FILTER */
  var EYE = '<path stroke-width="1.17" d="M6 12C7.69 9.09 9.75 7.88 12 7.88C14.25 7.88 16.31 9.09 18 12C16.31 14.91 14.25 16.13 12 16.13C9.75 16.13 7.69 14.91 6 12Z"/>' +
    '<circle stroke-width="1.17" cx="12" cy="12" r="1.375"/><path class="fx-slash" stroke-width="1.17" d="M7.5 16.5L16.5 7.5"/>';
  var FIND = '<circle stroke-width="1.17" cx="7.16" cy="7.16" r="3.44"/><path stroke-width="1.17" d="M10.16 10.16L13.06 13.06"/>';

  Dolly.registerSection({
    id: 'fx.filter', drawer: DRAWER, column: 1, order: 1, title: 'Live FX filter', info: 'The effects that play right now. Hide the ones you do not want in the shot, or solo one.',
    render: function (body) {
      var input = h('input', { type: 'text', placeholder: 'Search effects, heroes, files', spellcheck: 'false', 'aria-label': 'Search effects, heroes, files' });
      input.value = S().search || '';
      input.addEventListener('input', function () { patch({ search: input.value }); });
      input.addEventListener('keydown', function (e) {
        if (e.key !== 'Escape') return;
        e.preventDefault(); e.stopPropagation();
        if (input.value) { input.value = ''; patch({ search: '' }); } else input.blur();
      });
      var search = h('label', { 'class': 'fx-search' }, [svg(16, 16, FIND), input]);
      var all = k.button({ label: 'Hide all', type: 'secondary', width: 74, onClick: toggleAll });
      all.classList.add('fx-all');
      var tabs = k.segmented({ options: TABS, value: S().tab, title: 'Category', onChange: function (v) { patch({ tab: v }); } });
      tabs.classList.add('fx-tabs');
      var reset = k.toolbarButton({ label: 'Reset', icon: 'reset', tone: 'quiet', onClick: function () { patch({ tab: 'All', search: '', hidden: [], solo: null }, 'Reset filter'); } });
      k.tooltip(reset, 'Shows every effect again and clears the search.', { delay: 500 });

      var none = h('div', { 'class': 'fx-none', text: '' });
      var list = h('div', { 'class': 'fx-list dk-well', role: 'listbox', 'aria-label': 'Effects' });
      var rows = EFFECTS.map(function (e) {
        var solo = h('button', { type: 'button', 'class': 'fx-solo', text: 'Solo', 'aria-label': 'Solo ' + e.name });
        var eye = h('button', { type: 'button', 'class': 'fx-eye' }, [svg(24, 24, EYE, 'fx-eye__icon')]);
        var el = h('div', { 'class': 'fx-row dk-lrow dk-lrow--two', role: 'option', tabindex: '-1', 'data-fx': e.id, 'aria-label': e.name }, [
          h('span', { 'class': 'fx-row__text' }, [h('span', { 'class': 'fx-row__name', text: e.name }), h('span', { 'class': 'fx-row__source', text: e.owner + ' \u00b7 ' + e.file })]),
          e.count > 1 ? h('span', { 'class': 'fx-row__count dk-tnum', text: 'x' + e.count }) : null, solo, eye
        ]);
        solo.addEventListener('click', function (ev) { ev.stopPropagation(); toggleSolo(e.id); });
        eye.addEventListener('click', function (ev) { ev.stopPropagation(); setHidden(e.id, !isHidden(S(), e.id)); });
        el.addEventListener('click', function () { patch({ selected: e.id }); });
        el.addEventListener('keydown', function (ev) {
          if (ev.target !== el) return;
          if (ev.key === 'Enter' || ev.key === ' ') { ev.preventDefault(); patch({ selected: e.id }); return; }
          var dir = ev.key === 'ArrowDown' ? 1 : ev.key === 'ArrowUp' ? -1 : 0;
          if (!dir) return;
          ev.preventDefault();
          var now = listed(S()), i = now.indexOf(e) + dir;
          if (!now[i]) return;
          patch({ selected: now[i].id });
          rows[EFFECTS.indexOf(now[i])].el.focus();
        });
        list.appendChild(el);
        return { e: e, el: el, solo: solo, eye: eye };
      });
      list.appendChild(none);

      body.appendChild(k.stack({ gap: 10 }, [
        k.row({ gap: 8 }, [search, all]),
        k.row({ gap: 10 }, [tabs, reset]),
        list,
        h('div', { 'class': 'fx-foot', text: 'Applies to the live view and to exports. Saved with the shot.' })
      ]));

      var page = null;
      function sync() {
        var s = S(), now = listed(s), n = s.hidden.length, focusable = null;
        tabs.setValue(s.tab);
        tabs.children[TABS.length - 1].textContent = n ? 'Hidden ' + n : 'Hidden';
        all.setLabel(n >= EFFECTS.length ? 'Show all' : 'Hide all');
        if (document.activeElement !== input && input.value !== s.search) input.value = s.search;
        rows.forEach(function (r) {
          var off = isHidden(s, r.e.id), here = now.indexOf(r.e) >= 0, sel = s.selected === r.e.id;
          r.el.hidden = !here;
          r.el.classList.toggle('is-selected', sel);
          r.el.classList.toggle('is-quiet', off || (!!s.solo && s.solo !== r.e.id));
          r.el.setAttribute('aria-selected', String(sel));
          r.el.classList.toggle('is-hidden', off);
          r.solo.classList.toggle('is-on', s.solo === r.e.id);
          r.solo.setAttribute('aria-pressed', String(s.solo === r.e.id));
          r.eye.classList.toggle('is-off', off);
          r.eye.setAttribute('aria-label', (off ? 'Show ' : 'Hide ') + r.e.name);
          r.eye.setAttribute('aria-pressed', String(!off));
          r.el.tabIndex = -1;
          if (here && (!focusable || sel)) focusable = r.el;
        });
        if (focusable) focusable.tabIndex = 0;                     /* Tab goes to one row, the arrow keys to the others */
        none.hidden = now.length > 0;
        none.textContent = s.search.trim() ? 'No effect matches this search.' : s.tab === 'Hidden' ? 'No effect is hidden.' : 'No effects here.';
        var key = s.tab + '|' + s.search;
        if (page !== null && page !== key) list.scrollTop = 0;     /* another page of the list starts at its top */
        page = key;
      }
      store.subscribe(KEY, sync);
      sync();
    }
  });
})();
