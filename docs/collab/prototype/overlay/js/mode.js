/* Dolly overlay prototype - mode.js : the two layouts and the switch between them (OVERLAY-SPEC A1 / A4)
 *
 *   Dolly.mode.get()                  'replay' | 'stage' (the mode asked for last; during a switch already the new one)
 *   Dolly.mode.set(mode, {animate})   switch; false if it is the mode already
 *   Dolly.mode.on(fn(mode, previous)) told when the arriving layout is on screen (returns an unsubscribe function)
 *   Dolly.mode.isSwitching()          a switch is still moving
 *   Dolly.mode.finish()               a switch that still moves ends at once (self test, a second switch)
 *   Dolly.mode.saved()                the mode saved in localStorage['dolly-proto-mode'] ('replay' when none)
 *   Dolly.mode.start(mode)            the mode the page starts in (app.js, before Dolly.layout.init)
 *
 * Replay = the top rail (Camera, Follow, Bone, Look, Campaths | Stage, Settings, Export). Stage = the side edges
 * (Scene, Library, Weather, Rig | Export, Settings, Dolly). The Stage pill and the Dolly button are action pills
 * registered here (rail.js draws them, a click runs set()).
 *
 * The switch, springs only and none that overshoots (every token has z = 1):
 *   1. the press on the pill (its own press feedback)
 *   2. a drag in progress is cancelled (as Esc); lists, menus and tooltips close; open drawers close on drawerClose /
 *      drawerClose810
 *   3. the floating panels of the leaving layout fade out (fade)
 *   4. when the closing drawers are 90 % home (0.62 T), the pills slide out past their edge together (drawerClose,
 *      aimed `past` px further so they are still moving when they leave): the top rail up, the side edges sideways,
 *      by 65 + 25 px
 *   5. once they are out of sight, the arriving layout is put on screen at once (layout.setMode: it is not saved
 *      here, each layout is saved on every change)
 *   6. the arriving pills slide in from their edge (drawer400) and its floating panels fade in (fade)
 *   8. the status pill changes its text (js/chrome.js listens to on()).
 * Reduced motion and Dolly.motion.instant: all at once.
 */
(function () {
  'use strict';
  var Dolly = window.Dolly = window.Dolly || {};
  var M = Dolly.motion, kit = Dolly.kit;

  var KEY = 'dolly-bar-mode', MODES = ['replay', 'stage'];
  var OUT = 90;                     /* 65 + 25: a pill and the part of its body that hangs past the edge */
  var cur = 'replay', listeners = [], run = null;
  var mode = Dolly.mode = {};
  mode.key = KEY;

  function emit(m, prev) { listeners.slice().forEach(function (fn) { try { fn(m, prev); } catch (e) { console.error(e); } }); }
  mode.on = function (fn) { listeners.push(fn); return function () { var i = listeners.indexOf(fn); if (i >= 0) listeners.splice(i, 1); }; };
  mode.get = function () { return cur; };
  mode.saved = function () {
    try { return window.localStorage.getItem(KEY) === 'stage' ? 'stage' : 'replay'; } catch (e) { return 'replay'; }
  };
  mode.start = function (m) { cur = MODES.indexOf(m) >= 0 ? m : 'replay'; return cur; };
  function persist() { try { window.localStorage.setItem(KEY, cur); } catch (e) { /* storage unavailable */ } }
  mode.isSwitching = function () { return !!run; };

  /* ---------------------------------------------------------------- the floating panels' fade */
  var fadeS = null;
  function floatLayer() { return document.querySelector('.dl-floats'); }
  function fadeSpring() {
    if (!fadeS) fadeS = M.spring({ token: 'fade', value: 1, kind: 'opacity', min: 0, max: 1, render: paintFade });
    return fadeS;
  }
  function paintFade() {
    var f = floatLayer(), x = fadeS ? fadeS.x : 1;
    if (Dolly.chrome && Dolly.chrome.setFloatsFade) Dolly.chrome.setFloatsFade(x);     /* times the F8 / placement fade */
    if (f) f.style.pointerEvents = run ? 'none' : '';
  }

  /* ---------------------------------------------------------------- the switch */
  function groups() { return ['left', 'right'].map(function (side) { return Dolly.rail.groupSpring(side); }); }
  function swap(r) {
    var R = Dolly.rail;
    R.settle();                                      /* closing drawers and sliding pills: at rest, out of sight */
    Dolly.layout.setMode(r.m);
    emit(r.m, r.prev);
  }
  function end() {
    if (!run) return;
    var r = run;
    run = null;
    if (r.timer) r.timer.cancel();
    if (r.driver) M.removeDriver(r.driver);
    groups().forEach(function (s) { if (s) { s.walls(); s.jump(0); } });
    fadeSpring().jump(1);
    paintFade();
  }
  /* a switch that still moves ends now, where it was going */
  mode.finish = function () {
    if (!run) return;
    if (!run.swapped) { run.swapped = true; swap(run); }
    end();
  };

  mode.set = function (m, opts) {
    if (MODES.indexOf(m) < 0) return false;
    if (run && run.m === m) return false;            /* a double-click on the pill: the switch goes on as it is (fixer 12-11) */
    if (run) mode.finish();
    if (m === cur && Dolly.layout.mode() === m) return false;
    var prev = Dolly.layout.mode();
    cur = m;
    persist();
    var animate = !(opts && opts.animate === false) && !M.reduced && !M.instant;
    var L = Dolly.layout, R = Dolly.rail;
    L.cancelDrag();
    kit.closeMenus();
    kit.hideTooltip();
    if (!animate) {
      R.closeAll({ animate: false });
      swap({ m: m, prev: prev });
      return true;
    }
    var open = R.openIds(), wide = open.some(function (id) { return R.widthOf(id) > 400; });
    var r = run = { m: m, prev: prev, swapped: false, timer: null, driver: null };
    R.closeAll({ animate: true });
    fadeSpring().set(0, { token: 'fade' });
    paintFade();
    var closeTok = M.tokens[wide ? 'drawerClose810' : 'drawerClose'];
    var wait = open.length ? 0.62 * closeTok.T : 0;
    r.timer = M.after(wait, function () {
      r.timer = null;
      if (run !== r) return;
      var tok = M.tokens.drawerClose, past = tok.past || 0;
      groups().forEach(function (s) {
        s.token('drawerClose');
        s.walls(0, OUT + past);
        s.set(OUT + past);
        s.kick(tok.kick);
      });
      /* out of sight: the other layout comes in from the same edges (or from its own ones) */
      r.driver = M.addDriver(function () {
        if (run !== r) return false;
        var gs = groups();
        if (!gs.every(function (s) { return s.x >= OUT - 0.5 || s.done; })) return true;
        r.swapped = true;
        swap(r);
        var inTok = M.tokens.drawer400;
        groups().forEach(function (s) {
          s.walls(0, OUT);
          s.token('drawer400');
          s.jump(OUT);
          s.set(0);
          s.kick(inTok.kick);
        });
        fadeSpring().set(1, { token: 'fade' });
        r.driver = M.addDriver(function () {
          if (run !== r) return false;
          if (!groups().every(function (s) { return s.done; }) || !fadeSpring().done) return true;
          end();
          return false;
        });
        return false;
      });
    });
    return true;
  };

  /* ---------------------------------------------------------------- the two action pills (OVERLAY-SPEC A2, A3, O4) */
  /* in the replay bar page the tabs decide the layout: Anim = Stage, Replay and Curves = Replay (js/host.js) */
  function go(m) { if (Dolly.host && Dolly.host.ask) Dolly.host.ask(m); else mode.set(m); }
  /* Kara 12-18: the Stage button shows the Scene cube (Figma: Icon / Scene cube, 23 px), a plain button, no longer tall */
  var CUBE = (function () {
    var kit = Dolly.kit, kitIcon = kit.icon, GLYPH = '<path d="M3.9 6.9V16.1L11.5 20.3L19.1 16.1V6.9L11.5 2.7L3.9 6.9ZM19.1 6.9L11.5 11.5M11.5 20.3V11.5M3.9 6.9L11.5 11.5"/>';
    function drawn(size) {
      var svg = kitIcon('scene', { size: size });
      svg.setAttribute('viewBox', '0 0 23 23');
      svg.innerHTML = '<g stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round">' + GLYPH + '</g>';
      return svg;
    }
    var el = kit.h('span', { 'class': 'dk-menu__glyph' }, [drawn(16)]);
    kit.icon = function (n, o) { return n === el ? drawn((o && o.size) || 23) : kitIcon(n, o); };
    return el;
  })();
  Dolly.registerDrawer({ id: 'stage', title: 'Stage', icon: CUBE, side: 'right', modes: ['replay'], action: function () { go('stage'); } });
  Dolly.registerDrawer({ id: 'dolly', title: 'Camera', icon: 'camera', side: 'right', modes: ['stage'], action: function () { go('replay'); } });
})();
