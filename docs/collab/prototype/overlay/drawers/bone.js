/* Dolly overlay prototype - drawers/bone.js
 * Figma: Final drawers > Drawer / Bone 2185:11238 (400 x 583, one column).
 *   Section / Bone camera 2185:11243, info, rows 127 (gap 15):
 *     Group / Target and point (gap 10):
 *       Row / Target (34, gap 10): Label 48 "Target" | one box, fill: hero icon 20, 8, "Ivy (2)", chevron | < >
 *       Row / Point  (34, gap 10): Label 48 "Point"  | Dropdown fill "Bone"
 *     Row / Attach, snap and reset (34, gap 8): Button Primary fill "Attach here" | Button Secondary hug "Snap" |
 *                                               Toolbar button Filled: reset icon + "Reset"
 *   Section / Frame the camera 2185:11266, info, rows 234 (gap 15):
 *     Checkbox "Lock vertical aim" (off)
 *     Group / Offsets (gap 10): Slider lines Forward 0.00, L/R 0.00, Up 0.00, Pitch 0.0 (label 74, track 238)
 *     Disclosure row "Rotation and transition" (collapsed)
 *     Slider line "Smooth" 0.00 s
 *     Disclosure row "Model visibility" (collapsed)
 *   The final frame draws both disclosures closed. Their contents follow the older Bone frame in the same file
 *   (Expanded / Rotation & transition 2136:9830, Expanded / Model visibility 2136:9863: indent 14, rows 10 apart),
 *   built from the final components (slider line label column ends at 74 so the tracks line up, Dropdown 34).
 *
 * Behaviour from the dev's draw_kara_drawer tab 2 (dolly_rail_drawers.cpp 2782-2934) and USER_GUIDE.md
 * "Attach a camera to a player":
 *   - Target lists "Free path" then the replay's players ("<Hero> (<index>)"). Free path = no attachment.
 *     The chevrons cycle through the players (dev "Cycle target"), wrapping round.
 *   - Point: Eyes / Weapon / Bone (dev "Bone Picker..."; the in-game picker is outside the drawer, the picked
 *     bone is "head", the guide's head-camera example).
 *   - Attach here previews the bone camera; the button then reads "Detach" in the secondary style (dev).
 *     Needs a target, a paused replay and Fly camera or an active Follow; attaching from Follow takes the camera over.
 *   - Snap calculates offsets that reproduce the current free-camera view (needs a target, Fly camera, not attached).
 *   - Reset (dev AttachReset) clears the attachment: target back to Free path, preview off, offsets 0.
 *   - Lock vertical aim: off without a target, for Eyes, while previewing or while the replay plays.
 *   - Forward / L/R / Up: range +-max(10, |value| + 10), "%.2f"; typed values may go past the track (the range
 *     widens). Pitch / Yaw / Roll +-180 "%.1f". Smooth 0..1 "%.2f s". Blend in 0..10 s (log1p track) "%.2f s".
 *     Right-click resets to 0. Ctrl fine, Shift fast, Alt snaps, click the value to type (kit slider).
 *   - Model visibility: Hide this hero, Visible-model spacing (Automatic clearance (experimental) / Exact offset).
 *
 * Store keys owned here:
 *   bone          { target (player slot, 0 = Free path), point, bone, lockAim, offsets {forward, lr, up, pitch, yaw,
 *                   roll}, blendIn, smooth, hide, clearance }   shot data: every committed change is undoable
 *   bone.preview  boolean, the live "Attach here" preview (not shot data, not undoable)
 * Reads: players, replay, camera.mode (Camera drawer), follow (Follow drawer; attaching sets follow.active false).
 * Each section only talks to the others through Dolly.store, so it works docked anywhere or floating.
 */
(function () {
  'use strict';
  var Dolly = window.Dolly;
  var store = Dolly.store;

  /* The checkbox box of this drawer: a 1 px #29292D rim (Figma Checkbox / Box 12 x 12). */
  (function () {
    if (document.getElementById('dr-bone')) return;
    var s = document.createElement('style');
    s.id = 'dr-bone';
    s.textContent = '';                                   /* Dec 18: the checkbox rim is the kit's now */
    (document.head || document.documentElement).appendChild(s);
  })();

  var K_BONE = 'bone';
  var K_PREVIEW = 'bone.preview';
  /* kAttachOffsetLimit is not in the handoff source; the prototype caps typed offsets here. */
  var OFFSET_LIMIT = 1000;
  var POINTS = ['Eyes', 'Weapon', 'Bone'];
  var CLEARANCE = ['Automatic clearance (experimental)', 'Exact offset'];
  var AXES = {
    forward: { key: 'forward', label: 'Forward', wide: true },
    lr: { key: 'lr', label: 'L/R', wide: true },
    up: { key: 'up', label: 'Up', wide: true },
    pitch: { key: 'pitch', label: 'Pitch' },
    yaw: { key: 'yaw', label: 'Yaw' },
    roll: { key: 'roll', label: 'Roll' }
  };
  /* Snap: mock "current free-camera view" offsets per point (forward, l/r, up, pitch). */
  var SNAP = { Eyes: [-35.5, 0, 8.25, -4], Weapon: [-22.75, 14.5, 6, -2.5], Bone: [-48, 10.25, 12.5, -6] };

  function zeroOffsets() { return { forward: 0, lr: 0, up: 0, pitch: 0, yaw: 0, roll: 0 }; }
  /* Default = Kara's frame: Ivy (2), point Bone (head), nothing locked, every offset 0, both disclosures closed. */
  if (store.get(K_BONE) === undefined) {
    var ivy = null;
    (store.get('players') || []).forEach(function (p) { if (!ivy && p.hero === 'Ivy') ivy = p; });
    store.set(K_BONE, {
      target: ivy ? ivy.slot : 0, point: 'Bone', bone: 'head', lockAim: false, offsets: zeroOffsets(),
      blendIn: 0, smooth: 0, hide: false, clearance: 'Exact offset'
    });
  }
  if (store.get(K_PREVIEW) === undefined) store.set(K_PREVIEW, false);

  function bone() { return store.get(K_BONE); }
  function preview() { return !!store.get(K_PREVIEW); }
  function commit(patch, label) {
    store.set(K_BONE, Object.assign({}, bone(), patch), { history: true, label: label || 'Bone camera' });
  }
  function players() { return store.get('players') || []; }
  function player(slot) {
    var list = players();
    for (var i = 0; i < list.length; i++) if (list[i].slot === slot) return list[i];
    return null;
  }
  function replayBusy() { var r = store.get('replay') || {}; return !!r.playing || r.paused === false; }
  function flying() { var m = store.get('camera.mode'); return m === undefined || m === 'fly'; }
  function following() { var f = store.get('follow'); return !!(f && f.active); }
  function pointText(b) { return b.point === 'Bone' ? b.bone : b.point; }
  function setPreview(on) { if (preview() !== on) store.set(K_PREVIEW, on); }
  function round2(v) { return Math.round(v * 100) / 100; }
  function sameOffsets(a, b) {
    for (var key in AXES) if (Object.prototype.hasOwnProperty.call(AXES, key) && a[key] !== b[key]) return false;
    return true;
  }

  function rangeFor(axis, v) {
    return axis.wide ? Math.min(OFFSET_LIMIT, Math.max(10, Math.abs(v) + 10)) : 180;
  }
  function setOffset(key, v) {
    var b = bone();
    if (b.offsets[key] === v) return;
    var o = Object.assign({}, b.offsets);
    o[key] = v;
    commit({ offsets: o }, 'Frame the camera');
  }

  /* Offset slider line (Overlay / Slider line). Drags commit on release, so one drag = one Undo step.
   * Local addition: typed Forward / L/R / Up values may go past the track; the range widens before the kit
   * clamps (the dev's unclamped entry). */
  function offsetSlider(k, axis, labelWidth) {
    var v0 = bone().offsets[axis.key];
    var range = rangeFor(axis, v0);
    var s = k.slider({
      label: axis.label, min: -range, max: range, step: axis.wide ? 0.01 : 0.1, value: v0, default: 0,
      format: axis.wide ? '%.2f' : '%.1f', labelWidth: labelWidth,
      onChange: function (v, phase) { if (phase !== 'drag') setOffset(axis.key, v); }
    });
    function setRange(r) { if (r !== range) { range = r; s.setRange(-r, r); } }
    if (axis.wide) {
      var widen = function (e) {
        var t = e.target;
        if (!t || !t.classList || !t.classList.contains('dk-entry')) return;
        if (e.type === 'keydown' && e.key !== 'Enter') return;
        var v = parseFloat(String(t.value).replace(',', '.'));
        if (!isFinite(v)) return;
        var r = rangeFor(axis, k.clamp(v, -OFFSET_LIMIT, OFFSET_LIMIT));
        if (r > range) setRange(r);
      };
      s.addEventListener('keydown', widen, true);   // capture: runs before the kit's own Enter handler
      s.addEventListener('blur', widen, true);
    }
    s.sync = function () {
      var v = bone().offsets[axis.key];
      setRange(rangeFor(axis, v));
      if (s.getValue() !== v) s.setValue(v);
    };
    return s;
  }

  function hug(el) { el.style.alignSelf = 'flex-start'; return el; }
  function fixedLabel(k, text, width) { var l = k.label(text, { width: width }); l.style.flex = 'none'; return l; }

  Dolly.registerDrawer({ id: 'bone', title: 'Bone', icon: 'bone', side: 'left', columns: 1 });

  /* ------------------------------------------------------------------ Bone camera */
  Dolly.registerSection({
    id: 'bone.bone-camera', drawer: 'bone', column: 0, order: 0,
    title: 'Bone camera', info: 'Choose a player, pick an attachment point, then frame the camera.',
    render: function (body, ctx) {
      var k = ctx.kit;

      function targetOptions() {
        return [{ value: 0, label: 'Free path' }].concat(players().map(function (p) {
          return { value: p.slot, label: p.label, icon: p.icon };
        }));
      }
      function setTarget(slot) {
        if (bone().target === slot) return;
        if (!slot) setPreview(false);
        commit({ target: slot }, 'Bone target');
      }
      function cycleTarget(dir) {
        var list = players();
        if (!list.length) return;
        var i = -1, cur = bone().target;
        list.forEach(function (p, j) { if (p.slot === cur) i = j; });
        var j = i < 0 ? (dir > 0 ? 0 : list.length - 1) : (i + dir + list.length) % list.length;
        setTarget(list[j].slot);
      }

      var target = k.dropdown({
        title: 'Target', options: targetOptions(), value: bone().target, menuWidth: 300,   // the list is as wide as the whole box, inside its rim
        onChange: function (v) { setTarget(v); }
      });
      var targetBox = k.joined({
        control: target, fill: true, titles: ['Previous target', 'Next target'],
        onPrev: function () { cycleTarget(-1); }, onNext: function () { cycleTarget(1); }
      });
      var point = k.dropdown({
        title: 'Point', options: POINTS, value: bone().point, width: 'fill',
        onChange: function (v) {
          commit({ point: v }, 'Attach point');
          if (v === 'Bone') ctx.toast('Bone: ' + bone().bone);
        }
      });

      var attach = k.button({
        label: 'Attach here', type: 'primary', width: 'fill',
        onClick: function () {
          var b = bone(), p = player(b.target);
          if (preview()) { setPreview(false); ctx.toast('Detached'); return; }
          var f = store.get('follow');
          if (f && f.active) store.set('follow', Object.assign({}, f, { active: false }));   // the bone preview takes the camera
          setPreview(true);
          ctx.toast('Attached to ' + (p ? p.label : 'player') + ' \u00b7 ' + pointText(b));
        }
      });
      var snap = k.button({
        label: 'Snap', type: 'secondary',
        onClick: function () {
          var b = bone(), row = SNAP[b.point] || SNAP.Eyes;
          var o = Object.assign({}, b.offsets, {
            forward: row[0], lr: round2(row[1] + (b.target % 3) * 1.5), up: row[2], pitch: row[3]
          });
          if (!sameOffsets(o, b.offsets)) commit({ offsets: o }, 'Snap');
          ctx.toast('Offsets snapped to your view');
        }
      });
      var reset = k.toolbarButton({
        label: 'Reset', icon: 'reset', tone: 'filled',
        onClick: function () {
          var b = bone();
          setPreview(false);
          if (b.target !== 0 || b.lockAim || !sameOffsets(b.offsets, zeroOffsets())) {
            commit({ target: 0, lockAim: false, offsets: zeroOffsets() }, 'Reset bone camera');
          }
          ctx.toast('Bone camera reset');
        }
      });

      body.appendChild(k.stack({ gap: 15 }, [
        k.stack({ gap: 10 }, [
          k.row({ gap: 10, height: 34 }, [fixedLabel(k, 'Target', 48), targetBox]),
          k.row({ gap: 10, height: 34 }, [fixedLabel(k, 'Point', 48), point])
        ]),
        k.row({ gap: 8, height: 34 }, [attach, snap, reset])
      ]));

      function sync() {
        var b = bone(), on = preview(), hasTarget = b.target > 0, busy = replayBusy();
        target.setOptions(targetOptions(), b.target);
        if (point.getValue() !== b.point) point.setValue(b.point);
        attach.setLabel(on ? 'Detach' : 'Attach here');
        attach.classList.toggle('dk-btn--primary', !on);
        attach.classList.toggle('dk-btn--secondary', on);
        attach.setDisabled(!hasTarget || busy || (!on && !flying() && !following()));
        snap.setDisabled(!hasTarget || on || busy || !flying());
      }
      [K_BONE, K_PREVIEW, 'players', 'replay', 'camera.mode', 'follow'].forEach(function (key) { store.subscribe(key, sync); });
      sync();
    }
  });

  /* ------------------------------------------------------------------ Frame the camera */
  Dolly.registerSection({
    id: 'bone.frame-the-camera', drawer: 'bone', column: 0, order: 1,
    title: 'Frame the camera', info: 'Drag to adjust; click a value to type.',
    render: function (body, ctx) {
      var k = ctx.kit;
      var sliders = [];

      var aim = hug(k.checkbox({
        label: 'Lock vertical aim', checked: bone().lockAim,
        onChange: function (on) { commit({ lockAim: on }, 'Lock vertical aim'); }
      }));
      aim.classList.add('bone-check');

      var main = ['forward', 'lr', 'up', 'pitch'].map(function (key) { var s = offsetSlider(k, AXES[key], 74); sliders.push(s); return s; });

      /* Rotation and transition: Yaw, Roll, Blend in, indented 14 (label column 60 so every track starts at 74). */
      var blend = null;
      var rotation = k.disclosure({
        label: 'Rotation and transition', gap: 15,
        content: function () {
          var yaw = offsetSlider(k, AXES.yaw, 60), roll = offsetSlider(k, AXES.roll, 60);
          sliders.push(yaw, roll);
          blend = k.slider({
            label: 'Blend in', min: 0, max: 10, step: 0.01, value: bone().blendIn, default: 0, format: '%.2f s',
            map: 'log1p', labelWidth: 60,
            onChange: function (v, phase) { if (phase !== 'drag' && v !== bone().blendIn) commit({ blendIn: v }, 'Blend in'); }
          });
          var box = k.stack({ gap: 10 }, [yaw, roll, blend]);
          box.style.paddingLeft = '14px';
          return box;
        }
      });

      var smooth = k.slider({
        label: 'Smooth', min: 0, max: 1, step: 0.01, value: bone().smooth, default: 0, format: '%.2f s', labelWidth: 74,
        onChange: function (v, phase) { if (phase !== 'drag' && v !== bone().smooth) commit({ smooth: v }, 'Smooth'); }
      });

      /* Model visibility: Hide this hero, Visible-model spacing + info, clearance dropdown, indented 14. */
      var hide = null, clearance = null;
      var visibility = k.disclosure({
        label: 'Model visibility', gap: 15,
        content: function () {
          hide = hug(k.checkbox({
            label: 'Hide this hero', checked: bone().hide,
            onChange: function (on) { commit({ hide: on }, 'Hide this hero'); }
          }));
          hide.classList.add('bone-check');
          clearance = k.dropdown({
            title: 'Visible-model spacing', options: CLEARANCE, value: bone().clearance, width: 'fill',
            onChange: function (v) { commit({ clearance: v }, 'Visible-model spacing'); }
          });
          var box = k.stack({ gap: 10 }, [
            hide,
            k.row({ gap: 6, height: 18 }, [k.label('Visible-model spacing'),
              k.infoIcon('Automatic clearance is experimental; animated arms or clothing may cross the view.')]),
            k.row({ height: 34 }, [clearance])
          ]);
          box.style.paddingLeft = '14px';
          return box;
        }
      });

      body.appendChild(k.stack({ gap: 15 }, [
        aim,
        k.stack({ gap: 10 }, main),
        rotation,
        smooth,
        visibility
      ]));

      function sync() {
        var b = bone();
        aim.setValue(b.lockAim);
        aim.setDisabled(!(b.target > 0) || b.point === 'Eyes' || preview() || replayBusy());
        sliders.forEach(function (s) { s.sync(); });
        if (blend && blend.getValue() !== b.blendIn) blend.setValue(b.blendIn);
        if (smooth.getValue() !== b.smooth) smooth.setValue(b.smooth);
        if (hide) hide.setValue(b.hide);
        if (clearance && clearance.getValue() !== b.clearance) clearance.setValue(b.clearance);
      }
      [K_BONE, K_PREVIEW, 'replay'].forEach(function (key) { store.subscribe(key, sync); });
      sync();
    }
  });
})();
