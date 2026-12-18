/* Dolly overlay prototype - drawers/camera.js
 * Figma: Final drawers > Drawer / Camera 2185:11159 (400 x 593, one column).
 *   Section / Replay and shot 2185:11161, rows 228 (gap 20):
 *     Row / Speed and step 2185:11164 (34, space between): Speed + Dropdown 0.25x (hug) | Dropdown 1 tick (hug) 8 < 8 >
 *     Divider
 *     Group / Capture 2185:11174 (gap 10):
 *       Button Primary 34, fill: Capture camera here ... Ctrl+Alt+K
 *       Row / View and reset (34, space between): one box "View 2/5 | < >"  |  Toolbar button Quiet: reset icon + Reset path
 *     Divider
 *     Row / Path guides and HUD (34, space between): Path guides (Inter Medium) + Dropdown Rule of thirds (hug) | Checkbox Game HUD (off)
 *   Section / Free camera 2185:11189, info icon, rows 143 (gap 15):
 *     Row / Camera mode (34, gap 8): Segmented Fly camera (selected) | Heroes UI (fill)  +  Shortcut chip F9 (34)
 *     Group / Movement speed (gap 15): Movement speed ... 1356, slider 12 tall
 *     Row / Updates per second (34, gap 10): Updates/s + Dropdown 60 (fixed 79)
 *
 * Behaviour from the dev's draw_kara_drawer tab 0 (dolly_rail_drawers.cpp) and USER_GUIDE.md:
 *   speeds 0.05x ... 4x, tick steps 1 / 2 / 5 / 10 / 25, step controls off while playing or while a bone preview is
 *   attached, View = selected camera / camera count, Previous / Next view (PageUp / PageDown in game), Reset path ("Reset here":
 *   the path becomes one camera at the current view) off while playing, recording or without cameras,
 *   Capture locked while recording, Ctrl+Alt+K captures, F9 = Deadlock's own replay UI (Heroes UI),
 *   Movement speed 1 ... 10000 logarithmic "%.0f", Updates / s 30 / 60 / 120 (off while playing).
 * Each section only talks to the other drawers through Dolly.store, so it works docked anywhere or floating.
 */
(function () {
  'use strict';
  var Dolly = window.Dolly;
  var store = Dolly.store;

  /* The checkbox box of this drawer: a 1 px #29292D rim (Figma Checkbox / Box 12 x 12). "View 2/5" is Inter Regular. */
  (function () {
    if (document.getElementById('dr-camera')) return;
    var s = document.createElement('style');
    s.id = 'dr-camera';
    s.textContent = '.camera-view .dk-joined__text { font-weight: 400; }';   /* the checkbox rim is the kit's (Dec 18) */
    (document.head || document.documentElement).appendChild(s);
  })();

  /* Store keys owned by this drawer (shared ones: replay, cameras, selectedCamera, recording; reads bone.preview). */
  var K_GUIDES = 'camera.pathGuides';   // 'Off' | 'Camera path' | 'Rule of thirds' | 'Path and thirds'
  var K_HUD = 'camera.gameHud';         // Show game HUD during replay
  var K_MODE = 'camera.mode';           // 'fly' | 'heroes'
  var K_SPEED = 'camera.moveSpeed';     // free camera movement speed
  var K_RATE = 'camera.updateRate';     // updates per second
  function init(key, value) { if (store.get(key) === undefined) store.set(key, value); }
  init(K_GUIDES, 'Rule of thirds');
  init(K_HUD, false);
  init(K_MODE, 'fly');
  init(K_SPEED, 1356);
  init(K_RATE, 60);

  var SPEEDS = [0.05, 0.1, 0.25, 0.5, 1, 2, 4];
  var STEPS = [1, 2, 5, 10, 25];
  /* Figma has no list for this dropdown. The game has two switches behind it (Show path guides: numbered camera
   * positions and the spline; Rule of thirds: thirds plus a centre cross), so the list covers each combination. */
  var GUIDES = ['Off', 'Camera path', 'Rule of thirds', 'Path and thirds'];
  var RATES = [30, 60, 120];

  function replay() { return store.get('replay') || {}; }
  function patchReplay(p) { store.update('replay', function (r) { return Object.assign({}, r, p); }); }
  function cameras() { return store.get('cameras') || []; }
  function playing() { return !!replay().playing; }
  function recordingLocked() {
    var st = (store.get('recording') || {}).state;
    return !!st && st !== 'idle' && st !== 'done' && st !== 'stopped' && st !== 'finished';
  }
  function stepLabel(n) { return n === 1 ? '1 tick' : n + ' ticks'; }
  function typing(e) {
    var t = e.target;
    return !!t && (t.tagName === 'INPUT' || t.tagName === 'TEXTAREA' || t.isContentEditable);
  }

  Dolly.registerDrawer({ id: 'camera', title: 'Camera', icon: 'camera', side: 'left', columns: 1 });

  /* ---------------------------------------------------------------- Replay and shot */
  Dolly.registerSection({
    id: 'camera.replay-and-shot', drawer: 'camera', column: 0, order: 0,
    title: 'Replay and shot', info: null,
    render: function (body, ctx) {
      var k = ctx.kit;

      /* Row / Speed and step */
      var speed = k.dropdown({
        title: 'Speed',
        options: SPEEDS.map(function (v) { return { value: v, label: v + 'x' }; }),
        value: replay().speed,
        onChange: function (v) { patchReplay({ speed: v }); }
      });
      var step = k.dropdown({
        title: 'Tick step',
        options: STEPS.map(function (n) { return { value: n, label: stepLabel(n) }; }),
        value: replay().tickStep || 1,
        onChange: function (v) { patchReplay({ tickStep: v }); }
      });
      function stepBy(dir) {
        var n = (replay().tickStep || 1) * dir;
        store.actions.stepTicks(n);
        ctx.toast('Tick ' + replay().tick);
      }
      /* Dec 18: one field, [<] 1 tick [>] (the arrows step the replay, the menu sets how far) */
      var stepper = k.joined({ control: step, titles: ['Step back', 'Step forward'], onPrev: function () { stepBy(-1); }, onNext: function () { stepBy(1); } });
      var rowSpeed = k.row({ justify: 'between', height: 34 }, [k.field({ label: 'Speed', control: speed, gap: 10 }), stepper]);

      /* Group / Capture: Capture camera here + Row / View and reset (the view and its arrows share one box) */
      var view = k.joined({
        text: 'View',
        titles: ['Previous view', 'Next view'],
        onPrev: function () { var i = store.get('selectedCamera'); if (i > 0) store.actions.selectCamera(i - 1); },
        onNext: function () {
          var i = store.get('selectedCamera'), n = cameras().length;
          if (i < n - 1) store.actions.selectCamera(i < 0 ? 0 : i + 1);
        }
      });
      view.classList.add('camera-view');
      /* Reset path (dev "Reset camera path" > "Reset here", USER_GUIDE): the path is replaced by one camera at the
       * current view, arriving at 0. One undo step. */
      var resetSeq = 0;
      var reset = k.toolbarButton({
        label: 'Reset path', icon: 'reset', tone: 'quiet',
        onClick: function () {
          if (!cameras().length || playing() || recordingLocked()) return;
          resetSeq++;
          var cam = { id: 'cam-reset-' + Date.now() + '-' + resetSeq, name: 'Camera 01', arrive: 0, aspect: 1.78, bank: 0 };
          store.set('cameras', [cam], { history: true, label: 'Reset camera path' });
          store.actions.selectCamera(0);
          ctx.toast('Camera path reset to the current view');
        }
      });
      var rowView = k.row({ justify: 'between', gap: 8, height: 34 }, [view, reset]);
      /* Toast names the camera by its place in the path, as Campaths labels its rows (dev "Camera %02u"). */
      function capture() {
        if (recordingLocked()) { ctx.toast('Cameras are locked while recording'); return; }
        store.actions.captureCamera();
        var at = store.get('selectedCamera');
        ctx.toast('Captured camera ' + (at < 9 ? '0' : '') + (at + 1));
      }
      var captureBtn = k.button({ label: 'Capture camera here', type: 'primary', shortcut: 'Ctrl+Alt+K', width: '100%', onClick: capture });
      var groupCapture = k.stack({ gap: 10 }, [captureBtn, rowView]);

      /* Row / Path guides and HUD */
      var guides = k.dropdown({
        title: 'Path guides',
        options: GUIDES,
        value: store.get(K_GUIDES),
        onChange: function (v) { store.set(K_GUIDES, v); }
      });
      var hud = k.checkbox({ label: 'Game HUD', checked: !!store.get(K_HUD), onChange: function (on) { store.set(K_HUD, on); } });
      hud.classList.add('camera-check');
      var rowGuides = k.row({ justify: 'between', height: 34 }, [k.field({ label: 'Path guides', weight: 'medium', control: guides, gap: 10 }), hud]);

      body.appendChild(k.stack({ gap: 20 }, [rowSpeed, k.divider(), groupCapture, k.divider(), rowGuides]));

      /* Keep every control in step with the shared replay. */
      function sync() {
        var r = replay(), list = cameras(), n = list.length, sel = store.get('selectedCamera');
        var play = playing(), locked = recordingLocked();
        if (speed.getValue() !== r.speed) speed.setValue(r.speed);
        if (step.getValue() !== (r.tickStep || 1)) step.setValue(r.tickStep || 1);
        /* Tick steps are off while playing or while a bone preview holds the camera (dev step_off). */
        var stepOff = play || !!store.get('bone.preview');
        step.setDisabled(stepOff);
        stepper.setPrevDisabled(stepOff);
        stepper.setNextDisabled(stepOff);
        var shown = n && sel >= 0 && sel < n ? sel + 1 : 0;
        view.setText('View', shown + '/' + n);
        view.setPrevDisabled(!n || play || shown <= 1);
        view.setNextDisabled(!n || play || shown >= n);
        reset.setDisabled(!n || play || locked);
        captureBtn.setDisabled(locked);
        if (guides.getValue() !== store.get(K_GUIDES)) guides.setValue(store.get(K_GUIDES));
        if (hud.getValue() !== !!store.get(K_HUD)) hud.setValue(!!store.get(K_HUD));
      }
      ['replay', 'cameras', 'selectedCamera', 'recording', 'bone.preview', K_GUIDES, K_HUD].forEach(function (key) { store.subscribe(key, sync); });
      sync();

      /* Ctrl+Alt+K captures from anywhere, as in the game (also while the drawer is closed). */
      window.addEventListener('keydown', function (e) {
        if (typing(e) || e.repeat) return;
        if (e.ctrlKey && e.altKey && !e.shiftKey && (e.key === 'k' || e.key === 'K' || e.code === 'KeyK')) {
          e.preventDefault();
          capture();
        }
      });
    }
  });

  /* ---------------------------------------------------------------- Free camera */
  Dolly.registerSection({
    id: 'camera.free-camera', drawer: 'camera', column: 0, order: 1,
    title: 'Free camera', info: 'Set movement speed. Mouse wheel adjusts framing while flying.',
    render: function (body, ctx) {
      var k = ctx.kit;

      /* Row / Camera mode: Fly camera = Dolly's free flight, Heroes UI = Deadlock's own replay UI (F9). */
      var mode = k.segmented({
        title: 'Camera mode',
        options: [{ value: 'fly', label: 'Fly camera' }, { value: 'heroes', label: 'Heroes UI' }],
        value: store.get(K_MODE),
        width: 'fill',
        onChange: function (v) { store.set(K_MODE, v); }
      });
      var rowMode = k.row({ gap: 8, height: 34 }, [mode, k.shortcutChip({ keys: 'F9' })]);

      /* Group / Movement speed */
      var moveSpeed = k.slider({
        label: 'Movement speed', layout: 'stacked',
        min: 1, max: 10000, step: 1, map: 'log', format: '%.0f',
        value: store.get(K_SPEED),
        onChange: function (v) { store.set(K_SPEED, v); }
      });

      /* Row / Updates per second */
      var rate = k.dropdown({
        title: 'Updates per second',
        options: RATES.map(function (v) { return { value: v, label: String(v) }; }),
        value: store.get(K_RATE),
        width: 79,
        onChange: function (v) { store.set(K_RATE, v); }
      });
      var rowRate = k.row({ gap: 10, height: 34 }, [k.field({ label: 'Updates/s', control: rate, gap: 10 })]);

      body.appendChild(k.stack({ gap: 15 }, [rowMode, moveSpeed, rowRate]));

      function sync() {
        if (mode.getValue() !== store.get(K_MODE)) mode.setValue(store.get(K_MODE));
        if (moveSpeed.getValue() !== store.get(K_SPEED)) moveSpeed.setValue(store.get(K_SPEED));
        if (rate.getValue() !== store.get(K_RATE)) rate.setValue(store.get(K_RATE));
        rate.setDisabled(playing());
      }
      ['replay', K_MODE, K_SPEED, K_RATE].forEach(function (key) { store.subscribe(key, sync); });
      sync();

      /* F9 switches between flight and Deadlock's replay UI, as in the game. */
      window.addEventListener('keydown', function (e) {
        if (typing(e) || e.repeat || e.key !== 'F9' || e.ctrlKey || e.altKey || e.shiftKey || e.metaKey) return;
        e.preventDefault();
        var v = store.get(K_MODE) === 'fly' ? 'heroes' : 'fly';
        store.set(K_MODE, v);
        ctx.toast(v === 'fly' ? 'Fly camera' : 'Heroes UI');
      });
    }
  });
})();
