/* Dolly overlay prototype - motion.js : one spring engine for everything that moves (UX3, UX4)
 *
 * Kara: "make like weight into the motion". Weight comes from springs, not from lag: the held section follows the
 * pointer 1:1; the lift, the tilt, the room that opens, the landing, the drawers, the rail pills and the collapsing
 * sections use the springs below. Colour and opacity use the CSS timing tokens in css/kit.css.
 *
 * Springs are set by two perceptual knobs, a time T (s) and a damping ratio z (mass 1, stiffness (2 pi / T)^2,
 * damping 4 pi z / T), and stepped analytically: exact for any dt, so 60, 144 and 240 Hz behave the same. Retargeting
 * keeps the position and the velocity, so a move that changes its mind reverses smoothly. dt is clamped to 0.05 s
 * (a hitch slows the motion down instead of teleporting it). One requestAnimationFrame loop drives every spring and
 * sleeps when all of them rest; a timer stands in when no frame comes (hidden page, headless run).
 *
 *   var s = Dolly.motion.spring({ token: 'makeRoom', value: 0, kind: 'px', min, max, render: fn(x, s), onRest: fn(s) });
 *   s.set(target, { v: velocity, token: name | {T, z}, from: value });  s.jump(value);  s.stop();
 *   s.kick(fraction)                  an impulse toward the target: adds fraction x w x (distance left) to the velocity
 *                                     (1 = the speed of a pure exponential ease-out, never more: no overshoot from it)
 *   s.walls(min, max)                 walls: the spring is never drawn past them; it is caught there (the velocity
 *                                     into the wall is dropped), like a drawer that hangs from the top edge
 *   Dolly.motion.makeSpring(T, z, value) / s.step(dt)       the bare spring (no loop), as in the research
 *   Dolly.motion.token(name)          {T, z} for a token (reduced motion applied)
 *   Dolly.motion.dropToken(distance, speed), tiltMax(), tiltGain(), liftScale(width), pressScale()
 *   Dolly.motion.tracker()            pointer velocity from the samples of the last 100 ms
 *   Dolly.motion.addDriver(fn(dt) -> false to stop)   a per-frame callback in the same loop
 *   Dolly.motion.addPainter(fn(dt)) / removePainter(fn)   a callback after the springs of every frame (it paints
 *                                     what depends on several springs at once); it does not keep the loop awake
 *   Dolly.motion.instant = true       every spring jumps to its target (the self test, demo screenshots)
 *   Dolly.motion.reduced              prefers-reduced-motion: reduce (live) or ?motion=reduced; setReduced(bool|null).
 *                                     <html class="is-reduced-motion"> follows it, for the CSS.
 *   Dolly.motion.manual = true        the manual clock (films, tests): no frame runs by itself;
 *   Dolly.motion.advance(ms)          steps every spring, driver and after() timer in 1/120 s steps;
 *   Dolly.motion.now()                the clock everything here reads (performance.now(), or the manual clock);
 *   Dolly.motion.after(seconds, fn)   a timer on that clock -> { cancel() } (setTimeout, or stepped by advance())
 */
(function () {
  'use strict';
  var Dolly = window.Dolly = window.Dolly || {};
  var motion = Dolly.motion = {};

  /* ---------------------------------------------------------------- tokens: every number in one place
   * T in seconds (Apple's "response" / spring duration: mass 1, stiffness (2 pi / T)^2), z = damping ratio
   * (1 - Apple's bounce). A critically damped spring (z 1) reaches 90 % at 0.62 T and 99 % at 1.06 T. */
  var TOKENS = {
    press:     { T: 0.15, z: 1.0, scale: 0.96, kick: 0.5 },                       // rail pill press (a push: kick, see hover), and its release from standstill (Emil .97, Rauno ~.96)
    lift:      { T: 0.20, z: 0.75, scale: 1.02, scaleWide: 1.01, wideAt: 600,     // scale on pick-up (a tiny confirmation: may keep z < 1)
                 settleDelay: 0.05, travelSettle: 0.20, travelAt: 240 },                               // on a drop it settles 50 ms after the move starts; a section travelling by itself (Return) stays up 200 ms when it goes travelAt px or more, less for a shorter way
    tilt:      { T: 0.35, z: 0.6, max: 1.5, atSpeed: 1500 },                      // degrees; max 0 switches tilt off
    makeRoom:  { T: 0.22, z: 1.0 },                                                // siblings, placeholders, columns, rail order: neighbours give way in ~200 ms everywhere (rbd 200, dnd-kit 200, GNOME 250)
    /* `kick` (see hover): a thing that is let go from standstill starts at kick x (w x distance) instead of from
     * rest, so its first frame already moves (measured with a real mouse: without it a 48 px landing moved 2 px in
     * its first frame). A release that carries the hand's speed (above `stillBelow` px/s) keeps that speed instead. */
    drop:      { T: 0.35, z: 1.0, Tdistance: 0.10, atDistance: 1500, zThrow: 0.2, atSpeed: 1500, maxSpeed: 2500, kick: 0.5, stillBelow: 120 },
    cancel:    { T: 0.28, z: 1.0, kick: 0.5 },                                     // Esc, blur, second button: back home
    /* UX5, the rail: a held pill or drawer stops at the rail ends (x 59 and innerWidth - 59). Past a wall the hand
     * gets a little give and no more: shown = over x give x rate / (give + rate x over): 5.7 px at 16 px over, 12 px
     * at 100, never `give`. Not a spring: a function of the hand. */
    railWall:  { give: 16, rate: 0.55 },
    /* UX5, the contact push (Kara: "when you push through 2 drawers i wanna feel like it really pushes, like you
     * feel weight and collision a bit"). The held slot is a rigid block on the rail. A neighbour stays put until the
     * block's edge has closed the 5 px gap to `minGap` (`slack` px of hand travel); then it is carried by the hand
     * and gives less and less: e px further it has given e x give / (give + e) px, never `give` (a pill 7.6 px when
     * it hops, an open drawer 5.8, a wide one 4.0: heavy things give less). The slots behind it are shoved by
     * contact: no gap in the row gets smaller than `minGap`. When the neighbour changes side it starts with
     * `hopKick` (a hop longer than `kickWithin` px, a pill behind a held drawer, starts from standstill). Not
     * springs: functions of where the hand is. An open drawer that hops moves like one that closes (drawerClose /
     * drawerClose810: T .26 / .30, kick .25). Let go, the thing still pushes what it touches while it slides into
     * its place; thrown, it swings at most `land` px past its place and is caught there (a spring wall): with a
     * neighbour there that is the point where the gap between them is closed, so it lands against it and never
     * passes through it. Off: give 0, or motion.instant, or reduced motion. */
    push:      { slack: 3, minGap: 2, give: 10, giveDrawer: 6, giveWide: 4, hopKick: 0.5, kickWithin: 200, land: 8 },
    /* Drawers: a click has no momentum, so no bounce (Apple: tap = 100 % damping); a wall at the top edge. Leaving
     * is faster than arriving (WinUI 350 / 120, MUI 225 / 195): close = about 0.75 x open. */
    /* `kick` .25: the click gives the drawer a push, so the first frame already moves about 9 % of the way (an iOS
     * sheet curve, cubic-bezier(.32,.72,0,1), does 7.5 %); without it the first frame moved 4 %. `past`: a closing
     * drawer aims that many px beyond the screen edge, so it leaves at speed (about 500 px/s) instead of creeping
     * its last 60 px for 300 ms over the pill it uncovers; the part beyond the edge is never seen. */
    /* UX5, the shove. OFF (`on: false`): nothing in the page may turn it on; kept so it can be shown again.
     * When on: a drawer that opens throws the slots it displaces clear. They move in the drawer's own time
     * (its token's T, the same kick, the same frame) but on z `z` (`zWide` behind an 810 drawer: its 745 px would
     * swing 4.9 px on .85): they coast about 2 px past their place, turn once and settle back. `cap` px past their
     * place they are caught (a spring wall: a pill can never reach the other group, rail.fit leaves 5 px). The
     * drawer's own slide keeps z 1 behind its wall, and closing stays as it was: there the pills are let go, not
     * pushed. z .9 / .92 switches the swing off (0.5 px). Never below .8.
     * Places: with one spring for all of them the shoved pills moved as one rigid bar (every gap 5.00 px in every
     * frame of the film). So the slot next to the drawer goes first and each one after it takes `place` (5 %)
     * longer; a slower slot is carried by the one behind it once the gap between them is down to push.minGap. The
     * row is pushed together on the way and comes apart at the end, one after the other. place 0: one bar again. */
    shove:     { on: false, z: 0.85, zWide: 0.88, place: 0.05, cap: 3 },      // OFF (Kara, 12-10: "opening and closing animation feels weird now"): pills move with the drawer as before UX5, no swing, no places
    drawer400: { T: 0.34, z: 1.0, kick: 0.25 },                                    // drawer slides open, one column (90 % in 190 ms)
    drawer810: { T: 0.40, z: 1.0, kick: 0.25 },                                    // two columns (Material slow spatial T .36)
    drawerClose:    { T: 0.26, z: 1.0, kick: 0.25, past: 32 },                     // and closes, one column
    drawerClose810: { T: 0.30, z: 1.0, kick: 0.25, past: 32 },                     // two columns
    /* Rail pill hover: quick in, heavier out (Linear 0 / 150 ms, Material 105 / 375, Comeau 125 / 450). `kick` is
     * the push the pointer gives it: the drop starts at kick x (w x distance) px/s instead of from standstill, so
     * the first frame already moves and the speed only falls from there (an ease-out with a spring's soft tail).
     * z .9 = Material's spatial springs: 0.05 px past 25 px, never visible. */
    hover:       { T: 0.22, z: 0.9, kick: 0.5 },                                   // rail pill drops 25 px under the pointer (90 % in 90 ms)
    hoverOut:    { T: 0.30, z: 1.0 },                                              // and lets go slower, from standstill, no bounce (90 % in 190 ms)
    /* Section body: expand done in 300 ms (WinUI 333, MUI 300), collapse in 210 (WinUI 167, VS Code 150). */
    expand:      { T: 0.28, z: 1.0, kick: 0.35 },                                  // section body / disclosure opens (the click's push, as above)
    collapse:    { T: 0.20, z: 1.0, kick: 0.35 },                                  // and closes
    thumb:       { T: 0.20, z: 0.9 },                                              // segmented control: the selected pill glides to the pressed option
    value:       { T: 0.18, z: 1.0 },                                              // a slider thumb gliding to a value set by a button (Reset, Snap)
    pop:         { T: 0.20, z: 0.6 },                                              // small confirmations only (check mark): one visible bounce
    float:       { T: 0.34, z: 1.0, kick: 0.5 },                                   // a panel popping out, gliding to rest, snapping to an edge or flying home
    fade:      { T: 0.16, z: 1.0 },                                                // opacity and colour (never bounces)
    reduced:   { T: 0.15, z: 1.0 }                                                 // every spatial spring with reduced motion
  };
  var SPATIAL = { press: 1, lift: 1, tilt: 1, makeRoom: 1, drop: 1, cancel: 1, drawer400: 1, drawer810: 1,
    hover: 1, hoverOut: 1, drawerClose: 1, drawerClose810: 1, expand: 1, collapse: 1, thumb: 1, value: 1, pop: 1, float: 1 };
  /* rest thresholds [value, velocity per second]: below both the spring snaps exactly to its target */
  var REST = { px: [0.5, 2], scale: [0.001, 0.004], deg: [0.01, 0.04], opacity: [0.005, 0.02] };
  var DT_MAX = 0.05, FRAME = 1000 / 60;
  motion.tokens = TOKENS;
  motion.rest = REST;
  motion.instant = false;
  motion.manual = false;       /* the manual clock: nothing runs by itself, advance(ms) steps it (films, tests) */

  var manualT = 0;
  function now() { return motion.manual ? manualT : ((window.performance && performance.now) ? performance.now() : Date.now()); }
  motion.now = now;

  /* ---------------------------------------------------------------- reduced motion */
  var forced = null;
  var fromUrl = /(?:^|[?&])motion=reduced(?:&|$)/.test(window.location.search);
  var mq = null;
  try { mq = window.matchMedia ? window.matchMedia('(prefers-reduced-motion: reduce)') : null; } catch (e) { mq = null; }
  function updateReduced() {
    motion.reduced = forced !== null ? forced : (fromUrl || !!(mq && mq.matches));
    /* the CSS reads it too (press scales, transitions that move something) */
    if (document.documentElement) document.documentElement.classList.toggle('is-reduced-motion', motion.reduced);
  }
  updateReduced();
  if (mq) {
    if (mq.addEventListener) mq.addEventListener('change', updateReduced);
    else if (mq.addListener) mq.addListener(updateReduced);
  }
  /* true / false forces it (tests, an in-app setting), null follows the system again */
  motion.setReduced = function (on) { forced = on === null || on === undefined ? null : !!on; updateReduced(); return motion.reduced; };

  motion.token = function (name) {
    var t = TOKENS[name];
    if (!t) throw new Error('Dolly.motion: unknown token "' + name + '"');
    if (motion.reduced && SPATIAL[name]) return TOKENS.reduced;
    return t;
  };
  /* release into a slot: longer for far drops, a little bounce only when thrown */
  motion.dropToken = function (distance, speed) {
    if (motion.reduced) return TOKENS.reduced;
    var d = TOKENS.drop;
    var a = Math.min(Math.max(distance, 0) / d.atDistance, 1), b = Math.min(Math.min(Math.max(speed, 0), d.maxSpeed) / d.atSpeed, 1);
    return { T: d.T + d.Tdistance * a, z: d.z - d.zThrow * b };
  };
  motion.tiltMax = function () { return motion.reduced ? 0 : TOKENS.tilt.max; };
  motion.tiltGain = function () { return motion.tiltMax() / TOKENS.tilt.atSpeed; };     // degrees per px/s
  motion.liftScale = function (width) {
    if (motion.reduced) return 1;
    return width > TOKENS.lift.wideAt ? TOKENS.lift.scaleWide : TOKENS.lift.scale;
  };
  motion.pressScale = function () { return motion.reduced ? 1 : TOKENS.press.scale; };
  motion.maxSpeed = TOKENS.drop.maxSpeed;

  /* ---------------------------------------------------------------- the spring */
  function stepSpring(s, dt) {
    var w = s.w, z = s.z, x0 = s.x - s.to, v0 = s.v, x, v;
    if (z < 0.999) {
      var wd = w * Math.sqrt(1 - z * z), e = Math.exp(-z * w * dt), cs = Math.cos(wd * dt), sn = Math.sin(wd * dt), B = (v0 + z * w * x0) / wd;
      x = e * (x0 * cs + B * sn);
      v = e * (v0 * cs - (x0 * wd + z * w * B) * sn);
    } else if (z <= 1.001) {
      var e1 = Math.exp(-w * dt), C = v0 + w * x0;
      x = e1 * (x0 + C * dt);
      v = e1 * (v0 - w * C * dt);
    } else {
      var q = w * Math.sqrt(z * z - 1), r1 = -z * w + q, r2 = -z * w - q, c1 = (v0 - r2 * x0) / (r1 - r2), c2 = x0 - c1;
      var ea = Math.exp(r1 * dt), eb = Math.exp(r2 * dt);
      x = c1 * ea + c2 * eb;
      v = c1 * r1 * ea + c2 * r2 * eb;
    }
    var r = REST[s.kind] || REST.px;
    if (Math.abs(x) < r[0] && Math.abs(v) < r[1]) { s.x = s.to; s.v = 0; s.done = true; }
    else { s.x = s.to + x; s.v = v; s.done = false; }
    hitWalls(s);
    return s.x;
  }
  /* A wall is a physical end (the top edge a drawer hangs from, a height of 0): the spring is never drawn past it.
   * It is caught there: the position is the wall, the velocity into the wall is gone; it goes on from standstill
   * (and rests at once when the wall is its target). */
  function hitWalls(s) {
    var lo = s.min, hi = s.max, hit = false;
    if (typeof lo === 'number' && s.x < lo) { s.x = lo; if (s.v < 0) s.v = 0; hit = true; }
    else if (typeof hi === 'number' && s.x > hi) { s.x = hi; if (s.v > 0) s.v = 0; hit = true; }
    if (hit && s.x === s.to && s.v === 0) s.done = true;
    return hit;
  }
  motion.stepSpring = stepSpring;

  function Spring(T, z, value, kind) {
    this.kind = kind || 'px';
    this.x = this.to = typeof value === 'number' ? value : 0;
    this.v = 0;
    this.done = true;
    this.render = null;
    this.onRest = null;
    this.min = undefined;
    this.max = undefined;
    this._on = false;
    this.params(T, z);
  }
  Spring.prototype.walls = function (min, max) {
    this.min = typeof min === 'number' ? min : undefined;
    this.max = typeof max === 'number' ? max : undefined;
    return this;
  };
  Spring.prototype.params = function (T, z) {
    this.T = T; this.z = z; this.w = 2 * Math.PI / T;
    return this;
  };
  Spring.prototype.token = function (t) {
    var p = typeof t === 'string' ? motion.token(t) : t;
    this.still = p === TOKENS.reduced;     /* reduced motion: a thing that would move through space is simply there */
    return this.params(p.T, p.z);
  };
  /* the bare analytic step (no loop, no callbacks): the research API */
  Spring.prototype.step = function (dt) { return stepSpring(this, dt); };
  Spring.prototype.isResting = function () {
    var r = REST[this.kind] || REST.px;
    return Math.abs(this.x - this.to) < r[0] && Math.abs(this.v) < r[1];
  };
  /* retarget: keeps x and v unless opts.from / opts.v say otherwise */
  Spring.prototype.set = function (to, opts) {
    if (opts) {
      if (opts.token) this.token(opts.token);
      if (typeof opts.from === 'number') this.x = opts.from;
      if (typeof opts.v === 'number') this.v = opts.v;
    }
    this.to = to;
    hitWalls(this);
    if (motion.instant || this.still || this.isResting()) { this.x = to; this.v = 0; this.finish(); return this; }
    this.done = false;
    activate(this);
    if (this.render) this.render(this.x, this);
    return this;
  };
  /* An impulse toward the target (a push, not a new target): a thing at standstill starts at fraction x w x
   * (distance left) instead of from rest, so its first frame already moves. w x distance is the speed of a pure
   * exponential approach, so with fraction <= 1 the push never throws a critically damped spring past its target.
   * Does nothing at rest, with motion.instant, or with reduced motion.
   * The push is for a start from standstill; it never adds to a speed that is already on screen. A thing that
   * already moves toward its target at that speed or faster is left alone; a slower one is brought up to it. A
   * thing that is turned around mid-way (a second click on a sliding drawer, the pointer back on a pill that was
   * letting go) keeps the speed it has: the push shrinks by the speed it moves away with and is gone when that
   * speed is the larger one. The spring alone then slows it down, turns it and brings it back: no step in the
   * velocity, so no visible jolt. */
  Spring.prototype.kick = function (fraction) {
    if (this.done || motion.instant || motion.reduced || !fraction) return this;
    var d = this.to - this.x, dir = d >= 0 ? 1 : -1;
    var push = fraction * this.w * Math.abs(d), speed = this.v * dir;      /* both toward the target */
    if (speed >= push) return this;
    this.v = (speed >= 0 ? push : speed + Math.max(0, push + speed)) * dir;
    return this;
  };
  Spring.prototype.jump = function (value) {
    this.x = this.to = value;
    this.v = 0;
    this.finish();
    return this;
  };
  /* freeze where it is, no rest callback */
  Spring.prototype.stop = function () { deactivate(this); this.v = 0; this.done = true; return this; };
  Spring.prototype.finish = function () {
    this.done = true;
    deactivate(this);
    if (this.render) this.render(this.x, this);
    if (this.onRest) this.onRest(this);
  };

  motion.makeSpring = function (T, z, value, kind) { return new Spring(T, z, value, kind); };
  motion.spring = function (o) {
    o = o || {};
    var p = typeof o.token === 'string' || !o.token ? motion.token(o.token || 'makeRoom') : o.token;
    var s = new Spring(p.T, p.z, o.value, o.kind);
    s.still = p === TOKENS.reduced;
    s.render = o.render || null;
    s.onRest = o.onRest || null;
    s.walls(o.min, o.max);
    return s;
  };

  /* ---------------------------------------------------------------- the loop */
  var active = [], drivers = [], running = false, last = 0, raf = 0, timer = 0;
  function activate(s) {
    if (!s._on) { s._on = true; active.push(s); }
    kick();
  }
  function deactivate(s) {
    if (!s._on) return;
    s._on = false;
    var i = active.indexOf(s);
    if (i >= 0) active.splice(i, 1);
  }
  motion.addDriver = function (fn) { if (drivers.indexOf(fn) < 0) drivers.push(fn); kick(); return fn; };
  motion.removeDriver = function (fn) { var i = drivers.indexOf(fn); if (i >= 0) drivers.splice(i, 1); };
  /* painters run after the springs of a frame: a row of things that depends on several springs at once (the rail
   * while something is held on it) is painted once, with every spring at its new value. They do not keep the loop
   * awake: with every spring at rest there is nothing new to paint. */
  var painters = [];
  motion.addPainter = function (fn) { if (painters.indexOf(fn) < 0) painters.push(fn); return fn; };
  motion.removePainter = function (fn) { var i = painters.indexOf(fn); if (i >= 0) painters.splice(i, 1); };
  motion.isIdle = function () { return !active.length && !drivers.length; };
  motion.activeCount = function () { return active.length; };

  function kick() {
    if (running || motion.manual) return;
    running = true;
    /* Waking up: input events are delivered just before the frame callbacks of the same frame, so the time from
     * here to the first tick is about 1 ms and that frame would paint the start value: one frame of latency on
     * every hover, press and click (measured: 0.25 px in the first frame, 6 px in the second). The first tick
     * therefore advances by one whole frame. */
    last = now() - FRAME;
    schedule();
  }
  function schedule() {
    raf = window.requestAnimationFrame ? window.requestAnimationFrame(onFrame) : 0;
    clearTimeout(timer);
    timer = setTimeout(onTimer, 64);
  }
  function onFrame() { clearTimeout(timer); tick(); }
  function onTimer() { if (raf && window.cancelAnimationFrame) window.cancelAnimationFrame(raf); tick(); }
  function tick() {
    if (motion.manual) { running = false; return; }          /* the manual clock took over */
    var t = now(), dt = Math.min(Math.max((t - last) / 1000, 0), DT_MAX);
    last = t;
    motion.step(dt);
    if (active.length || drivers.length) schedule();
    else running = false;
  }
  /* ---------------------------------------------------------------- the manual clock (films, tests)
   * advance(ms) moves the clock in 1/120 s steps: one frame for every spring and driver, then the timers that came
   * due at the new time (what they start is at its start value at that time). resume() hands whatever is still
   * moving back to real frames. */
  var STEP = 1 / 120, timers = [];
  motion.advance = function (ms) {
    var left = Math.max(0, ms) / 1000;
    while (left > 1e-9) {
      var dt = Math.min(STEP, left);
      left -= dt;
      motion.step(dt);
      manualT += dt * 1000;
      runTimers();
    }
    return manualT;
  };
  motion.resume = function () { motion.manual = false; if (active.length || drivers.length) kick(); };
  function runTimers() {
    for (var guard = 0; guard < 1000; guard++) {
      var due = null;
      for (var i = 0; i < timers.length; i++) if (timers[i].at <= manualT + 1e-6 && (!due || timers[i].at < due.at)) due = timers[i];
      if (!due) return;
      timers.splice(timers.indexOf(due), 1);
      try { due.fn(); } catch (e) { if (window.console) console.error(e); }
    }
  }
  /* a timer on the motion clock: a real timeout normally, stepped by advance() under the manual clock */
  motion.after = function (seconds, fn) {
    var ms = Math.max(0, seconds) * 1000;
    if (motion.manual) {
      var t = { at: manualT + ms, fn: fn };
      timers.push(t);
      return { cancel: function () { var i = timers.indexOf(t); if (i >= 0) timers.splice(i, 1); } };
    }
    var id = setTimeout(fn, ms);
    return { cancel: function () { clearTimeout(id); } };
  };
  /* one frame for everything (also callable by hand) */
  motion.step = function (dt) {
    var ds = drivers.slice();
    for (var i = 0; i < ds.length; i++) {
      var keep;
      try { keep = ds[i](dt); } catch (e) { keep = false; if (window.console) console.error(e); }
      if (keep === false) motion.removeDriver(ds[i]);
    }
    var ss = active.slice();
    for (var j = 0; j < ss.length; j++) {
      var s = ss[j];
      if (!s._on) continue;
      stepSpring(s, dt);
      try {
        if (s.render) s.render(s.x, s);
        if (s.done) { deactivate(s); if (s.onRest) s.onRest(s); }
      } catch (e2) { deactivate(s); if (window.console) console.error(e2); }
    }
    var ps = painters.slice();
    for (var k = 0; k < ps.length; k++) {
      try { ps[k](dt); } catch (e3) { motion.removePainter(ps[k]); if (window.console) console.error(e3); }
    }
  };

  /* ---------------------------------------------------------------- pointer velocity (px/s), last 100 ms */
  motion.tracker = function () {
    var pts = [];
    function trim(t) { while (pts.length > 2 && pts[0].t < t - 100) pts.shift(); }
    return {
      add: function (x, y, t) { t = t === undefined ? now() : t; pts.push({ x: x, y: y, t: t }); trim(t); },
      reset: function () { pts = []; },
      get: function (t) {
        t = t === undefined ? now() : t;
        if (pts.length < 2) return { x: 0, y: 0 };
        var b = pts[pts.length - 1];
        if (t - b.t > 60) return { x: 0, y: 0 };            /* the hand stopped */
        var a = null;
        for (var i = 0; i < pts.length; i++) if (pts[i].t >= t - 100) { a = pts[i]; break; }
        if (!a || a === b) a = pts[pts.length - 2];
        var dt = (b.t - a.t) / 1000;
        if (dt < 0.008) return { x: 0, y: 0 };
        var vx = (b.x - a.x) / dt, vy = (b.y - a.y) / dt, sp = Math.sqrt(vx * vx + vy * vy), m = TOKENS.drop.maxSpeed;
        if (sp > m) { vx *= m / sp; vy *= m / sp; }
        return { x: vx, y: vy };
      }
    };
  };
})();
