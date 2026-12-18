/* Dolly overlay prototype - drawers/look.js
 * Figma: Final drawers > Drawer / Look, version 2, 3077:6607 (810 x 644, two columns).
 *   Column / Left:  Section / Depth of field (rows 226), Section / Citadel DOF (rows 84: checkbox, two one-line sliders)
 *   Column / Right: Section / Particles (rows 176: checkbox, presets, the rest), Section / Scene appearance (rows 133),
 *                   Section / Debug view (rows 34)
 *   The grey detail at the right of a section title ("Dolly lens", "Game engine", "Session only") is left out on purpose.
 * Layout, labels, sizes and states are the designer's Figma. Behaviour (ranges, formats, resets, option lists, when a control
 * is greyed) is the dev's tab 3 in dolly_rail_drawers.cpp (2935-3125) and USER_GUIDE.md "Depth of field":
 *   - Depth of field fields: drag 1 per px (Ground tilt 0.01), "%.2f", unclamped, right-click resets to -100 / 0 / 180 /
 *     2000 / 0.5. Greyed while Enable lens DOF is off; it counts as off when all four ranges are 0, and turning it on
 *     again starts from the default ranges (edits are kept otherwise). Focus overrides opens the four override fields.
 *   - Enabling either DOF mode switches off the other (store keys 'look.depthOfField' / 'look.citadelDof').
 *   - Citadel DOF: Sensor size 0.5-3 "%.2f" reset 1; Focus distance 0-10000 "%.0f in" log1p reset 200. Both are greyed
 *     until Enable Citadel DOF is on (version 2).
 *   - Particles: presets Confetti / Frozen flakes / Crystals; Height 100-1500 "%.0f u" (no reset);
 *     Intensity 0.25-3 "%.2fx" log, reset 1; everything under Enable particles is greyed while it is off.
 *   - Both DOF sections are greyed while the replay plays (or is not paused) or there are no saved cameras.
 *     Scene appearance and Debug view are disabled while the replay plays or a recording locks cameras.
 * Each section reads and writes its own store key, so it works the same in any drawer, column or floating panel.
 */
(function () {
  'use strict';
  var Dolly = window.Dolly;
  var store = Dolly.store;
  var k = Dolly.kit;

  var K_DOF = 'look.depthOfField', K_CIT = 'look.citadelDof', K_PART = 'look.particles', K_SCENE = 'look.scene', K_DEBUG = 'look.debugView';
  var DOF_DEFAULTS = { nearBlurry: -100, nearCrisp: 0, farCrisp: 180, farBlurry: 2000,
    overrideNearBlurry: -100, overrideNearCrisp: 0, overrideFarCrisp: 180, overrideFarBlurry: 2000, groundTilt: 0.5 };
  var RANGE_KEYS = ['nearBlurry', 'nearCrisp', 'farCrisp', 'farBlurry'];
  var PRESETS = ['Confetti', 'Frozen flakes', 'Crystals'];
  /* Same labels and order as dolly/debug_view.py DEBUG_VIEW_OPTIONS (dolly_rail_drawers.cpp 3093-3106). */
  var DEBUG_VIEWS = ['Normal', 'Albedo', 'Normals', 'Roughness', 'Lighting complexity', 'Fullbright', 'Wireframe', 'Objects',
    'Materials', 'Detail levels (LOD)', 'Visibility grid', 'Particle overlays'];

  /* A slider that waits for its checkbox: the whole line at 40 %, its colours unchanged (Figma: Slider line, opacity 0.4). */
  var CSS = [
    '.dl-section[data-section-id="look.citadel-dof"] + .dl-divider.is-end { opacity: 0; }',      /* Figma has no line under the shorter left column */
    '.look-line.dk-slider.is-disabled { opacity: .4; }',
    '.look-line.dk-slider.is-disabled .dk-slider__label { color: var(--c-text-label); }',
    '.look-line.dk-slider.is-disabled .dk-slider__value { color: var(--c-text); }',
    '.look-line.dk-slider.is-disabled .dk-slider__track { opacity: 1; }'
  ].join('\n');
  (function injectStyle() {
    if (document.getElementById('dr-look')) return;
    var s = document.createElement('style');
    s.id = 'dr-look';
    s.textContent = CSS;
    (document.head || document.documentElement).appendChild(s);
  })();
  function check(o) { var c = k.checkbox(o); c.classList.add('look-check'); return c; }
  function line(o) { var s = k.slider(o); s.classList.add('look-line'); return s; }

  function assign(a, b) { return Object.assign({}, a, b); }
  function init(key, value) { if (store.get(key) === undefined) store.set(key, value); }
  function patch(key, p) { store.set(key, assign(store.get(key), p)); }
  function one(key, value) { var o = {}; o[key] = value; return o; }

  init(K_DOF, assign({ enabled: true, overridesOpen: false }, DOF_DEFAULTS));
  init(K_CIT, { enabled: false, sensor: 1, focus: 200 });
  init(K_PART, { preset: 'Confetti', enabled: true, height: 250, intensity: 1, despawn: false });
  init(K_SCENE, { glow: false, healthBars: false, opacityFix: false });
  init(K_DEBUG, 'Normal');

  /* Shared replay state (Camera / Export drawers write these). */
  var IDLE = { '': 1, idle: 1, done: 1, finished: 1, stopped: 1, complete: 1, completed: 1, cancelled: 1, canceled: 1, failed: 1, error: 1 };
  function replayBusy() {
    var r = store.get('replay') || {};
    return !!r.playing || r.paused === false;
  }
  function noCameras() { var c = store.get('cameras'); return !c || !c.length; }
  function recordingLocked() { var r = store.get('recording'); return !!(r && r.state && !IDLE[r.state]); }
  function watch(keys, fn) { keys.forEach(function (key) { store.subscribe(key, fn); }); fn(); }

  /* Greyed look for elements the kit has no disabled state for (caption, disclosure row): the kit's 50 %. */
  function grey(el, on) {
    el.style.opacity = on ? '0.5' : '';
    el.style.pointerEvents = on ? 'none' : '';
  }
  /* Checkboxes hug their label in Figma (click area too), so they never stretch in a column stack. */
  function hug(el) { el.style.alignSelf = 'flex-start'; return el; }

  Dolly.registerDrawer({ id: 'look', title: 'Look', icon: 'look', side: 'left', columns: 2 });

  /* ------------------------------------------------------------------ Depth of field
   * Rows (V 15): Enable lens DOF | Group / Focus ranges (V 10: caption, rows V 15 of two 172 fields 16 apart) | Focus overrides */
  Dolly.registerSection({
    id: 'look.depth-of-field', drawer: 'look', column: 0, order: 0,
    title: 'Depth of field', info: 'Ctrl: fine | Shift: fast | Alt: snap | Click: type. Changes save to Effects at the playhead.',
    render: function (body) {
      var fields = {}, labels = [];
      function st() { return store.get(K_DOF); }

      /* Field / <name>: label (64 or 58 wide, #A6A6A6) 10 px before a Drag field (98 or 104 wide). */
      function field(key, label, labelWidth, fieldWidth) {
        var nf = k.numberField({
          value: st()[key], step: key === 'groundTilt' ? 0.01 : 1, precision: 2, default: DOF_DEFAULTS[key],
          width: fieldWidth, title: label,
          onChange: function (v, phase) {
            var next = assign(st(), one(key, v));
            /* Enable lens DOF counts as on only while a focus range is non-zero (dolly_rail_drawers.cpp 2985). */
            if (phase !== 'drag' && RANGE_KEYS.indexOf(key) >= 0 && RANGE_KEYS.every(function (r) { return next[r] === 0; })) next.enabled = false;
            store.set(K_DOF, next);
          }
        });
        fields[key] = nf;
        var f = k.field({ label: label, control: nf, gap: 10, labelWidth: labelWidth });
        labels.push(f.label);
        return f;
      }
      function pair(a, la, b, lb) {
        return k.row({ gap: 16 }, [field(a, la, 64, 98), field(b, lb, 58, 104)]);
      }

      var enable = hug(check({ label: 'Enable lens DOF', checked: st().enabled, onChange: setEnabled }));
      var caption = k.label('Focus ranges', { tone: 'muted' });
      var ranges = k.stack({ gap: 10 }, [
        caption,
        k.stack({ gap: 15 }, [
          pair('nearBlurry', 'Near blurry', 'farCrisp', 'Far crisp'),
          pair('nearCrisp', 'Near crisp', 'farBlurry', 'Far blurry'),
          k.row([field('groundTilt', 'Ground tilt', 64, 98)])
        ])
      ]);
      /* Focus overrides (dev: dof[6..9]); the open state is not drawn in Figma, so it reuses the Focus ranges rows. */
      var overrides = k.disclosure({
        label: 'Focus overrides', open: st().overridesOpen, gap: 15,
        content: function () {
          var box = k.stack({ gap: 15 }, [
            pair('overrideNearBlurry', 'Near blurry', 'overrideFarCrisp', 'Far crisp'),
            pair('overrideNearCrisp', 'Near crisp', 'overrideFarBlurry', 'Far blurry')
          ]);
          setTimeout(sync, 0);
          return box;
        },
        onToggle: function (open) { patch(K_DOF, { overridesOpen: open }); }
      });
      body.appendChild(k.stack({ gap: 15 }, [enable, ranges, overrides]));

      function setEnabled(on) {
        var next = assign(st(), { enabled: on });
        /* Turning it on starts from the default ranges when they were all cleared; edits are kept otherwise. */
        if (on && RANGE_KEYS.every(function (r) { return next[r] === 0; })) RANGE_KEYS.forEach(function (r) { next[r] = DOF_DEFAULTS[r]; });
        store.set(K_DOF, next);
        /* Enabling either DOF mode switches off the other (USER_GUIDE, Depth of field). */
        if (on && store.get(K_CIT).enabled) patch(K_CIT, { enabled: false });
      }
      function sync() {
        var s = st();
        var off = replayBusy() || noCameras();
        var fieldsOff = off || !s.enabled;
        enable.setValue(s.enabled);
        enable.setDisabled(off);
        grey(caption, fieldsOff);
        labels.forEach(function (l) { grey(l, fieldsOff); });
        Object.keys(fields).forEach(function (key) { fields[key].setValue(s[key]); fields[key].setDisabled(fieldsOff); });
        if (overrides.isOpen() !== !!s.overridesOpen) overrides.setOpen(s.overridesOpen);
        overrides.row.disabled = fieldsOff;
        grey(overrides.row, fieldsOff);
      }
      watch([K_DOF, 'replay', 'cameras'], sync);
      /* The other DOF mode was switched on: this one goes off. */
      store.subscribe(K_CIT, function (c, prev) { if (c.enabled && !(prev && prev.enabled) && st().enabled) patch(K_DOF, { enabled: false }); });
    }
  });

  /* ------------------------------------------------------------------ Citadel DOF
   * Rows (V 15): Enable Citadel DOF | Slider line / Sensor size | Slider line / Focus distance
   * Slider line: label 96 + 10 = track at 106, value right-aligned. The track is 198, not Figma's 206: "10000 in" is
   * 52 wide and would not fit in the 48 that 206 leaves. */
  Dolly.registerSection({
    id: 'look.citadel-dof', drawer: 'look', column: 0, order: 1,
    title: 'Citadel DOF', info: 'Changes save to Effects at the playhead.',
    render: function (body) {
      function st() { return store.get(K_CIT); }
      var enable = hug(check({ label: 'Enable Citadel DOF', checked: st().enabled, onChange: function (on) {
        patch(K_CIT, { enabled: on });
        if (on && store.get(K_DOF).enabled) patch(K_DOF, { enabled: false });
      } }));
      var sensor = line({ label: 'Sensor size', min: 0.5, max: 3, step: 0.01, value: st().sensor, default: 1, format: '%.2f',
        labelWidth: 106, trackWidth: 198, onChange: function (v) { patch(K_CIT, { sensor: v }); } });
      var focus = line({ label: 'Focus distance', min: 0, max: 10000, step: 1, value: st().focus, default: 200, format: '%.0f in',
        map: 'log1p', labelWidth: 106, trackWidth: 198, onChange: function (v) { patch(K_CIT, { focus: v }); } });
      body.appendChild(k.stack({ gap: 15 }, [enable, sensor, focus]));

      function sync() {
        var s = st(), off = replayBusy() || noCameras();
        enable.setValue(s.enabled);
        sensor.setValue(s.sensor);
        focus.setValue(s.focus);
        enable.setDisabled(off);
        sensor.setDisabled(off || !s.enabled);
        focus.setDisabled(off || !s.enabled);
      }
      watch([K_CIT, 'replay', 'cameras'], sync);
      store.subscribe(K_DOF, function (d, prev) { if (d.enabled && !(prev && prev.enabled) && st().enabled) patch(K_CIT, { enabled: false }); });
    }
  });

  /* ------------------------------------------------------------------ Particles
   * Rows (V 20): Enable particles | Segmented 360 | Group / Particles (V 15): Height, Intensity, Despawn on ground
   * Slider line: label 49 + 37 gap = track at 86, value right-aligned. The track is 228, not Figma's 238: "1500 u" is
   * 41 wide and would not fit in the 36 that 238 leaves. */
  Dolly.registerSection({
    id: 'look.particles', drawer: 'look', column: 1, order: 2,
    title: 'Particles', info: 'Follows the rendered camera and game time.',
    render: function (body) {
      function st() { return store.get(K_PART); }
      var presets = k.segmented({ options: PRESETS, value: st().preset, title: 'Particles preset',
        onChange: function (v) { patch(K_PART, { preset: v }); } });
      var enable = hug(check({ label: 'Enable particles', checked: st().enabled, onChange: function (on) { patch(K_PART, { enabled: on }); } }));
      var height = line({ label: 'Height', min: 100, max: 1500, step: 1, value: st().height, format: '%.0f u',
        labelWidth: 86, trackWidth: 228, onChange: function (v) { patch(K_PART, { height: v }); } });
      var intensity = line({ label: 'Intensity', min: 0.25, max: 3, step: 0.01, value: st().intensity, default: 1, format: '%.2fx',
        map: 'log', labelWidth: 86, trackWidth: 228, onChange: function (v) { patch(K_PART, { intensity: v }); } });
      var despawn = hug(check({ label: 'Despawn on ground', checked: st().despawn, onChange: function (on) { patch(K_PART, { despawn: on }); } }));
      body.appendChild(k.stack({ gap: 20 }, [enable, presets, k.stack({ gap: 15 }, [height, intensity, despawn])]));

      function sync() {
        var s = st();
        presets.setValue(s.preset);
        enable.setValue(s.enabled);
        height.setValue(s.height);
        intensity.setValue(s.intensity);
        despawn.setValue(s.despawn);
        presets.setDisabled(!s.enabled);
        height.setDisabled(!s.enabled);
        intensity.setDisabled(!s.enabled);
        despawn.setDisabled(!s.enabled);
      }
      watch([K_PART], sync);
    }
  });

  /* ------------------------------------------------------------------ Scene appearance
   * Rows (V 15): Group / Scene toggles (V 15, three checkboxes) | Button / Clear stuck effects (Secondary 34, 360) */
  Dolly.registerSection({
    id: 'look.scene-appearance', drawer: 'look', column: 1, order: 3,
    title: 'Scene appearance', info: null,
    render: function (body, ctx) {
      function st() { return store.get(K_SCENE); }
      function toggle(key, label) {
        return hug(check({ label: label, checked: st()[key], onChange: function (on) { patch(K_SCENE, one(key, on)); } }));
      }
      var glow = toggle('glow', 'Hide Citadel glow');
      var bars = toggle('healthBars', 'Hide floating health bars');
      var fix = toggle('opacityFix', 'Near player opacity fix');
      var clear = k.button({ label: 'Clear stuck effects', type: 'secondary', fill: true,
        onClick: function () { ctx.toast('Stuck effects cleared'); } });
      body.appendChild(k.stack({ gap: 15 }, [k.stack({ gap: 15 }, [glow, bars, fix]), clear]));

      function sync() {
        var s = st(), off = replayBusy() || recordingLocked();
        glow.setValue(s.glow); bars.setValue(s.healthBars); fix.setValue(s.opacityFix);
        glow.setDisabled(off); bars.setDisabled(off); fix.setDisabled(off);
        clear.setDisabled(off);
      }
      watch([K_SCENE, 'replay', 'recording'], sync);
    }
  });

  /* ------------------------------------------------------------------ Debug view
   * Rows: Dropdown / Debug view (Size 34, full width, "Normal") */
  Dolly.registerSection({
    id: 'look.debug-view', drawer: 'look', column: 1, order: 4,
    title: 'Debug view',
    info: 'Live rendering overlay for inspecting the replay; stays active during playback and export. Visibility grid and Particle overlays make the game and exports very slow; Dolly pauses them while seeking. Not saved in shots or settings, and resets to Normal when the session ends.',
    render: function (body) {
      var view = k.dropdown({ options: DEBUG_VIEWS, value: store.get(K_DEBUG), width: '100%', title: 'Debug view',
        onChange: function (v) { store.set(K_DEBUG, v); } });
      body.appendChild(view);

      function sync() {
        view.setValue(store.get(K_DEBUG));
        view.setDisabled(replayBusy() || recordingLocked());
      }
      watch([K_DEBUG, 'replay', 'recording'], sync);
    }
  });
})();
