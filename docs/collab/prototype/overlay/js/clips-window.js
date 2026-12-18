/* Dolly overlay prototype - js/clips-window.js : the Browse clips window
 * Source [F] 839:22834 (Browse clips window, and its "+ Add to timeline" version), rebuilt in the kit. Opened by "Browse
 * clips" on the Rig drawer's Clips page.
 *
 * 900 x 580, centred at first. Title bar 46 ("Browse clips", "- Haze", info, close), a 1 px line, then three columns
 * split by 1 px lines: facets 196 (Scope, Category, Status), clips 336 (search 242 + count, rows 28), preview 288 (a
 * viewport 286 x 222 with the skeleton moving, name + status, owner, frames and length, matched bones, Time, Pause /
 * Loop / In place, Speed, Apply + "+ Chain", Freeze to pose + Close).
 * A click picks a clip and previews it; a double-click or Enter applies it (plays it on the character,
 * Dolly.rig.play). The picked row is filled, the clip playing on the character has a rim. The title bar moves the
 * window 1:1 (kept 40 px on screen); the corner grip resizes it (never under 900 x 580); Esc or the x closes it. It is
 * chrome (.dl-chrome): it fades with F8 and the placement fade.
 * Motion: opacity on the `fade` spring in and out; nothing scales or bounces.
 *
 * Dolly.clipsWindow.open({onAdd}) / close() / isOpen() / el() / pick(id) / apply(id) / state()
 * Opened from the timeline ("+ Add clip") with onAdd(id): the first button row is "+ Add to timeline" (primary) +
 * Apply, and + Add to timeline calls onAdd with the picked clip.
 */
(function () {
  'use strict';
  var Dolly = window.Dolly;
  var k = Dolly.kit, h = k.h, M = Dolly.motion;
  var W0 = 900, H0 = 580, MIN_W = 900, MIN_H = 580, KEEP = 40;
  var SHARED = 'All heroes and shared', DOT = '\u00a0 \u00b7 \u00a0';

  var CSS = [
    '.dl-clipwin.cw { padding: 0; border-radius: 8px; }',
    '.cw-bar { display: flex; flex: none; align-items: center; gap: 9px; height: 47px; padding: 0 17px 0 20px; border-bottom: 1px solid var(--c-card-border); box-sizing: border-box; cursor: default; touch-action: none; }',
    '.cw-bar .dk-info { margin-right: 3px; }',
    '.cw-title { color: var(--c-text); font-family: var(--font-title); font-size: 18px; line-height: 18px; font-weight: 600; font-synthesis: none; }',
    '.cw-hero { color: var(--c-text-label); font: 400 11px/18px var(--font-ui); }',
    '.cw-close { display: flex; align-items: center; justify-content: center; width: 24px; height: 24px; margin: 0; padding: 0; border: 0; border-radius: var(--r-control); background: transparent; color: var(--c-text-label); cursor: pointer; }',
    '@media (hover: hover) and (pointer: fine) { .cw-close:hover { background: var(--c-secondary); color: var(--c-text); } }',
    '.cw-close:focus-visible { outline: 1px solid var(--c-accent); }',
    '.cw-cols { display: flex; flex: 1 1 auto; min-height: 0; padding: 15px 20px 20px; }',
    '.cw-line { flex: none; width: 1px; margin: 0 9px 0 10px; background: var(--c-card-border); }',
    /* facets */
    '.cw-facets { display: flex; flex: none; flex-direction: column; gap: 16px; width: 196px; }',
    '.cw-facets .cw-title { margin-bottom: 8px; }',
    '.cw-facet { display: flex; align-items: center; gap: 6px; height: 24px; padding: 0 10px; border-radius: var(--r-control); color: var(--c-text-label); font: 400 12px/18px var(--font-ui); cursor: pointer; outline: none; }',
    '@media (hover: hover) and (pointer: fine) { .cw-facet:hover { color: var(--c-text); } }',
    '.cw-facet.is-selected { background: var(--c-row-selected); color: var(--c-text); }',
    '.cw-facet:focus-visible { box-shadow: inset 0 0 0 1px var(--c-accent); }',
    '.cw-facet--fav { margin-top: 4px; }',
    '.cw-facet svg { display: block; flex: none; fill: none; stroke: currentColor; stroke-width: 1.1; }',
    '.cw-n { margin-left: auto; color: var(--c-text-muted); font-size: 11px; }',
    /* clips */
    '.cw-clips { display: flex; flex: 1 1 336px; flex-direction: column; gap: 10px; min-width: 0; }',
    '.cw-top { display: flex; align-items: center; justify-content: space-between; gap: 10px; }',
    '.cw-top .dl-search { flex: 0 1 242px; background: var(--c-field-soft); border-color: transparent; font-weight: 500; }',
    '.cw-top .dl-search:focus { border-color: var(--c-accent); }',
    '.cw-top span { color: var(--c-text-label); font: 400 11px/18px var(--font-ui); }',
    '.cw-rows { flex: 1 1 auto; min-height: 0; padding: 8px 5px 8px 4px; overflow-x: hidden; overflow-y: auto; scrollbar-gutter: stable; background: var(--c-field-soft); border-radius: var(--r-control);',
    '  scrollbar-width: thin; scrollbar-color: var(--c-secondary) transparent; }',
    '.cw-rows .dl-note { padding: 5px 8px; }',
    '.cw-row { box-sizing: border-box; display: flex; align-items: center; gap: 6px; height: 28px; padding: 0 8px 0 2px; border-radius: var(--r-control); color: var(--c-text-label); font: 400 12px/18px var(--font-ui); cursor: pointer; outline: none; }',
    '@media (hover: hover) and (pointer: fine) { .cw-row:hover { background: color-mix(in srgb, var(--c-row-hover) 55%, transparent); color: var(--c-text); } }',
    '.cw-row.is-picked { background: var(--c-row-selected); color: var(--c-text); }',
    '.cw-row.is-playing { box-shadow: inset 0 0 0 1px rgba(255, 255, 255, .16); color: var(--c-text); }',
    '.cw-row:focus-visible { box-shadow: inset 0 0 0 1px var(--c-accent); }',
    '.cw-star { display: flex; flex: none; align-items: center; justify-content: center; width: 22px; height: 28px; margin: 0 -2px 0 0; padding: 0; border: 0; background: transparent; cursor: pointer; }',
    '.cw-star svg { display: block; fill: none; stroke: var(--c-text-label); stroke-width: 1; opacity: 0; }',
    '.cw-star.is-on svg { fill: var(--c-mark-gold); stroke: var(--c-mark-gold); opacity: 1; }',
    '.cw-star:focus-visible { outline: 1px solid var(--c-accent); outline-offset: -4px; border-radius: 6px; }',
    '.cw-star:focus-visible svg { opacity: 1; }',
    '@media (hover: hover) and (pointer: fine) { .cw-row:hover .cw-star svg { opacity: 1; } .cw-star:not(.is-on):hover svg { stroke: var(--c-text); } }',
    '.cw-row__name { min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }',
    '.cw-row__owner { margin: 1px auto 0 0; color: var(--c-text-muted); font-size: 11px; white-space: nowrap; }',
    '.cw-row__dur { flex: none; width: 37px; color: var(--c-text-muted); font-size: 11px; text-align: right; }',
    /* status badge: 16 high, text in its own colour, the same colour thin behind it */
    '.cw-badge { box-sizing: border-box; flex: none; height: 16px; padding: 0 5px; border: 1px solid; border-radius: 4px; font: 500 11px/14px var(--font-ui); }',
    '.cw-badge--ok { color: #8BCAA2; background: rgba(139, 202, 162, .11); border-color: rgba(139, 202, 162, .18); }',
    '.cw-badge--retarget { color: #9DB8FF; background: rgba(47, 92, 183, .24); border-color: rgba(61, 108, 201, .3); }',
    '.cw-badge--additive { color: #D9BD76; background: #332F22; border-color: rgba(217, 189, 118, .18); }',
    '.cw-badge--static { color: #A6A6A6; background: rgba(41, 41, 45, .55); border-color: rgba(41, 41, 45, .5); }',
    /* preview */
    '.cw-preview { display: flex; flex: none; flex-direction: column; width: 288px; }',
    '.cw-view { display: block; flex: none; width: 286px; height: 222px; margin-bottom: 14px; border-radius: var(--r-control); }',
    '.cw-name { display: flex; align-items: center; justify-content: space-between; height: 18px; color: var(--c-text); font: 500 12px/18px var(--font-ui); }',
    '.cw-meta { height: 16px; margin-top: 7px; color: var(--c-text-label); font: 400 11px/16px var(--font-ui); white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }',
    '.cw-meta + .cw-meta { margin-top: 6px; color: var(--c-text-muted); }',
    '.cw-preview > .dk-slider { margin-top: 22px; }',
    '.cw-time .dk-slider__value { color: var(--c-text-label); font-size: 11px; }',
    '.cw-play { display: flex; align-items: center; gap: 10px; margin-top: 11px; }',
    '.cw-play > :last-child { margin-left: 6px; }',
    '.cw-preview > .cw-speed { margin-top: 5px; }',
    '.cw-btns { display: flex; flex-direction: column; gap: 8px; margin-top: auto; }',
    '.cw-btns > div { display: flex; gap: 8px; }',
    '.cw-btns .dk-btn--fill { flex: 1 1 0; width: auto; }'
  ].join('\n');
  if (!document.getElementById('dr-clips')) document.head.appendChild(h('style', { id: 'dr-clips', text: CSS }));

  var el = null, fadeS = null, open = false, st = null, onAdd = null, untrack = null;   /* untrack: ends a move or resize of the window */
  var ui = null;                                                                        /* the parts that change: { facets(), rows(), marks(), preview(), time() } */

  function clips() { return Dolly.rig ? Dolly.rig.CLIPS : []; }
  function rig() { return Dolly.rig ? Dolly.rig.state().clips : { favorites: [], playing: null, all: false }; }
  function heroName() {
    var sel = Dolly.scene && Dolly.scene.selected();
    if (!sel || sel.kind !== 'character') sel = (Dolly.scene ? Dolly.scene.items() : []).filter(function (o) { return o.kind === 'character'; })[0];
    return sel ? sel.name : 'No character';
  }
  function find(id) { var all = clips(); for (var i = 0; i < all.length; i++) if (all[i].id === id) return all[i]; return null; }
  function fmt(v) { return (Math.round(v * 100) / 100).toFixed(2); }
  function inScope(c, scope) { return scope === 'This hero' ? !c.owner : scope === 'Favorites' ? rig().favorites.indexOf(c.id) >= 0 : true; }
  function shown() {
    var q = st.search.trim().toLowerCase();
    return clips().filter(function (c) {
      return inScope(c, st.scope) && (st.category === 'All' || c.category === st.category) && (st.status === 'All' || c.status === st.status) && (!q || c.name.toLowerCase().indexOf(q) >= 0);
    });
  }
  function count(key, v) {
    return clips().filter(function (c) { return key === 'scope' ? inScope(c, v) : inScope(c, st.scope) && (v === 'All' || c[key] === v); }).length;
  }
  function badge(status) { return h('span', { 'class': 'cw-badge cw-badge--' + status.toLowerCase(), text: status }); }
  function star(size) { return '<svg width="' + size + '" height="' + size + '" viewBox="0 0 13 13"><path d="M6.5 .8 8.2 4.4 12.1 4.8 9.2 7.4 10 11.3 6.5 9.3 3 11.3 3.8 7.4 .9 4.8 4.8 4.4z"/></svg>'; }
  function onKeys(node, fn) { node.addEventListener('keydown', function (e) { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); fn(); } }); }

  /* ---- the moving skeleton: a few joints in metres, seen from 4 m, on a floor of half-metre squares.
   * draw(clip, u, inPlace): u = 0..1 through the clip. Its right side is gold, its left side blue, as in the app. */
  function figure() {
    var NS = 'http://www.w3.org/2000/svg';
    function s(tag, at, kids) { var n = document.createElementNS(NS, tag); Object.keys(at).forEach(function (a) { n.setAttribute(a, at[a]); }); (kids || []).forEach(function (c) { n.appendChild(c); }); return n; }
    function P(p) { var q = 424 / (4 + p[2]); return [143 + p[0] * q, 90 + (1 - p[1]) * q]; }
    function line(points) { return points.map(function (p, i) { var q = P(p); return (i ? 'L' : 'M') + q[0].toFixed(1) + ' ' + q[1].toFixed(1); }).join(''); }
    function rings(points) { return points.map(function (p) { var q = P(p); return 'M' + (q[0] - 2.7).toFixed(1) + ' ' + q[1].toFixed(1) + 'a2.7 2.7 0 1 0 5.4 0a2.7 2.7 0 1 0-5.4 0'; }).join(''); }
    var grid = ['', ''], c = Math.cos(0.5), sn = Math.sin(0.5), R = 2.4;
    for (var i = -5; i <= 5; i++) {
      var o = i * 0.48;
      grid[i % 5 ? 0 : 1] += line([[o * c - R * sn, 0, o * sn + R * c], [o * c + R * sn, 0, o * sn - R * c]]) + line([[R * c - o * sn, 0, R * sn + o * c], [-R * c - o * sn, 0, -R * sn + o * c]]);
    }
    function limbPaths(color) { return [s('path', { fill: 'none', stroke: color, 'stroke-width': 2.6, 'stroke-linecap': 'round', 'stroke-linejoin': 'round' }), s('path', { fill: '#0C1018', stroke: color, 'stroke-width': 1.6 })]; }
    var gold = limbPaths('#B2995D'), blue = limbPaths('#6AA1FE'), white = limbPaths('#D8D9DD');
    var head = s('circle', { r: 10.5, fill: 'none', stroke: '#D8D9DD', 'stroke-width': 2 }), shadow = s('ellipse', { rx: 34, ry: 9, fill: '#000', opacity: 0.45 });
    var svg = s('svg', { 'class': 'cw-view', viewBox: '0 0 286 222', 'aria-hidden': 'true' }, [
      s('defs', {}, [
        s('linearGradient', { id: 'cw-sky', x1: 0, y1: 0, x2: 0, y2: 1 }, [s('stop', { offset: 0, 'stop-color': '#111827' }), s('stop', { offset: 1, 'stop-color': '#070809' })]),
        s('linearGradient', { id: 'cw-fade', gradientUnits: 'userSpaceOnUse', x1: 0, y1: 138, x2: 0, y2: 200 }, [s('stop', { offset: 0, 'stop-color': '#fff', 'stop-opacity': 0 }), s('stop', { offset: 1, 'stop-color': '#fff' })]),
        s('mask', { id: 'cw-far', maskUnits: 'userSpaceOnUse', x: 0, y: 0, width: 286, height: 222 }, [s('rect', { width: 286, height: 222, fill: 'url(#cw-fade)' })])]),
      s('rect', { width: 286, height: 222, fill: 'url(#cw-sky)' }),
      s('g', { mask: 'url(#cw-far)', fill: 'none' }, [s('path', { d: grid[0], stroke: '#252B36' }), s('path', { d: grid[1], stroke: '#454D5C' })]),
      shadow
    ].concat(white.slice(0, 1), gold, blue, white.slice(1), [head]));

    /* one segment from `from`: len long, hanging down, `out` radians to its side, `fwd` radians to the front */
    function seg(from, side, len, out, fwd) { return [from[0] + side * len * Math.sin(out), from[1] - len * Math.cos(out) * Math.cos(fwd), from[2] - len * Math.cos(out) * Math.sin(fwd)]; }
    function bump(u, at, width) { var d = (u - at) / width; return Math.exp(-d * d); }
    svg.draw = function (clip, u, inPlace) {
      var w = Math.PI * 2 * u, wave = Math.sin(w), kind = clip.status === 'STATIC' ? 'static' : clip.category;
      /* [out, forward] of the upper arm, how far the elbow bends [out, forward]; the same for a leg: thigh, knee */
      var R1 = { arm: [0.28, 0.05], bend: [0.02, 0.18], leg: [0.02, 0], knee: 0.05 }, L1 = { arm: [0.28, 0.05], bend: [-0.1, 0.18], leg: [0.02, 0.06], knee: 0.12 };
      var y = 0, lean = 0, side = 0, z = 0;
      if (kind === 'Move') {
        var a = 0.75 * wave;
        R1 = { arm: [0.16, a], bend: [0, 1.1], leg: [0.02, -a], knee: 0.35 + 0.85 * Math.max(0, Math.cos(w)) };
        L1 = { arm: [0.16, -a], bend: [0, 1.1], leg: [0.02, a], knee: 0.35 + 0.85 * Math.max(0, -Math.cos(w)) };
        y = -0.05 + 0.04 * Math.cos(2 * w); lean = 0.18;
        if (!inPlace) z = 0.8 - 1.6 * u;
      } else if (kind === 'Melee') {
        var hit = bump(u, 0.45, 0.16), up = bump(u, 0.22, 0.14);
        R1.arm = [0.28 + 0.9 * up - 0.2 * hit, 0.1 + 1.45 * hit]; R1.bend = [-0.5 * up, 1.2 * up + 0.1]; side = 0.1 * up - 0.12 * hit; lean = 0.2 * hit;
        L1.leg = [0.06, 0.35 * hit]; L1.knee = 0.12 + 0.4 * hit; y = -0.04 * hit;
        if (!inPlace) z = -0.35 * u;
      } else if (kind === 'Combat') {
        var kick = bump(u, 0.2, 0.1);
        R1.arm = [0.1, 1.15 + 0.2 * kick]; R1.bend = [-0.12, 0.35]; L1.arm = [0.02, 0.95 + 0.2 * kick]; L1.bend = [-0.55, 0.55 + 0.4 * Math.max(0, wave)]; lean = 0.08 - 0.08 * kick;
      } else if (kind === 'Ability') {
        var lift = bump(u, 0.5, 0.28);
        R1.arm = [0.35 + 1.0 * lift, 0.2 + 0.5 * lift]; L1.arm = [0.35 + 1.0 * lift, 0.2 + 0.5 * lift]; R1.bend = [0.4 * lift, 0.3]; L1.bend = [0.4 * lift, 0.3]; y = -0.06 * (1 - lift) + 0.02 * lift; R1.knee = L1.knee = 0.3 * (1 - lift);
      } else if (kind === 'Hideout / UI') {
        R1.arm = [1.9, 0.1]; R1.bend = [0.75 + 0.35 * Math.sin(2 * w), 0.1]; side = -0.04;
      } else if (kind === 'static') {
        R1.arm = [2.5, 0.1]; R1.bend = [0.15, 0.1]; L1.arm = [0.75, 0]; L1.bend = [-1.5, 0.2];
      } else if (kind === 'Other') {
        var fall = Math.min(1, u * 1.4); fall = fall * fall;
        y = -0.62 * fall; lean = -1.1 * fall; R1.arm = [0.28 + 0.8 * fall, 0.3]; L1.arm = [0.28 + 0.7 * fall, 0.2]; R1.leg = [0.06, 1.15 * fall]; L1.leg = [0.06, 0.95 * fall]; R1.knee = 2.0 * fall; L1.knee = 1.7 * fall;
      } else {
        y = -0.012 + 0.012 * wave; R1.arm[0] += 0.03 * wave; L1.arm[0] += 0.03 * wave; side = 0.015 * wave;
      }
      var pelvis = [0, 0.95 + y, z];
      function spine(d) { return [pelvis[0] + side * d * 1.6, pelvis[1] + d * Math.cos(lean), pelvis[2] - d * Math.sin(lean)]; }
      var back = [0, 0.12, 0.24, 0.35, 0.46, 0.56, 0.67].map(spine), chest = back[4], skull = P(spine(0.77));
      function arm(sd, j) {
        var collar = [chest[0] + sd * 0.07, chest[1] + 0.045, chest[2]], shoulder = [chest[0] + sd * 0.165, chest[1] + 0.02, chest[2]];
        var elbow = seg(shoulder, sd, 0.25, j.arm[0], j.arm[1]);
        return [chest, collar, shoulder, elbow, seg(elbow, sd, 0.3, j.arm[0] + j.bend[0], j.arm[1] + j.bend[1])];
      }
      function leg(sd, j) {
        var hip = [pelvis[0] + sd * 0.09, pelvis[1] - 0.02, pelvis[2]], knee = seg(hip, sd, 0.42, j.leg[0], j.leg[1]), ankle = seg(knee, sd, 0.41, j.leg[0], j.leg[1] - j.knee);
        return [pelvis, hip, knee, ankle, [ankle[0] - sd * 0.02, Math.max(0, ankle[1] - 0.07), ankle[2] - 0.13]];
      }
      var sides = [[gold, arm(-1, R1), leg(-1, R1)], [blue, arm(1, L1), leg(1, L1)]];
      sides.forEach(function (x) {
        x[0][0].setAttribute('d', line(x[1]) + line(x[2]));
        x[0][1].setAttribute('d', rings(x[1].slice(1).concat(x[2].slice(1))));
      });
      white[0].setAttribute('d', line(back));
      white[1].setAttribute('d', rings(back));
      head.setAttribute('cx', skull[0].toFixed(1)); head.setAttribute('cy', skull[1].toFixed(1));
      var ground = P([0, 0, z]);
      shadow.setAttribute('cx', ground[0].toFixed(1)); shadow.setAttribute('cy', ground[1].toFixed(1));
    };
    return svg;
  }

  /* ---- the preview's clock */
  var raf = 0, last = 0, hold = false;
  function moving() { var c = find(st.picked); return open && !st.paused && !!c && c.duration > 0; }
  function tick(now) {
    raf = 0;
    if (!moving()) return;
    var c = find(st.picked), dt = Math.max(0, Math.min(0.1, (now - last) / 1000));
    last = now;
    if (!hold) {
      st.time += dt * st.speed;
      if (st.time >= c.duration) {
        if (st.loop) st.time = st.time % c.duration;
        else { st.time = c.duration; st.paused = true; }
      }
      ui.time(true);
      if (st.paused) { ui.play(); return; }
    }
    raf = requestAnimationFrame(tick);
  }
  function run() { if (moving() && !raf) { last = performance.now(); raf = requestAnimationFrame(tick); } }

  function paintFade(x) { if (el) { el.style.opacity = x < 0.999 ? String(Math.round(x * 1000) / 1000) : ''; } }
  function onRestFade() { if (!open && el && fadeS.x < 0.01) el.hidden = true; }

  function build() {
    var stage = Dolly.chrome && Dolly.chrome.stage ? Dolly.chrome.stage() : document.body;
    /* the chrome fade paints the wrapper's opacity; the window's own fade is on the window */
    var wrap = h('div', { 'class': 'dl-clipwin-layer dl-chrome' });
    el = h('div', { 'class': 'dl-clipwin cw', role: 'dialog', 'aria-label': 'Browse clips' });
    wrap.appendChild(el);
    stage.appendChild(wrap);
    fadeS = M.spring({ token: 'fade', value: 0, kind: 'opacity', min: 0, max: 1, render: paintFade, onRest: onRestFade });
    window.addEventListener('keydown', function (e) {
      if (!open || e.key !== 'Escape' || e.defaultPrevented || k.isMenuOpen()) return;
      e.preventDefault(); e.stopPropagation();
      api.close();
    }, true);
    /* a star or a clip that starts or stops on the character shows here too */
    var sig = null;
    Dolly.store.subscribe('rig', function () {
      if (!open) return;
      var now = JSON.stringify([rig().favorites, rig().playing]);
      if (now === sig) return;
      sig = now;
      ui.facets(); ui.rows();
    });
  }
  function place(x, y, w, hh) {
    var VW = window.innerWidth, VH = window.innerHeight;
    st.w = Math.max(MIN_W, w); st.h = Math.max(MIN_H, hh);
    st.x = Math.round(Math.min(VW - KEEP, Math.max(KEEP - st.w, x)));
    st.y = Math.round(Math.min(VH - KEEP, Math.max(0, y)));
    el.style.left = st.x + 'px'; el.style.top = st.y + 'px'; el.style.width = st.w + 'px'; el.style.height = st.h + 'px';
  }
  /* press and carry: move(dx, dy) runs while the pointer is down */
  function carry(node, start, skip) {
    node.addEventListener('pointerdown', function (e) {
      if (e.button !== 0 || (skip && e.target.closest(skip))) return;
      e.preventDefault();
      var x0 = e.clientX, y0 = e.clientY, move = start();
      untrack = k.trackPointer(function (ev) { move(ev.clientX - x0, ev.clientY - y0); }, function () { untrack = null; });
    });
  }
  function empty(node) { while (node.firstChild) node.removeChild(node.firstChild); }

  function render() {
    empty(el);
    var close = h('button', { type: 'button', 'class': 'cw-close', 'aria-label': 'Close' }, k.icon('close', { size: 16 }));
    close.addEventListener('click', function () { api.close(); });
    var bar = h('div', { 'class': 'cw-bar' }, [h('span', { 'class': 'cw-title', text: 'Browse clips' }), h('span', { 'class': 'cw-hero', text: '\u00b7\u00a0 ' + heroName() }),
      k.spring(), k.infoIcon('Pick a clip to preview it. Double-click or Enter applies it to the character.'), close]);
    carry(bar, function () { var x = st.x, y = st.y; return function (dx, dy) { place(x + dx, y + dy, st.w, st.h); }; }, 'button, .dk-info');
    var grip = h('span', { 'class': 'dl-clipwin__grip', 'aria-hidden': 'true' });
    carry(grip, function () { var w = st.w, hh = st.h; return function (dx, dy) { place(st.x, st.y, w + dx, hh + dy); }; });

    /* ---- facets */
    var facets = h('div', { 'class': 'cw-facets' });
    function facet(title, key, values) {
      return h('div', { role: 'listbox', 'aria-label': title }, [h('div', { 'class': 'cw-title', text: title })].concat(values.map(function (v) {
        var on = st[key] === v, fav = v === 'Favorites';
        var r = h('div', { 'class': 'cw-facet' + (fav ? ' cw-facet--fav' : '') + (on ? ' is-selected' : ''), role: 'option', tabindex: '0', 'aria-selected': String(on) }, [
          key === 'status' && v !== 'All' ? badge(v) : h('span', { text: v }), h('span', { 'class': 'cw-n dk-tnum', text: String(count(key, v)) })]);
        if (fav) r.insertAdjacentHTML('afterbegin', star(11));
        function choose() { st[key] = v; ui.facets(); ui.rows(); }
        r.addEventListener('click', choose);
        onKeys(r, function () { var i = Array.prototype.indexOf.call(facets.querySelectorAll('.cw-facet'), r); choose(); facets.querySelectorAll('.cw-facet')[i].focus(); });
        return r;
      })));
    }

    /* ---- clips */
    var search = h('input', { type: 'text', 'class': 'dl-search', spellcheck: 'false', 'aria-label': 'Search clips' });
    search.value = st.search;
    search.addEventListener('input', function () { st.search = search.value; ui.rows(); });
    var total = h('span', { 'class': 'dk-tnum' });
    var rows = h('div', { 'class': 'cw-rows', role: 'listbox', 'aria-label': 'Clips' }), where = null;
    function row(c) {
      var fav = rig().favorites.indexOf(c.id) >= 0;
      var s = h('button', { type: 'button', 'class': 'cw-star' + (fav ? ' is-on' : ''), 'aria-label': (fav ? 'Remove ' : 'Add ') + c.name + (fav ? ' from' : ' to') + ' favorites', 'aria-pressed': String(fav) });
      s.innerHTML = star(12);
      ['keydown', 'dblclick'].forEach(function (type) { s.addEventListener(type, function (e) { e.stopPropagation(); }); });
      s.addEventListener('click', function (e) { e.stopPropagation(); Dolly.rig.favorite(c.id); });
      var r = h('div', { 'class': 'cw-row', role: 'option', tabindex: '0', 'data-clip': c.id }, [s, h('span', { 'class': 'cw-row__name', text: c.name }),
        h('span', { 'class': 'cw-row__owner', text: c.owner || '' }), badge(c.status), h('span', { 'class': 'cw-row__dur dk-tnum', text: fmt(c.duration) + ' s' })]);
      r.addEventListener('click', function () { api.pick(c.id); });
      r.addEventListener('dblclick', function () { api.apply(c.id); });
      r.addEventListener('keydown', function (e) { if (e.key === 'Enter') { e.preventDefault(); api.apply(c.id); } else if (e.key === ' ') { e.preventDefault(); api.pick(c.id); } });
      return r;
    }

    /* ---- preview */
    var view = figure(), name = h('span'), status = h('span'), meta = h('div', { 'class': 'cw-meta' }), bones = h('div', { 'class': 'cw-meta' });
    function picked() { return find(st.picked); }
    var time = k.slider({ label: 'Time', min: 0, max: 1, value: 0, labelWidth: 50, trackWidth: 136,
      format: function (v) { var c = picked(); return fmt(c && c.duration ? v : 0) + ' / ' + fmt(c ? c.duration : 0) + ' s'; },
      onChange: function (v, phase) { hold = phase === 'drag'; st.time = v; ui.time(); } });
    time.classList.add('cw-time');
    var pause = k.button({ label: 'Pause', type: 'secondary', width: 72, onClick: function () {
      var c = picked();
      if (st.paused && st.time >= c.duration) st.time = 0;                        /* Play at the end starts over */
      st.paused = !st.paused;
      ui.play(); ui.time(); run();
    } });
    var loop = k.checkbox({ label: 'Loop', checked: st.loop, onChange: function (on) { st.loop = on; } });
    var inPlace = k.checkbox({ label: 'In place', checked: st.inPlace, onChange: function (on) { st.inPlace = on; ui.time(); } });
    var speed = k.slider({ label: 'Speed', min: 0.1, max: 3, map: 'log', value: st.speed, default: 1, format: '%.2fx', labelWidth: 50, trackWidth: 184, onChange: function (v) { st.speed = v; } });
    speed.classList.add('cw-speed');
    var apply = k.button({ label: 'Apply', type: onAdd ? 'secondary' : 'primary', fill: true, onClick: function () { api.apply(st.picked); } });
    var first = onAdd ? k.button({ label: '+ Add to timeline', type: 'primary', fill: true, onClick: function () { if (onAdd) onAdd(st.picked); } }) : apply;
    var second = onAdd ? apply : k.button({ label: '+ Chain', type: 'secondary', fill: true, onClick: function () { Dolly.rig.chain(st.picked, st); } });
    var freeze = k.button({ label: 'Freeze to pose', type: 'secondary', fill: true, onClick: function () { Dolly.rig.freeze(st.picked, st.time); } });
    var closeB = k.button({ label: 'Close', type: 'secondary', width: 66, onClick: function () { api.close(); } });

    ui = {
      facets: function () {
        empty(facets);
        facets.appendChild(facet('Scope', 'scope', ['This hero', SHARED, 'Favorites']));
        facets.appendChild(facet('Category', 'category', ['All', 'Idle', 'Move', 'Combat', 'Melee', 'Ability', 'Hideout / UI', 'Other']));
        facets.appendChild(facet('Status', 'status', ['All', 'OK', 'RETARGET', 'ADDITIVE', 'STATIC']));
      },
      rows: function () {
        var list = shown(), n = clips().filter(function (c) { return inScope(c, st.scope); }).length;
        var at = [st.scope, st.category, st.status, st.search].join('|'), top = at === where ? rows.scrollTop : 0;
        where = at;
        search.placeholder = 'Search ' + n + ' clip' + (n === 1 ? '' : 's');
        total.textContent = list.length + ' clip' + (list.length === 1 ? '' : 's');
        empty(rows);
        list.forEach(function (c) { rows.appendChild(row(c)); });
        if (!list.length) rows.appendChild(h('div', { 'class': 'dl-note', text: 'No clips match.' }));
        rows.scrollTop = top;
        ui.marks();
      },
      marks: function () {
        var on = rig().playing;
        Array.prototype.forEach.call(rows.querySelectorAll('.cw-row'), function (r) {
          var id = r.getAttribute('data-clip');
          r.classList.toggle('is-picked', id === st.picked);
          r.classList.toggle('is-playing', id === on);
          r.setAttribute('aria-selected', String(id === st.picked));
        });
      },
      preview: function () {
        var c = picked();
        if (!c) return;
        name.textContent = c.name;
        empty(status); status.appendChild(badge(c.status));
        meta.textContent = [c.owner || heroName(), (Math.round(c.duration * 30) + 1) + ' frames', fmt(c.duration) + ' s'].concat(c.badges.indexOf('LOOP') >= 0 ? ['Loop'] : []).join(DOT);
        bones.textContent = c.status === 'RETARGET' ? '21 / 24 bones' + DOT + 'retargeted by name' : '24 / 24 bones';
        time.setRange(0, Math.max(c.duration, 0.01));
        time.setDisabled(!c.duration); pause.setDisabled(!c.duration);
        ui.play(); ui.time();
      },
      play: function () { pause.setLabel(st.paused ? 'Play' : 'Pause'); },
      /* running: the clock moves the thumb itself, no glide on top of it */
      time: function (running) {
        var c = picked(), dragged = time.classList.contains('is-dragging');
        if (running && !dragged) time.classList.add('is-dragging');
        if (!dragged) time.setValue(st.time);
        if (running && !dragged) time.classList.remove('is-dragging');
        view.draw(c, c.duration ? st.time / c.duration : 0, st.inPlace);
      }
    };
    el.appendChild(bar);
    el.appendChild(h('div', { 'class': 'cw-cols' }, [facets, h('span', { 'class': 'cw-line' }),
      h('div', { 'class': 'cw-clips' }, [h('div', { 'class': 'cw-top' }, [search, total]), rows]), h('span', { 'class': 'cw-line' }),
      h('div', { 'class': 'cw-preview' }, [view, h('div', { 'class': 'cw-name' }, [name, status]), meta, bones, time, h('div', { 'class': 'cw-play' }, [pause, loop, inPlace]), speed,
        h('div', { 'class': 'cw-btns' }, [h('div', null, [first, second]), h('div', null, [freeze, closeB])])])]));
    el.appendChild(grip);
    ui.facets(); ui.rows(); ui.preview();
  }

  var api = Dolly.clipsWindow = {
    open: function (opts) {
      onAdd = opts && typeof opts.onAdd === 'function' ? opts.onAdd : null;
      if (!el) build();
      if (!st) st = { search: '', picked: null, time: 0, loop: true, inPlace: true, speed: 1 };
      var was = open, playing = find(rig().playing);
      if (!was) {
        /* it opens on what the drawer shows: the same scope, and the clip that plays there */
        st.scope = rig().all || (playing && playing.owner) ? SHARED : 'This hero';
        st.category = 'All'; st.status = 'All'; st.search = ''; st.paused = false; st.time = 0;
        if (playing) st.picked = playing.id;
        else if (!find(st.picked) || !inScope(find(st.picked), st.scope)) st.picked = shown()[0] ? shown()[0].id : null;
      }
      open = true;
      el.hidden = false;
      render();
      if (!was) {
        if (st.w === undefined) place(Math.round((window.innerWidth - W0) / 2), Math.round((window.innerHeight - H0) / 2), W0, H0);
        else place(st.x, st.y, st.w, st.h);
        if (M.instant || M.reduced) fadeS.jump(1); else fadeS.set(1, { token: 'fade' });
        paintFade(fadeS.x);
      }
      run();
      return el;
    },
    close: function () {
      if (!open) return false;
      open = false;
      if (untrack) { untrack(); untrack = null; }         /* Esc during a move: the window no longer follows the hand */
      if (M.instant || M.reduced) { fadeS.jump(0); paintFade(0); el.hidden = true; }
      else fadeS.set(0, { token: 'fade' });
      return true;
    },
    isOpen: function () { return open; },
    el: function () { return el; },
    state: function () { return st; },
    pick: function (id) { if (!find(id) || id === st.picked) return; st.picked = id; st.time = 0; st.paused = false; ui.marks(); ui.preview(); run(); },
    apply: function (id) { if (!find(id)) return; api.pick(id); Dolly.rig.play(id, { speed: st.speed, loop: st.loop, inPlace: st.inPlace }); }
  };
})();
