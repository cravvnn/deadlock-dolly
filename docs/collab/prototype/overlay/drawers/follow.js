/* Dolly overlay prototype - drawers/follow.js
 * Figma: Final drawers > Drawer / Follow 2185:11212 (400 x 412, one column).
 *   Section / Follow a player 2185:11214, rows 67:
 *     Row / Hero + reset (34, space-between): "Replay hero" + Dropdown 34 (hug, "Ivy (3)") | Toolbar button Quiet "Reset rig"
 *     15
 *     Row / Game HUD (18, gap 8): Checkbox "Show game HUD during replay" (off) + Info icon
 *   Section / Camera position 2185:11227, rows 123:
 *     Slider lines Distance 135 / Shoulder 34 / Height 0 (label 74, track 238, gap 10)
 *     15
 *     Button Secondary 34, fill: "Apply follow"
 *
 * Behaviour from the dev's draw_kara_drawer tab 1 (dolly_rail_drawers.cpp) and USER_GUIDE "Game Follow":
 *   - Replay hero lists the replay's players ("<Hero> (<entity index>)"); choosing one only picks the target.
 *   - Distance 0..400 (reset 135), Shoulder -150..150 (reset 34), Height -150..150 (reset 0), "%.0f";
 *     right-click a slider restores its default.
 *   - Apply follow starts the follow with the chosen hero and the three rig values.
 *   - Reset rig (dev "Restore rig", StopGameFollow) ends the follow override and puts the rig back to its
 *     defaults while keeping the selected hero; it is only enabled while a follow is active.
 *   - Hero, sliders and Apply follow are inert while the replay plays (Follow needs a paused replay) or while a bone
 *     preview is attached (store key 'bone.preview' from drawers/bone.js).
 *   - No grey detail text in the title row (Figma shows "Active" / "Follow rig"; removed from every section 12-10).
 *   - Show game HUD during replay is one shared game setting: the Camera drawer's "Game HUD" is the same switch in
 *     the dev's code (s.replay_show_hud), so both use the store key 'camera.gameHud' and stay in sync.
 * Follow settings are not part of Undo / Redo (USER_GUIDE: undo does not rewind Follow settings).
 *
 * Store keys owned here:
 *   follow      { active, target (player slot), distance, shoulder, height, applied: {target, distance, shoulder, height} | null }
 * Shared key: camera.gameHud (boolean, owned by drawers/camera.js; initialised here too if Camera is absent).
 * Other drawers may set follow.active = false (for example when a bone preview takes the camera).
 */
(function () {
  'use strict';
  var Dolly = window.Dolly;
  var store = Dolly.store;

  /* The checkbox box of this drawer: a 1 px #29292D rim (Figma Checkbox / Box 12 x 12). */
  (function () {
    if (document.getElementById('dr-follow')) return;
    var s = document.createElement('style');
    s.id = 'dr-follow';
    s.textContent = '';                                   /* Dec 18: the checkbox rim is the kit's now */
    (document.head || document.documentElement).appendChild(s);
  })();

  var RIG = [
    { key: 'distance', label: 'Distance', min: 0, max: 400, def: 135 },
    { key: 'shoulder', label: 'Shoulder', min: -150, max: 150, def: 34 },
    { key: 'height', label: 'Height', min: -150, max: 150, def: 0 }
  ];
  var HUD_KEY = 'camera.gameHud';   /* shared with the Camera drawer's "Game HUD" (same game setting in the dev's code) */

  /* Entity index shown after the hero name. Kara's Follow frame shows "Ivy (3)" for the second player. */
  function playerLabel(p) { return p.hero + ' (' + (p.slot + 1) + ')'; }
  function players() { return store.get('players') || []; }
  function findPlayer(slot) {
    var list = players();
    for (var i = 0; i < list.length; i++) if (list[i].slot === slot) return list[i];
    return null;
  }
  function playerOptions() { return players().map(function (p) { return { value: p.slot, label: playerLabel(p) }; }); }
  function follow() { return store.get('follow'); }
  function patchFollow(patch) { store.set('follow', Object.assign({}, follow(), patch)); }
  function replayOff() { var r = store.get('replay') || {}; return !!r.playing || r.paused === false; }
  /* Hero, rig sliders and Apply follow are inert while the replay plays or a bone preview holds the camera (dev: off =
   * !follow_available || playing || !paused || attach_preview). 'bone.preview' is owned by drawers/bone.js. */
  function inert() { return replayOff() || !!store.get('bone.preview'); }

  /* Default state = Kara's frame: following Ivy with the default rig, HUD off. */
  if (!store.get('follow')) {
    var ivy = null;
    players().forEach(function (p) { if (!ivy && p.hero === 'Ivy') ivy = p; });
    var start = ivy ? ivy.slot : (players()[0] ? players()[0].slot : null);
    store.set('follow', {
      active: start !== null, target: start, distance: 135, shoulder: 34, height: 0,
      applied: start !== null ? { target: start, distance: 135, shoulder: 34, height: 0 } : null
    });
  }
  if (store.get(HUD_KEY) === undefined) store.set(HUD_KEY, false);

  Dolly.registerDrawer({ id: 'follow', title: 'Follow', icon: 'follow', side: 'left', columns: 1 });

  /* ------------------------------------------------------------------ Follow a player */
  Dolly.registerSection({
    id: 'follow.follow-a-player', drawer: 'follow', column: 0, order: 0,
    title: 'Follow a player', info: null,
    render: function (body, ctx) {
      var k = ctx.kit;

      var hero = k.dropdown({
        title: 'Replay hero',
        options: playerOptions(),
        value: follow().target,
        onChange: function (v) { patchFollow({ target: v }); }
      });
      var reset = k.toolbarButton({
        label: 'Reset rig', icon: 'reset', tone: 'quiet',
        onClick: function () {
          var patch = { active: false, applied: null };
          RIG.forEach(function (r) { patch[r.key] = r.def; });
          patchFollow(patch);
          ctx.toast('Follow rig reset');
        }
      });
      var heroRow = k.row({ gap: 10, justify: 'between', align: 'center', height: 34 }, [
        k.field({ label: 'Replay hero', control: hero, gap: 10 }),
        reset
      ]);

      var hud = k.checkbox({
        label: 'Show game HUD during replay',
        checked: !!store.get(HUD_KEY),
        info: 'Applies to Follow and ordinary replay playback. Pause restores the previous HUD.',
        onChange: function (on) { store.set(HUD_KEY, on); }
      });
      hud.classList.add('follow-check');
      var hudRow = k.row({ gap: 8, align: 'center', height: 18 }, [hud]);

      body.appendChild(k.stack({ gap: 15 }, [heroRow, hudRow]));

      function sync() {
        var f = follow();
        var opts = playerOptions();
        hero.setOptions(opts, f.target);
        hero.setDisabled(inert() || !opts.length);
        reset.setDisabled(!f.active);
      }
      store.subscribe('follow', sync);
      store.subscribe('players', sync);
      store.subscribe('replay', sync);
      store.subscribe('bone.preview', sync);
      store.subscribe(HUD_KEY, function (v) { if (hud.getValue() !== !!v) hud.setValue(!!v); });
      sync();
    }
  });

  /* ------------------------------------------------------------------ Camera position */
  Dolly.registerSection({
    id: 'follow.camera-position', drawer: 'follow', column: 0, order: 1,
    title: 'Camera position', info: null,
    render: function (body, ctx) {
      var k = ctx.kit;

      var sliders = RIG.map(function (r) {
        return k.slider({
          label: r.label, min: r.min, max: r.max, step: 1, value: follow()[r.key], default: r.def,
          format: '%.0f', labelWidth: 74, trackWidth: 238,
          onChange: function (v) { var p = {}; p[r.key] = v; patchFollow(p); }
        });
      });

      var apply = k.button({
        label: 'Apply follow', type: 'secondary', size: 34, fill: true,
        onClick: function () {
          var f = follow();
          var p = findPlayer(f.target);
          if (!p) return;
          patchFollow({ active: true, applied: { target: f.target, distance: f.distance, shoulder: f.shoulder, height: f.height } });
          ctx.toast('Following ' + playerLabel(p));
        }
      });
      apply.style.flex = 'none';

      body.appendChild(k.stack({ gap: 15 }, [k.stack({ gap: 10 }, sliders), apply]));

      function sync() {
        var f = follow(), off = inert();
        RIG.forEach(function (r, i) {
          if (sliders[i].getValue() !== f[r.key]) sliders[i].setValue(f[r.key]);
          sliders[i].setDisabled(off);
        });
        apply.setDisabled(off || !findPlayer(f.target));
      }
      store.subscribe('follow', sync);
      store.subscribe('players', sync);
      store.subscribe('replay', sync);
      store.subscribe('bone.preview', sync);
      sync();
    }
  });
})();
