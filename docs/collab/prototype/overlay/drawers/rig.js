/* Dolly overlay prototype - drawers/rig.js
 * The Rig drawer (Stage layout, left edge), from the Rig rows [F] 839:1033; behaviour [C] dolly_rail_drawers.cpp.
 *
 * Kara 12-18: the Figma Rig ([F] 849:3767, 853:4192, 849:4647). Section rig.rig: the character's name ("Rig" with none) with
 * Idle | Bind and Reset in its title row, then the underlined tabs Pose | Clips | Cloth and the page (Pose: its sections;
 * Show bones is the last row of Selected bone, Kara 12-18 "at the bottom").
 * The Pose groups are sections of their own (drag, reorder, pop out, move to another drawer): Quick pose, Limb IK, Hands,
 * Face, Extras, Appearance (only a hero with parts to swap: Bebop), Selected bone (open at start); a summary ("3 posed")
 * and a reset icon sit in their title rows. Docked in the Rig drawer they show only on the Pose page.
 * Clips: search, filter, All heroes and shared, Browse clips (Dolly.clipsWindow, js/clips-window.js), the list (a click
 * plays), and the playing clip's controls. Cloth: simulate, freeze, Motion sliders.
 * Opening the Rig drawer turns Show bones on (app rule).
 *
 * Store 'rig' { base, page, section, quickOpen, showBones, frozen, quick{}, hands{}, face{}, extras{}, bone{}, ik{},
 * appearance{}, clips{}, cloth{} }; the character is the scene's character (Dolly.scene).
 * The time of a running clip is not in the store (60 changes a second): Dolly.rig.time(). clips.time is where the clip
 * was last started, scrubbed or paused.
 * Dolly.rig.CLIPS is the demo clip table (shared with the Browse clips window); Dolly.rig.BONES the bone lists per
 * region. Dolly.rig.play(id, opts) / freeze(id, time) / chain(id, opts) / favorite(id) are what the window uses too; + Chain also
 * sends the store event 'rig-chain' { id, name, duration, speed, loop, inPlace }.
 */
(function () {
  'use strict';
  var Dolly = window.Dolly;
  var k = Dolly.kit, h = k.h, store = Dolly.store;
  var KEY = 'rig';
  var LW = 86, TW = 230;          /* label and track of a slider: 44 px are left for "-16.0" and "100%" */
  var DEG = '%.0f\u00b0', PCT = '%.0f%';

  var CSS = [
    '.rig [hidden] { display: none; }',
    '.rig-page { margin-top: 15px; }',
    '.rig-page:empty { display: none; }',
    '.rig-eq .dk-seg__item.is-selected, .rig-eq .dk-seg__item.is-selected:is(:hover, .is-hover) { padding: 0; }',
    '.rig-title { color: var(--c-text); font-family: var(--font-title); font-size: 18px; line-height: 18px; font-weight: 600; font-synthesis: none; }',
    /* a title row's reset keeps its place while there is nothing to take back */
    '.rig-reset.is-off { display: none; }',                       /* Kara 12-18 "text too": a summary with nothing to reset sits by Collapse */
    '.dl-aside .dk-ibtn, .rig-motion__title .dk-ibtn { margin: -5px 0; }',
    /* Cloth: Motion under a line, 20 / 20 */
    '.rig-motion { margin-top: 20px; padding-top: 20px; border-top: 1px solid var(--c-divider); }',
    '.rig .dk-field > .dk-label { flex: none; }',
    '.rig-sub { font: 400 11px/18px var(--font-ui); color: var(--c-text-muted); }',
    /* a limb that is driven has a dot in its corner */
    '.rig-limbs .dk-seg__item { position: relative; }',
    '.rig-limbs .dk-seg__item::after { content: ""; position: absolute; top: 4px; right: 5px; width: 5px; height: 5px; border-radius: 50%; background: var(--c-text-label); opacity: 0; transition: opacity var(--t-hover-out) var(--ease-soft); }',
    '.rig-limbs .dk-seg__item.is-driven::after { opacity: 1; }',
    '.rig-xyz { display: flex; gap: 8px; }',
    '.rig-xyz > div { display: flex; flex: 1 1 0; align-items: center; gap: 8px; min-width: 0; color: var(--c-text-label); font: 400 12px/18px var(--font-ui); }',
    '.rig-xyz > div > span { width: 12px; flex: none; }',
    '.rig-xyz .dk-num { flex: 1 1 0; min-width: 0; width: auto; }',
    /* Clips */
    '.rig-clips .dl-search { font-weight: 500; }',
    /* Dec 18: the kit's well and rows (.dk-lrow, 34 each); 230 high, so the seventh row is cut and says it scrolls */
    '.rig-list { height: 230px; }',
    '.rig-list .dl-note { padding: 5px 8px; }',
    '.rig-clip { font: 400 12px/18px var(--font-ui); }',
    '.rig-clip.is-playing { background: var(--c-list-selected); color: var(--c-text); }',
    '.rig-star { position: relative; display: flex; flex: none; align-items: center; justify-content: center; width: 12px; height: 18px; margin: 0; padding: 0; border: 0; background: transparent; cursor: pointer; }',
    '.rig-star::before { content: ""; position: absolute; left: -6px; right: -4px; top: -8px; bottom: -8px; }',
    '.rig-star svg { display: block; fill: none; stroke: var(--c-text-label); stroke-width: 1; opacity: 0; }',
    '.rig-star.is-on svg { fill: var(--c-mark-gold); stroke: var(--c-mark-gold); opacity: 1; }',
    '.rig-star:focus-visible { outline: 1px solid var(--c-accent); outline-offset: -4px; border-radius: 6px; }',
    '.rig-star:focus-visible svg { opacity: 1; }',
    '@media (hover: hover) and (pointer: fine) { .rig-clip:hover .rig-star svg { opacity: 1; } .rig-star:not(.is-on):hover svg { stroke: var(--c-text); } }',
    '.rig-clip__name { min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }',
    '.rig-clip__owner { margin: 1px auto 0 2px; color: var(--c-text-muted); font-size: 11px; white-space: nowrap; }',
    '.rig-badge { box-sizing: border-box; flex: none; height: 14px; padding: 0 4px; border: 1px solid var(--c-field-border); border-radius: 3px; color: var(--c-text-label); font: 500 11px/12px var(--font-ui); }',
    '.rig-clip__dur { flex: none; width: 47px; color: var(--c-text-muted); font-size: 11px; text-align: right; }',
    '.rig-now { display: flex; align-items: center; justify-content: space-between; height: 18px; color: var(--c-text); font: 500 12px/18px var(--font-ui); }',
    '.rig-now.is-none { color: var(--c-text-label); font-weight: 400; }',
    '.rig-time { height: 30px; }',
    '.rig-time .dk-slider__value { color: var(--c-text-label); font-size: 11px; }',
    '.rig-btns { display: flex; gap: 8px; }',
    '.rig-btns .dk-btn--fill { flex: 1 1 0; width: auto; }'
  ].join('\n');
  if (!document.getElementById('dr-rig')) document.head.appendChild(h('style', { id: 'dr-rig', text: CSS }));

  /* name, owner (null = this hero), category, status, badges in the drawer list, duration s */
  var CLIPS = [
    ['Idle Stand', null, 'Idle', 'OK', ['LOOP'], 3.33], ['Out Of Combat Run N', null, 'Move', 'OK', ['LOOP'], 0.73],
    ['Sprint N', null, 'Move', 'OK', ['LOOP'], 0.63], ['Jump Start', null, 'Move', 'OK', [], 0.40],
    ['Shoot Primary', null, 'Combat', 'OK', ['ADD'], 0.27], ['Reload', null, 'Combat', 'OK', ['ADD'], 1.60],
    ['Ability Sleep Dagger', null, 'Ability', 'OK', [], 0.87], ['Ability Bullet Dance Loop', null, 'Ability', 'OK', ['LOOP'], 1.20],
    ['Melee Light A', null, 'Melee', 'OK', [], 0.83], ['Melee Light B', null, 'Melee', 'OK', [], 0.80],
    ['Melee Heavy Hold', null, 'Melee', 'OK', ['LOOP'], 1.40], ['Hideout Wave', null, 'Hideout / UI', 'OK', [], 2.50],
    ['Death Back', null, 'Other', 'OK', [], 1.97], ['Aim Matrix', 'Shared', 'Combat', 'ADDITIVE', ['ADD', 'LOOP'], 1.00],
    ['Pose Victory', 'Shared', 'Hideout / UI', 'STATIC', [], 0.00], ['Melee Light A', 'Abrams', 'Melee', 'RETARGET', [], 0.90],
    ['Ability Charge Start', 'Abrams', 'Ability', 'RETARGET', [], 0.53], ['Run N', 'Shared', 'Move', 'RETARGET', ['LOOP'], 0.70]
  ].map(function (c, i) { return { id: 'c' + i, name: c[0], owner: c[1], category: c[2], status: c[3], badges: c[4], duration: c[5] }; });

  var QUICK = [
    ['Head and spine', [['headTurn', 'Head turn', -80, 80], ['headTilt', 'Head tilt', -45, 45], ['spineBend', 'Spine bend', -60, 60], ['spineTwist', 'Spine twist', -60, 60]]],
    ['Arms', [['lArmRaise', 'L arm raise', -30, 160], ['lArmSwing', 'L arm swing', -70, 150], ['rArmRaise', 'R arm raise', -30, 160], ['rArmSwing', 'R arm swing', -70, 150],
      ['lElbow', 'L elbow bend', 0, 150], ['rElbow', 'R elbow bend', 0, 150]]],
    ['Legs', [['lLegRaise', 'L leg raise', -30, 110], ['rLegRaise', 'R leg raise', -30, 110], ['lKnee', 'L knee bend', 0, 150], ['rKnee', 'R knee bend', 0, 150]]]
  ];
  var BONES = { All: ['pelvis', 'spine_0', 'spine_1', 'neck', 'head', 'arm_upper_L', 'arm_lower_L', 'hand_L', 'arm_upper_R', 'arm_lower_R', 'hand_R'],
    Core: ['pelvis', 'spine_0', 'spine_1', 'neck', 'head'], Arms: ['arm_upper_L', 'arm_lower_L', 'arm_upper_R', 'arm_lower_R'],
    Hands: ['hand_L', 'hand_R'], Face: ['jaw', 'eye_L', 'eye_R'], Extras: ['coat_0', 'coat_1'] };
  var FACE = [['headFollow', 'Head follow', 0, 100, PCT], ['eyeYaw', 'Eye yaw', -45, 45, DEG], ['eyePitch', 'Eye pitch', -30, 30, DEG], ['blink', 'Blink', 0, 100, PCT],
    ['smile', 'Smile', -100, 100, PCT], ['brows', 'Brows', -100, 100, PCT], ['jaw', 'Jaw', 0, 100, PCT]];
  var EXTRAS = [['Krill', [['krillYaw', 'Krill head yaw', -90, 90, DEG], ['krillPitch', 'Krill head pitch', -60, 60, DEG], ['krillArms', 'Krill arms', -100, 100, PCT], ['krillBend', 'Krill bend', -100, 100, PCT]]],
    ['Wings', [['wingFlap', 'Wing flap', -100, 100, PCT], ['wingFold', 'Wing fold', 0, 100, PCT]]], ['Tail', [['tailCurl', 'Tail curl', -100, 100, PCT], ['tailSway', 'Tail sway', -100, 100, PCT]]]];
  var LIMBS = ['L Arm', 'R Arm', 'L Leg', 'R Leg'];
  /* where the pose itself holds each limb (Snap to pose, and a limb that starts being driven) */
  var HELD = { 'L Arm': [-18.4, 31.25, 42.1], 'R Arm': [17.85, 30.6, 41.75], 'L Leg': [-3.9, 10.2, 3.45], 'R Leg': [4.1, -6.35, 3.4] };
  /* heroes with parts to swap: { hero: { on: [parts on or off], groups: [[name, [choices]]], props: [...] } } */
  var PARTS = { 'Bebop': { on: ['Body'], groups: [['Hand', ['Default hand', 'Hook']], ['Weapon front', ['Empty', 'Gun front']], ['Weapon base', ['Empty', 'Gun base']]], props: ['Hook Hand', 'Sticky Bomb'] } };

  function limb(name, on, x, y, z, roll) { return { on: on, x: x, y: y, z: z, roll: roll }; }
  /* the character at rest: what the Reset buttons go back to */
  function rest() {
    var quick = {}, extras = {}, limbs = {};
    QUICK.forEach(function (g) { g[1].forEach(function (q) { quick[q[0]] = 0; }); });
    EXTRAS.forEach(function (g) { g[1].forEach(function (q) { extras[q[0]] = 0; }); });
    LIMBS.forEach(function (n) { limbs[n] = limb(n, false, HELD[n][0], HELD[n][1], HELD[n][2], 0); });
    return { quick: quick, extras: extras, hands: { L: { preset: 'Relax', curl: 0, spread: 0, thumb: 0 }, R: { preset: 'Relax', curl: 0, spread: 0, thumb: 0 } },
      face: { look: false, headFollow: 0, eyeYaw: 0, eyePitch: 0, blink: 0, smile: 0, brows: 0, jaw: 0 }, ik: { pelvis: 0, limb: null, limbs: limbs },
      appearance: { on: { Body: true }, groups: { 'Hand': 'Default hand', 'Weapon front': 'Empty', 'Weapon base': 'Empty' } },
      cloth: { sim: true, freeze: false, stiffness: 0.45, damping: 0.65, gravity: 0.55, wind: 0.5 } };
  }
  /* what the drawer shows at start: a hero somebody has worked on */
  function fresh() {
    var r = rest();
    r.quick.headTilt = 12; r.quick.lArmRaise = 75; r.quick.lElbow = 45;
    r.hands.L = { preset: 'Point', curl: 100, spread: 0, thumb: 85 };
    r.hands.R = { preset: 'Fist', curl: 100, spread: 0, thumb: 85 };
    r.face.look = true;
    r.ik = { pelvis: -16, limb: 'L Leg', limbs: r.ik.limbs };
    r.ik.limbs['L Leg'] = limb('L Leg', true, -2.07, 11.95, 15.72, -4);
    r.ik.limbs['R Leg'].on = true;
    r.appearance.groups.Hand = 'Hook';
    r.appearance.prop = 'Hook Hand';
    r.hands.side = 'Left';
    r.base = 'Idle'; r.page = 'Pose'; r.section = 'bone'; r.quickOpen = 'Arms'; r.showBones = false; r.frozen = null;
    r.bone = { region: 'All', name: 'pelvis', rot: {} };
    r.clips = { search: '', filter: 'All', all: false, favorites: ['c0', 'c15'], playing: null, time: 0, run: 0, paused: false, loop: true, inPlace: true, speed: 1 };
    return r;
  }
  if (!store.get(KEY)) store.set(KEY, fresh());
  function S() { return store.get(KEY); }
  function copy(o) { return JSON.parse(JSON.stringify(o)); }
  function same(a, b) { return JSON.stringify(a) === JSON.stringify(b); }
  function getP(path) { var o = S(), p = path.split('.'); for (var i = 0; i < p.length; i++) o = o == null ? undefined : o[p[i]]; return o; }
  var gesture = null;
  function setP(path, v, label, phase) {
    var s = copy(S()), p = path.split('.'), o = s;
    for (var i = 0; i < p.length - 1; i++) { if (o[p[i]] == null) o[p[i]] = {}; o = o[p[i]]; }
    o[p[p.length - 1]] = v;
    var record = label && (!(phase === 'drag' || phase === 'end') || gesture !== path);
    if (phase === 'drag') gesture = path; else if (phase === 'end') gesture = null;
    store.set(KEY, s, record ? { history: true, label: label } : null);
  }
  function change(label, fn) { var s = copy(S()); fn(s); store.set(KEY, s, label ? { history: true, label: label } : null); }
  function hug(el) { el.style.alignSelf = 'flex-start'; return el; }
  function equal(el) { el.classList.add('rig-eq'); return el; }
  function note(text) { return h('div', { 'class': 'dl-note', text: text }); }
  function quiet(label, tip, fn) { var b = k.button({ label: label, type: 'quiet', onClick: fn }); if (tip) k.tooltip(b, tip, { delay: 500 }); return b; }
  function title(text) { return h('div', { 'class': 'rig-title', text: text }); }
  function across(a, b) { a.style.alignSelf = ''; return k.row({ gap: 10, justify: 'between', align: 'center' }, [a, b]); }
  /* The hero the Rig poses: the selected character; with none selected (an empty click, a prop picked) it stays on the
   * hero it was showing, and only falls back to the first hero when that one is gone (Kara 12-18 "Fix the Rig bug": an
   * empty click used to switch the Rig from Abrams to Haze). */
  var lastChar = null;
  function character() {
    var sel = Dolly.scene && Dolly.scene.selected(), items = Dolly.scene ? Dolly.scene.items() : [];
    if (sel && sel.kind === 'character') { lastChar = sel.id; return sel; }
    var heroes = items.filter(function (o) { return o.kind === 'character'; });
    for (var i = 0; i < heroes.length; i++) if (heroes[i].id === lastChar) return heroes[i];
    lastChar = heroes[0] ? heroes[0].id : null;
    return heroes[0] || null;
  }
  function clip(id) { for (var i = 0; i < CLIPS.length; i++) if (CLIPS[i].id === id) return CLIPS[i]; return null; }
  function clipsFor(c) {
    var q = (c.search || '').trim().toLowerCase();
    return CLIPS.filter(function (x) {
      if (!c.all && x.owner) return false;
      if (c.filter === 'Favorites' && c.favorites.indexOf(x.id) < 0) return false;
      return !q || x.name.toLowerCase().indexOf(q) >= 0;
    });
  }
  function fmtS(v) { return (Math.round(v * 100) / 100).toFixed(2); }
  function posed(list) { var q = S().quick; return list.filter(function (x) { return q[x[0]]; }).length; }

  /* ---- the running clip: its time moves on every frame, the store only hears where it was set */
  var liveT = 0, hold = false, stamp = null, raf = 0, last = 0, onTime = null;
  function live0() { return liveT; }
  function running() { var c = S().clips; return !!(c.playing && !c.paused); }
  function tick(now) {
    raf = 0;
    if (!running()) return;
    var c = S().clips, x = clip(c.playing), dt = Math.max(0, Math.min(0.1, (now - last) / 1000));
    last = now;
    if (!hold && x.duration > 0) {
      liveT += dt * c.speed;
      if (liveT >= x.duration) {
        if (c.loop) liveT = liveT % x.duration;
        else { change(null, function (s) { s.clips.time = x.duration; s.clips.paused = true; }); return; }
      }
      if (onTime) onTime(liveT);
    }
    raf = requestAnimationFrame(tick);
  }
  function clockSync() {
    var c = S().clips, s = [c.playing, c.time, c.run].join('|');
    if (s !== stamp) { stamp = s; liveT = c.time; }
    if (running() && !raf) { last = performance.now(); raf = requestAnimationFrame(tick); }
  }

  Dolly.rig = {
    CLIPS: CLIPS, BONES: BONES,
    state: function () { return S(); },
    time: function () { return liveT; },
    /* o: { speed, loop, inPlace }, what the Browse clips window has set */
    play: function (id, o) {
      change('Play clip', function (s) {
        var c = s.clips;
        c.playing = id; c.time = 0; c.paused = false; c.run = (c.run || 0) + 1;
        if (o) { c.speed = o.speed; c.loop = o.loop; c.inPlace = o.inPlace; }
      });
    },
    favorite: function (id) { change('Favorite', function (s) { var f = s.clips.favorites, i = f.indexOf(id); if (i >= 0) f.splice(i, 1); else f.push(id); }); },
    /* bakes one frame of a clip into the pose and stops the clip; one Undo step */
    freeze: function (id, time) {
      var x = clip(id); if (!x) return;
      change('Freeze to pose', function (s) { s.frozen = { clip: id, time: time }; s.clips.playing = null; s.clips.time = 0; s.clips.paused = false; });
      k.toast(x.name + ' frozen at ' + fmtS(time) + ' s');
    },
    chain: function (id, o) {
      var x = clip(id); if (!x) return;
      store.emit('rig-chain', { id: id, name: x.name, duration: x.duration, speed: o.speed, loop: o.loop, inPlace: o.inPlace });
      k.toast(x.name + ' added to the clip chain');
    }
  };

  /* Kara 12-18 "this icon bad", "rig icon sucks lowkey", "still sucks, copy from others", then "make rig icon like blender": the idea of
   * Blender's armature icon (a posed figure built from its limbs), drawn here in the rail's own line: a figure mid-stride, outlined head,
   * bent arms and legs, no joint dots; 23 px, 1.4 px round lines */
  var FIGURE = (function () {
    var kit = Dolly.kit, kitIcon = kit.icon, GLYPH = '<circle cx="13.3" cy="4" r="2.2"/><path d="M12.3 7.6L10.7 13.2M12.3 7.6L15.3 10.1L18.2 8.2M12.3 7.6L8.9 10.2L6.4 12.4M10.7 13.2L14.1 15.6L13.3 20.3M10.7 13.2L8.7 16.9L5.1 18.5"/>';
    function drawn(size) {
      var svg = kitIcon('rig', { size: size });
      svg.setAttribute('viewBox', '0 0 23 23');
      svg.innerHTML = '<g fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round">' + GLYPH + '</g>';
      return svg;
    }
    var el = kit.h('span', { 'class': 'dk-menu__glyph' }, [drawn(16)]);
    kit.icon = function (n, o) { return n === el ? drawn((o && o.size) || 23) : kitIcon(n, o); };
    return el;
  })();
  Dolly.registerDrawer({ id: 'rig', title: 'Rig', icon: FIGURE, side: 'left', columns: 1, modes: ['stage'] });

  /* ================================================================== sections (Kara 12-18: the Figma Rig, [F] 849:3767,
   * 853:4192, 849:4647; "if its dropdownable doesnt it logically mean you can rearrange them + take it out of drawer": every
   * title row that collapses is a layout section, so it drags, reorders, pops out and goes to other drawers like any other) */
  var cur = null;                                  /* the bind list being built (each section and page has its own) */
  function bind(fn) { cur.push(fn); fn(); }
  function within(list, fn) { var was = cur; cur = list; try { return fn(); } finally { cur = was; } }
  var lists = [];                                  /* every live bind list; the store runs them all */
  function live(list) { lists.push(list); return list; }
  function runAll() { lists.forEach(function (l) { l.forEach(function (fn) { fn(); }); }); }

  /* ---- controls bound to a store path */
  function sl(path, label, min, max, format, o) {
    o = o || {};
    var get = o.get || function () { return getP(path); };
    var s = k.slider({ label: label, min: min, max: max, map: o.map, value: get(), default: o.def !== undefined ? o.def : 0, format: format,
      labelWidth: o.labelWidth || LW, trackWidth: o.trackWidth || TW,
      onChange: function (v, phase) { setP(o.path ? o.path() : path, v, label, phase); } });
    bind(function () { var v = get(); if (v !== undefined) s.setValue(v); });
    return s;
  }
  function ck(path, label, tip, info) {
    var c = hug(k.checkbox({ label: label, checked: !!getP(path), info: info, onChange: function (on) { setP(path, on, label); } }));
    if (tip) k.tooltip(c, tip, { delay: 500 });
    bind(function () { c.setValue(!!getP(path)); });
    return c;
  }
  /* a title row's reset: the kit's icon button, there only while something can be taken back (its place is kept) */
  function resetIcon(tip, changed, fn) {
    var b = k.iconButton({ icon: 'reset', title: tip, onClick: fn });
    b.classList.add('rig-reset');
    bind(function () { var on = changed(); b.classList.toggle('is-off', !on); b.tabIndex = on ? 0 : -1; });
    return b;
  }
  function summary(text) {
    var s = h('span', { 'class': 'dl-aside__summary dk-tnum' });
    bind(function () { s.textContent = text(); });
    return s;
  }

  /* ---- Pose sections */
  var quickBinds = live([]);
  function quickPose() {
    var subs = {};
    bind(function () { Object.keys(subs).forEach(function (g) { subs[g].setOpen(S().quickOpen === g); }); });
    return k.stack({ gap: 15 }, QUICK.map(function (g) {
      function text() { var n = posed(g[1]); return n ? n + ' posed' : ''; }
      var d = subs[g[0]] = k.disclosure({ label: g[0], open: S().quickOpen === g[0], summary: text(), gap: 10, content: function () {
        return within(quickBinds, function () { return k.stack({ gap: 10 }, g[1].map(function (q) { return sl('quick.' + q[0], q[1], q[2], q[3], DEG); })); });
      }, onToggle: function (open) { if (open || S().quickOpen === g[0]) setP('quickOpen', open ? g[0] : null); } });
      bind(function () { d.setSummary(text()); });
      return d;
    }));
  }
  function driven() { var l = S().ik.limbs; return LIMBS.filter(function (n) { return l[n].on; }).length; }
  function drive(ik, n, on) {
    if (on && !ik.limbs[n].on) { ik.limbs[n].x = HELD[n][0]; ik.limbs[n].y = HELD[n][1]; ik.limbs[n].z = HELD[n][2]; ik.limbs[n].roll = 0; }
    ik.limbs[n].on = on;
    if (!on && ik.limb === n) ik.limb = null;
  }
  function limbIk() {
    var legs = ['L Leg', 'R Leg'];
    function feet() { var l = S().ik.limbs; return l['L Leg'].on && l['R Leg'].on; }
    var pin = hug(k.checkbox({ label: 'Pin feet', checked: feet(), info: 'Keeps both feet planted while you move the pelvis.', onChange: function (on) {
      change('Pin feet', function (s) { legs.forEach(function (n) { drive(s.ik, n, on); }); if (on && !s.ik.limb) s.ik.limb = legs[0]; });
    } }));
    var limbs = equal(k.segmented({ options: LIMBS, value: S().ik.limb, width: 300, title: 'Limb', onChange: function (v) {
      change(S().ik.limbs[v].on ? null : v + ' IK', function (s) { drive(s.ik, v, true); s.ik.limb = v; });      /* picking a limb drives it */
    } }));
    limbs.classList.add('rig-limbs');
    var shown = S().ik.limb || legs[0];                         /* the limb the fields below name; stays while they close */
    function path(key) { return function () { return 'ik.limbs.' + shown + '.' + key; }; }
    function xyz(key, label) {
      var f = k.numberField({ value: S().ik.limbs[shown][key], step: 0.05, precision: 2, width: 'fill', title: 'Target ' + label,
        onChange: function (v, phase) { setP(path(key)(), v, 'Limb target', phase); } });
      bind(function () { f.setValue(S().ik.limbs[shown][key]); });
      return h('div', null, [h('span', { text: label }), f]);
    }
    bind(function () {
      var ik = S().ik;
      if (ik.limb) shown = ik.limb;
      pin.setValue(feet());
      limbs.setValue(ik.limb);
      LIMBS.forEach(function (n, i) { limbs.children[i].classList.toggle('is-driven', ik.limbs[n].on); });
      if (!ik.limb) limbs.children[0].tabIndex = 0;
    });
    var fields = h('div', { 'class': 'rig-xyz' }, [xyz('x', 'X'), xyz('y', 'Y'), xyz('z', 'Z')]);
    var roll = sl('', 'Knee roll', -180, 180, DEG, { path: path('roll'), get: function () { return S().ik.limbs[shown].roll; } });
    bind(function () { roll.setLabel(shown.indexOf('Arm') > 0 ? 'Elbow roll' : 'Knee roll'); });
    var snap = k.button({ label: 'Snap to pose', type: 'secondary', fill: true, onClick: function () {
      change('Snap to pose', function (s) { var l = s.ik.limbs[shown]; l.x = HELD[shown][0]; l.y = HELD[shown][1]; l.z = HELD[shown][2]; }); } });
    var off = k.button({ label: 'Release limb', type: 'secondary', fill: true, onClick: function () { change('Release limb', function (s) { drive(s.ik, shown, false); }); } });
    k.tooltip(snap, 'Move the target back to where the pose holds the limb.', { delay: 500 });
    k.tooltip(off, 'Stop driving this limb; it keeps its current pose.', { delay: 500 });
    var target = k.reveal(k.stack({ gap: 10 }, [fields, roll, h('div', { 'class': 'rig-btns' }, [snap, off])]), { gap: 15, shown: !!S().ik.limb });
    bind(function () { target.setShown(!!S().ik.limb); });
    return k.stack({ gap: 15 }, [k.stack({ gap: 10 }, [pin, sl('ik.pelvis', 'Pelvis height', -40, 40, '%.1f')]), limbs, target]);
  }
  function hands() {
    function side() { return S().hands.side === 'Left' ? 'L' : 'R'; }
    function now() { return S().hands[side()]; }
    var which = hug(equal(k.segmented({ options: ['Left', 'Right'], value: S().hands.side, width: 152, title: 'Hand', onChange: function (v) { setP('hands.side', v); } })));
    var preset = equal(k.segmented({ options: ['Relax', 'Fist', 'Grip', 'Point', 'Open'], value: now().preset, title: 'Hand shape',
      onChange: function (v) { setP('hands.' + side() + '.preset', v, 'Hand shape'); } }));
    bind(function () { which.setValue(S().hands.side); preset.setValue(now().preset); });
    function hs(key, label, min) { return sl('', label, min, 100, PCT, { path: function () { return 'hands.' + side() + '.' + key; }, get: function () { return now()[key]; } }); }
    return k.stack({ gap: 15 }, [k.stack({ gap: 10 }, [which, preset]), k.stack({ gap: 10 }, [hs('curl', 'Curl', 0), hs('spread', 'Spread', -30), hs('thumb', 'Thumb', -50)])]);
  }
  function face() {
    return k.stack({ gap: 15 }, [ck('face.look', 'Look at camera', null, 'The eyes follow the viewport camera as it moves, within natural limits.'),
      k.stack({ gap: 10 }, FACE.map(function (f) { return sl('face.' + f[0], f[1], f[2], f[3], f[4]); }))]);
  }
  function extras() {
    return k.stack({ gap: 15 }, EXTRAS.map(function (g) {
      return k.stack({ gap: 10 }, [k.label(g[0], { tone: 'muted' })].concat(g[1].map(function (q) { return sl('extras.' + q[0], q[1], q[2], q[3], q[4], { labelWidth: 96, trackWidth: 220 }); })));
    }));
  }
  function appearance(parts) {
    function sub(text, info) { return k.row({ gap: 8, align: 'center' }, [h('span', { 'class': 'rig-sub', text: text }), k.infoIcon(info)]); }
    function choice(path, name, options) {
      var seg = k.segmented({ options: options, value: getP(path), title: name, onChange: function (v) { setP(path, v, name); } });
      bind(function () { seg.setValue(getP(path)); });
      return seg;
    }
    return k.stack({ gap: 15 }, [k.stack({ gap: 10 }, [sub('Bodygroups', 'Model parts this hero can swap.')]
      .concat(parts.on.map(function (n) { return ck('appearance.on.' + n, n); }))
      .concat(parts.groups.map(function (g) {
        return h('div', { 'class': 'dk-field', style: 'gap: 8px' }, [k.label(g[0], { width: 76 }), choice('appearance.groups.' + g[0], g[0], g[1])]);
      }))),
    k.stack({ gap: 10 }, [sub('Hero props', 'Props this hero can hold or wear.'), choice('appearance.prop', 'Hero props', parts.props)])]);
  }
  function boneKey(ax) { return S().bone.name + '_' + ax; }
  function boneTurned() { var r = S().bone.rot; return !!(r[boneKey('p')] || r[boneKey('y')] || r[boneKey('r')]); }
  function selectedBone() {
    var of = S().bone.region;
    var region = k.dropdown({ options: Object.keys(BONES), value: of, title: 'Region', onChange: function (v) {
      change(null, function (s) { s.bone.region = v; if (BONES[v].indexOf(s.bone.name) < 0) s.bone.name = BONES[v][0]; }); } });
    var bone = k.dropdown({ options: BONES[of], value: S().bone.name, title: 'Bone', onChange: function (v) { setP('bone.name', v); } });
    bind(function () {
      var b = S().bone;
      region.setValue(b.region);
      if (b.region !== of) { of = b.region; bone.setOptions(BONES[of], b.name); } else bone.setValue(b.name);
    });
    function bs(ax, label) { return sl('', label, -180, 180, DEG, { path: function () { return 'bone.rot.' + boneKey(ax); }, get: function () { return S().bone.rot[boneKey(ax)] || 0; } }); }
    /* Kara 12-18 "but this below at the bottom": Show bones is the last row of the Pose sections (it was the Pose page) */
    return k.stack({ gap: 15 }, [across(k.field({ label: 'Region', control: region, gap: 10 }), k.field({ label: 'Bone', control: bone, gap: 10 })),
      k.stack({ gap: 10 }, [bs('p', 'Pitch'), bs('y', 'Yaw'), bs('r', 'Roll')]),
      ck('showBones', 'Show bones', 'Click a bone dot to select it, drag a ring to turn it (Ctrl fine, Shift fast, Alt 15\u00b0 steps, Esc cancels).')]);
  }

  /* id, title, builder, summary text, is there something to take back, Reset, its tooltip; order = the Figma order */
  var POSE = [
    ['quick', 'Quick pose', quickPose, function () { var n = QUICK.reduce(function (a, g) { return a + posed(g[1]); }, 0); return n ? n + ' posed' : ''; },
      function () { return !same(S().quick, rest().quick); }, function () { setP('quick', rest().quick, 'Reset quick pose'); }, 'Every quick pose slider back to 0.'],
    ['ik', 'Limb IK', limbIk, function () { var n = driven(); return n ? n + (n === 1 ? ' limb' : ' limbs') : ''; },
      function () { var ik = S().ik; return ik.pelvis !== 0 || driven() > 0; }, function () { setP('ik', rest().ik, 'Reset limb IK'); }, 'Every limb back to its pose and the pelvis to rest.'],
    ['hands', 'Hands', hands, null,
      function () { var x = S().hands, r = rest().hands; return !same(x.L, r.L) || !same(x.R, r.R); },
      function () { change('Reset hands', function (s) { var r = rest().hands; s.hands.L = r.L; s.hands.R = r.R; }); }, 'Both hands back to the base pose.'],
    ['face', 'Face', face, null, function () { return !same(S().face, rest().face); }, function () { setP('face', rest().face, 'Reset face'); }, 'Eyes, look and expression back to rest.'],
    ['extras', 'Extras', extras, null, function () { return !same(S().extras, rest().extras); }, function () { setP('extras', rest().extras, 'Reset extras'); }, 'Every extra back to the base pose.'],
    ['appearance', 'Appearance', null, null,
      function () { var a = S().appearance, r = rest().appearance; return !same(a.on, r.on) || !same(a.groups, r.groups); },
      function () { change('Reset appearance', function (s) { var r = rest().appearance; s.appearance.on = r.on; s.appearance.groups = r.groups; }); }, 'Every part back to the model default.'],
    ['bone', 'Selected bone', selectedBone, function () { return S().bone.name; }, boneTurned,
      function () { change('Reset bone', function (s) { ['p', 'y', 'r'].forEach(function (a) { delete s.bone.rot[boneKey(a)]; }); }); }, 'This bone back to its pose.']
  ];
  var secEls = {};
  POSE.forEach(function (p, i) {
    Dolly.registerSection({
      id: 'rig.' + p[0], drawer: 'rig', column: 0, order: i + 1, title: p[1], collapsed: p[0] !== 'bone',
      render: function (body, ctx) {
        secEls[ctx.id] = ctx.el;
        var box = h('div', { 'class': 'rig' });
        body.appendChild(box);
        var own = live([]);
        within(own, function () { ctx.setAside([p[3] ? summary(p[3]) : null, resetIcon(p[6], p[4], p[5])]); });
        if (p[0] !== 'appearance') { box.appendChild(within(own, p[2])); return; }
        /* Appearance: the parts of the hero on stage (Bebop has some); it is built again when the hero changes */
        var who = null, inner = live([]);
        function fill() {
          var ch = character(), parts = ch && PARTS[ch.name], name = parts ? ch.name : null;
          if (name === who && box.firstChild) return;
          who = name;
          inner.length = 0;
          while (box.firstChild) box.removeChild(box.firstChild);
          box.appendChild(parts ? within(inner, function () { return appearance(parts); }) : note('This hero has no parts to swap.'));
        }
        fill();
        store.subscribe('scene', fill);
      }
    });
  });

  /* A Pose section docked in the Rig drawer shows only on the Pose page and only with a character (Appearance: only for a
   * hero with parts). Floating or in another drawer it always shows. One that arrives in the Rig drawer while another page
   * is on brings the Pose page. */
  var inRig = null;
  function where(id) { try { return Dolly.layout.locate(id); } catch (e) { return null; } }
  function conceal() {
    var ch = character(), pose = S().page === 'Pose', now = {};
    POSE.forEach(function (p) {
      var id = 'rig.' + p[0], el = secEls[id], l = where(id), home = !!(l && l.type === 'dock' && l.drawer === 'rig');
      if (!el) return;
      now[id] = home;
      var off = home && (!ch || !pose || (p[0] === 'appearance' && !PARTS[ch.name]));
      if (el.classList.contains('is-concealed') !== off) { el.classList.toggle('is-concealed', off); if (!off) k.enter(el); }
    });
    var came = inRig && Object.keys(now).some(function (id) { return now[id] && !inRig[id]; });
    inRig = now;
    if (came && !pose && ch) setP('page', 'Pose');
  }
  Dolly.layout.on('change', conceal);

  /* ---- the character section: its name, Idle | Bind and Reset in the title row; the page tabs and the page under it */
  Dolly.registerSection({
    id: 'rig.rig', drawer: 'rig', column: 0, order: 0,
    title: 'Rig', info: 'Drag bone ring to rotate. MMB orbits, Shift+MMB pans. Right-click any slider to reset.',
    render: function (body, ctx) {
      var box = h('div', { 'class': 'rig' });
      body.appendChild(box);
      var headList = live([]), pageList = live([]), head = null, pageEl = null, builtSig = null;

      function buildHead() {
        var base = equal(k.segmented({ options: ['Idle', 'Bind'], value: S().base, width: 120, title: 'Base pose', onChange: function (v) { setP('base', v, 'Base pose'); } }));
        var KEEP = ['quick', 'extras', 'face', 'ik'];
        function hand(s) { return { L: s.hands.L, R: s.hands.R }; }
        function changed() {
          var s = S(), r = rest();
          return !!(s.frozen || s.clips.playing || Object.keys(s.bone.rot).length) || KEEP.some(function (p) { return !same(s[p], r[p]); }) || !same(hand(s), hand(r));
        }
        var all = resetIcon('The character back to its base pose.', changed, function () {
          change('Reset rig', function (s) {
            var r = rest();
            KEEP.forEach(function (p) { s[p] = r[p]; });
            s.hands.L = r.hands.L; s.hands.R = r.hands.R; s.bone.rot = {}; s.frozen = null; s.clips.playing = null; s.clips.time = 0; s.clips.paused = false;
          });
        });
        bind(function () { base.setValue(S().base); });
        ctx.setAside([base, all]);
        var tabRow = k.tabs({ options: ['Pose', 'Clips', 'Cloth'], value: S().page, title: 'Rig page', onChange: function (v) { setP('page', v); } });
        bind(function () { tabRow.setValue(S().page); });
        return tabRow;
      }

      /* ---- Clips page */
      var STAR = '<svg width="12" height="12" viewBox="0 0 13 13"><path d="M6.5 .8 8.2 4.4 12.1 4.8 9.2 7.4 10 11.3 6.5 9.3 3 11.3 3.8 7.4 .9 4.8 4.8 4.4z"/></svg>';
      function clipRow(x, c) {
        var fav = c.favorites.indexOf(x.id) >= 0;
        var star = h('button', { type: 'button', 'class': 'rig-star' + (fav ? ' is-on' : ''), 'aria-label': (fav ? 'Remove ' : 'Add ') + x.name + (fav ? ' from' : ' to') + ' favorites', 'aria-pressed': String(fav) });
        star.innerHTML = STAR;
        star.addEventListener('keydown', function (e) { e.stopPropagation(); });
        star.addEventListener('click', function (e) { e.stopPropagation(); Dolly.rig.favorite(x.id); });
        var r = h('div', { 'class': 'rig-clip dk-lrow', role: 'option', tabindex: '0', 'data-clip': x.id }, [star, h('span', { 'class': 'rig-clip__name', text: x.name }),
          h('span', { 'class': 'rig-clip__owner', text: x.owner ? '\u00b7 ' + x.owner : '' })]
          .concat(x.badges.map(function (b) { return h('span', { 'class': 'rig-badge', text: b }); }))
          .concat([h('span', { 'class': 'rig-clip__dur dk-tnum', text: fmtS(x.duration) + ' s' })]));
        r.addEventListener('click', function () { Dolly.rig.play(x.id); });
        r.addEventListener('keydown', function (e) { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); Dolly.rig.play(x.id); } });
        return r;
      }
      function clipsPage() {
        function C() { return S().clips; }
        function cur() { return clip(C().playing); }
        var search = h('input', { type: 'text', 'class': 'dl-search', spellcheck: 'false', 'aria-label': 'Search clips' });
        search.addEventListener('input', function () { setP('clips.search', search.value); });
        search.addEventListener('keydown', function (e) { if (e.key === 'Escape' && search.value) { e.preventDefault(); e.stopPropagation(); setP('clips.search', ''); } });
        var filter = k.dropdown({ options: ['All'], value: 'All', title: 'Clip filter', onChange: function (v) { setP('clips.filter', v); } });
        filter.style.flex = 'none';
        var browse = k.button({ label: 'Browse clips', type: 'secondary', onClick: function () { if (Dolly.clipsWindow) Dolly.clipsWindow.open(); } });
        var list = h('div', { 'class': 'rig-list dk-well', role: 'listbox', 'aria-label': 'Clips' }), listSig = null, at0 = null;
        bind(function () {
          var c = C(), sig = JSON.stringify([c.search, c.filter, c.all, c.favorites]);
          if (search.value !== c.search) search.value = c.search;
          if (sig !== listSig) {
            listSig = sig;
            var all = clipsFor({ all: c.all, filter: 'All', favorites: c.favorites }), favs = clipsFor({ all: c.all, filter: 'Favorites', favorites: c.favorites }), shown = clipsFor(c);
            var at = [c.search, c.filter, c.all].join('|'), top = at === at0 ? list.scrollTop : 0;      /* a star does not move the list */
            at0 = at;
            search.placeholder = 'Search ' + all.length + ' clips';
            filter.setOptions([{ value: 'All', label: 'All (' + all.length + ')' }, { value: 'Favorites', label: 'Favorites (' + favs.length + ')' }], c.filter);
            while (list.firstChild) list.removeChild(list.firstChild);
            shown.forEach(function (x) { list.appendChild(clipRow(x, c)); });
            if (!shown.length) list.appendChild(note(c.filter === 'Favorites' && !c.search ? 'No favorites yet. The star on a clip adds it.' : 'No clips match this search.'));
            list.scrollTop = top;
          }
          Array.prototype.forEach.call(list.querySelectorAll('.rig-clip'), function (r) {
            var on = r.getAttribute('data-clip') === c.playing;
            r.classList.toggle('is-playing', on);
            r.setAttribute('aria-selected', String(on));
          });
        });

        /* the playing clip */
        var name = h('span'), hint = h('span', { 'class': 'rig-sub', text: 'Click a clip to play it' });
        var nowRow = h('div', { 'class': 'rig-now' }, [name, hint]);
        var time = k.slider({ label: 'Time', min: 0, max: 1, value: 0, labelWidth: 62, trackWidth: 216, format: function (v) { var x = cur(); return fmtS(x ? v : 0) + ' / ' + fmtS(x ? x.duration : 0) + ' s'; },
          onChange: function (v, phase) { hold = phase === 'drag'; setP('clips.time', v, null, phase); } });
        time.classList.add('rig-time');
        /* a running clip moves the thumb itself: no glide on top of it */
        onTime = function (t) { if (!time.isConnected || time.classList.contains('is-dragging')) return; time.classList.add('is-dragging'); time.setValue(t); time.classList.remove('is-dragging'); };
        var pause = k.button({ label: 'Pause', type: 'secondary', width: 67, onClick: function () {
          change(null, function (s) {
            var c = s.clips, x = clip(c.playing);
            c.time = c.paused && live0() >= x.duration ? 0 : live0();                                 /* Play at the end starts over */
            c.paused = !c.paused;
          });
        } });
        var loop = ck('clips.loop', 'Loop'), place = ck('clips.inPlace', 'In place');
        var speed = sl('clips.speed', 'Speed', 0.1, 3, '%.2fx', { def: 1, map: 'log', labelWidth: 62, trackWidth: 262 });
        var freeze = k.button({ label: 'Freeze to pose', type: 'primary', onClick: function () { Dolly.rig.freeze(C().playing, live0()); } });
        var chain = k.button({ label: '+ Chain', type: 'secondary', onClick: function () { Dolly.rig.chain(C().playing, C()); } });
        var clear = k.button({ label: 'Clear', type: 'quiet', onClick: function () { change('Clear clip', function (s) { s.clips.playing = null; s.clips.time = 0; s.clips.paused = false; }); } });
        var of;
        bind(function () {
          var c = C(), x = cur(), none = !x;
          name.textContent = x ? x.name : 'No clip';
          nowRow.classList.toggle('is-none', none);
          hint.hidden = !none;
          if (of !== c.playing) { of = c.playing; time.setRange(0, x ? Math.max(x.duration, 0.01) : 1); }
          [time, pause, loop, place, speed, freeze, chain, clear].forEach(function (el) { el.setDisabled(none); });
          if (none || c.paused) time.setValue(c.time); else onTime(live0());
          pause.setLabel(none || c.paused ? 'Play' : 'Pause');
        });
        return h('div', { 'class': 'rig-clips' }, [k.stack({ gap: 15 }, [
          k.stack({ gap: 10 }, [k.row({ gap: 8 }, [search, filter]), across(ck('clips.all', 'All heroes and shared'), browse), list]),
          k.stack({ gap: 10 }, [nowRow, time, k.row({ gap: 16, align: 'center' }, [k.row({ gap: 8, align: 'center' }, [pause, loop]), place]), speed,
            k.row({ gap: 8, align: 'center' }, [freeze, chain, k.spring(), clear])])])]);
      }

      /* ---- Cloth page */
      function clothPage() {
        var base = rest().cloth;
        var freeze = ck('cloth.freeze', 'Freeze drape', 'Holds the drape exactly as it is now, for a still shot or a render.');
        var sliders = [['stiffness', 'Stiffness', 1], ['damping', 'Damping', 1], ['gravity', 'Gravity', 2], ['wind', 'Wind', 2]].map(function (m) {
          return sl('cloth.' + m[0], m[1], 0, m[2], '%.2f', { def: base[m[0]] });
        });
        bind(function () { var off = !S().cloth.sim; freeze.setDisabled(off); sliders.forEach(function (s) { s.setDisabled(off); }); });
        var sim = across(ck('cloth.sim', 'Simulate cloth'), k.infoIcon('Simulates 2 chains (6 bones) after the pose and clip: gravity, the shot\'s wind and the body\'s motion.'));
        var motion = k.row({ gap: 8, align: 'center' }, [title('Motion'), k.spring(),
          resetIcon('Default settings, and the drape settles from rest.', function () { return !same(S().cloth, base); }, function () { setP('cloth', base, 'Reset cloth'); })]);
        motion.classList.add('rig-motion__title');
        return h('div', null, [k.stack({ gap: 10 }, [sim, freeze]), h('div', { 'class': 'rig-motion' }, [k.stack({ gap: 15 }, [motion, k.stack({ gap: 10 }, sliders)])])]);
      }
      function posePage() { return h('div'); }                     /* the Pose page is its sections (Show bones: Selected bone) */

      function build(ch) {
        pageList.length = 0; onTime = null;
        if (!ch) {
          ctx.setTitle('Rig');
          ctx.setAside([]);
          while (box.firstChild) box.removeChild(box.firstChild);
          head = null; pageEl = null; headList.length = 0;
          box.appendChild(note('Place a character from the Library to pose it here.'));
          return;
        }
        ctx.setTitle(ch.name);
        if (!head) {                                                  /* the tabs stay: their line glides while the page changes */
          while (box.firstChild) box.removeChild(box.firstChild);
          headList.length = 0;
          head = within(headList, buildHead);
          box.appendChild(head);
        }
        var swapped = !!pageEl;
        if (pageEl) box.removeChild(pageEl);
        pageEl = within(pageList, function () { return S().page === 'Clips' ? clipsPage() : S().page === 'Cloth' ? clothPage() : posePage(); });
        pageEl.classList.add('rig-page');
        box.appendChild(pageEl);
        if (swapped) k.enter(pageEl);
      }
      function sync() {
        clockSync();
        var ch = character(), sig = ch ? [ch.id, ch.name, S().page].join('|') : 'none';
        if (sig !== builtSig) {
          var first = builtSig === null;
          builtSig = sig;
          if (first) build(ch);
          else { headList.forEach(function (fn) { fn(); }); ctx.reflow(function () { build(ch); }); }
        }
        runAll();
        conceal();
      }
      store.subscribe(KEY, sync);
      store.subscribe('scene', sync);
      sync();
      /* opening the Rig drawer turns Show bones on (app rule) */
      Dolly.rail.on(function (type, id) { if (type === 'open' && id === 'rig') { conceal(); if (!S().showBones) setP('showBones', true); } });
    }
  });
})();
