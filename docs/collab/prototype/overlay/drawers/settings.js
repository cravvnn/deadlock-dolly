/* Dolly overlay prototype - drawers/settings.js
 * Figma: Drawer / Settings 2499:1411, Edge=Top (Replay, top right) and Edge=Right (Stage, right edge): one section
 * "Viewport gizmos", no info icon, rows 25 under the title (gap 15):
 *   Group / Sizes (gap 10): Slider lines "3D gizmos and rings" 100 %, "Bone dots and IK" 100 %
 *     (label 122, 10, track 174, 10, value 44 right)
 *   Group / Options (gap 10): Checkbox "Constant screen-space size" (off), Checkbox "Shape rig bone controls" (off);
 *     box 5 label, rim #666972
 *   Row / Reset defaults (34, right): quiet text button #8B8B93
 * The frame gives no slider range: 25 to 250 % puts the thumb at 100 % on a third of the track, as drawn.
 *
 * Store keys owned here (both layouts show the same section, so the same values):
 *   settings.gizmos   { gizmoSize (%), boneSize (%), constantSize, shapeControls }
 */
(function () {
  'use strict';
  var Dolly = window.Dolly;
  var store = Dolly.store;

  var KEY = 'settings.gizmos';
  var SIZE = { min: 25, max: 250 };
  function defaults() { return { gizmoSize: 100, boneSize: 100, constantSize: false, shapeControls: false }; }
  if (store.get(KEY) === undefined) store.set(KEY, defaults());
  function get() { return store.get(KEY); }
  function patch(key, v) {
    if (get()[key] === v) return;
    var p = {};
    p[key] = v;
    store.set(KEY, Object.assign({}, get(), p));
  }

  (function () {
    if (document.getElementById('dr-settings')) return;
    var s = document.createElement('style');
    s.id = 'dr-settings';
    s.textContent = [
      '.settings-rows { padding-top: 5px; }',                                   /* 25 under the title, the engine gives 20 */
      /* Figma: #29292D; on the side edge the last divider lies on the card's own edge and stays quiet */
      '.dl-drawer[data-drawer="settings"] .dl-divider:not(.is-end), .dl-stage:not(.dl-mode-stage) .dl-drawer[data-drawer="settings"] .dl-divider { background: var(--c-field-border); }',
      '.settings-check { gap: 5px; align-self: flex-start; }',
      '.settings-reset { color: var(--c-text-muted); }',
      '@media (hover: hover) and (pointer: fine) { .settings-reset.dk-btn--quiet:is(:hover, .is-hover):not(:disabled) { color: var(--c-text); } }'
    ].join('\n');
    (document.head || document.documentElement).appendChild(s);
  })();

  /* Rail icon, Figma: Icon / Settings, 23 px. The kit still has the older 20 px glyph and keeps its icon table to itself, so
   * the drawer is registered with an element (the 16 px form the Move to list shows) and kit.icon draws the 23 px form for
   * the rail, as drawers/fx.js does. When the kit's own 'settings' is 23 px wide this steps aside. */
  var ICON = 'settings';
  (function () {
    var kit = Dolly.kit, kitIcon = kit.icon, GLYPH = '<circle cx="11.5" cy="11.5" r="2.4"/><circle cx="11.5" cy="11.5" r="5.7"/><path stroke-linecap="butt" d="M18.2 12H21M16.38 16.38L18.36 18.36M12 18.2V21M7.62 16.38L5.64 18.36M5.8 12H3M7.62 7.62L5.64 5.64M12 5.8V3M16.38 7.62L18.36 5.64"/>';
    if (kitIcon('settings').getAttribute('width') !== '20') return;
    function drawn(size) {
      var svg = kitIcon('settings', { size: size });
      svg.setAttribute('viewBox', '0 0 23 23');
      svg.innerHTML = '<g stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round">' + GLYPH + '</g>';
      return svg;
    }
    var el = ICON = kit.h('span', { 'class': 'dk-menu__glyph' }, [drawn(16)]);
    kit.icon = function (n, o) { return n === el ? drawn((o && o.size) || 23) : kitIcon(n, o); };
  })();
  Dolly.registerDrawer({ id: 'settings', title: 'Settings', icon: ICON, side: 'right', columns: 1, modes: ['replay', 'stage'] });

  Dolly.registerSection({
    id: 'settings.settings', drawer: 'settings', column: 0, order: 0,
    title: 'Viewport gizmos', info: null,
    render: function (body, ctx) {
      var k = ctx.kit;

      function size(label, key) {
        return k.slider({
          label: label, min: SIZE.min, max: SIZE.max, step: 1, value: get()[key], default: 100,
          format: '%.0f %', labelWidth: 132, trackWidth: 174,
          onChange: function (v) { patch(key, v); }
        });
      }
      function option(label, key) {
        var c = k.checkbox({ label: label, checked: get()[key], onChange: function (on) { patch(key, on); } });
        c.classList.add('settings-check');
        return c;
      }
      var controls = {
        gizmoSize: size('3D gizmos and rings', 'gizmoSize'),
        boneSize: size('Bone dots and IK', 'boneSize'),
        constantSize: option('Constant screen-space size', 'constantSize'),
        shapeControls: option('Shape rig bone controls', 'shapeControls')
      };
      var reset = k.button({ label: 'Reset defaults', type: 'quiet', onClick: function () { store.set(KEY, defaults()); } });
      reset.classList.add('settings-reset');

      var rows = k.stack({ gap: 15 }, [
        k.stack({ gap: 10 }, [controls.gizmoSize, controls.boneSize]),
        k.stack({ gap: 10 }, [controls.constantSize, controls.shapeControls]),
        k.row({ justify: 'flex-end', height: 34 }, [reset])
      ]);
      rows.classList.add('settings-rows');
      body.appendChild(rows);

      function sync() {
        var v = get();
        Object.keys(controls).forEach(function (key) { if (controls[key].getValue() !== v[key]) controls[key].setValue(v[key]); });
      }
      store.subscribe(KEY, sync);
      sync();
    }
  });
})();
