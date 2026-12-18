/* Dolly overlay prototype - drawers/weather.js
 * The Weather drawer (Stage layout, left edge), after the Figma frames of Dec 17 (Drawer / Weather 2637:8501): a title
 * row, four tabs (Conditions, Sky and fog, Ground and lens, Particles) and the sections of the tab under them.
 *
 * Every titled block is a section of its own (it can be dragged, popped out, collapsed, hidden). The tab is an
 * attribute on the drawer (data-wx-tab) and a style sheet built here hides the sections of the other tabs while they
 * are docked in this drawer. A section that was popped out or moved to another drawer is always there.
 *   weather.weather        the title and the tabs; on Conditions also Preset, Quality, Intensity, Build-up
 *   weather.wind, weather.precipitation                    Conditions
 *   weather.fog, weather.sky                               Sky and fog
 *   weather.ground, weather.lens                           Ground and lens
 *   weather.particles                                      Particles
 *
 * Store 'weather' { tab, preset, detail, intensity, buildup, gusts, direction, speed, wakes, size, density, coating,
 * tracks, wetness, ceiling, effects, lens: { on, amount, drop, motion, slide, trails, refraction, softness },
 * fog: { color, opacity, start, end, indoors }, sky: { image, yaw, exposure, tint, lockSun },
 * particles: { preset, enabled, height, intensity, despawn } }. A slider drag is one Undo step.
 * With the Off preset the rows that depend on the weather are disabled; fog, sky, lens and particles work on their own.
 */
(function () {
  'use strict';
  var Dolly = window.Dolly;
  var k = Dolly.kit, h = k.h, store = Dolly.store;
  var KEY = 'weather', DRAWER = 'weather', HEAD = 'weather.weather';
  var LW = 74, TRACK = 212, FIELD = 286;        /* label 64 + 10, the slider track, a field from the label to the right edge */
  var PITCH = 41;                               /* from one section to the next in the engine: 20 + 1 px divider + 20 */

  var PRESETS = ['Off', 'Light snow', 'Blizzard', 'Rain storm', 'Sandstorm', 'Dust haze', 'Ground fog', 'Ash'];
  var NO_TRACKS = { 'Off': 1, 'Rain storm': 1, 'Ground fog': 1 };
  var SKIES = ['Map default', 'Clear Noon', 'Sunset Dusk', 'Overcast', 'Starry Night'];
  var SUN_YAW = 135;                            /* where the sun of the map stands: Align to sun turns the sky there */
  var FOG = { color: '#B8C7DB', opacity: 35, start: 200, end: 4000, indoors: false };
  var SKY = { image: 'Sunset Dusk', yaw: 0, exposure: 1, tint: '#FFFFFF', lockSun: false };

  var TABS = [
    { value: 'conditions', label: 'Conditions', sections: ['weather.wind', 'weather.precipitation'] },
    { value: 'sky', label: 'Sky and fog', sections: ['weather.fog', 'weather.sky'] },
    { value: 'ground', label: 'Ground and lens', sections: ['weather.ground', 'weather.lens'] },
    { value: 'particles', label: 'Particles', sections: ['weather.particles'] }
  ];
  var TABBED = [];
  TABS.forEach(function (t) { TABBED = TABBED.concat(t.sections); });

  function copy(o) { return JSON.parse(JSON.stringify(o)); }
  if (!store.get(KEY)) {
    store.set(KEY, { tab: 'conditions', preset: 'Dust haze', detail: 'Standard', intensity: 1, buildup: 0, gusts: 0.6, direction: 30, speed: 140, wakes: true,
      size: 1, density: 1, coating: 0.15, tracks: true, wetness: 0, ceiling: 320, effects: true,
      lens: { on: true, amount: 0.35, drop: 1, motion: 0, slide: 1, trails: 0.35, refraction: 0.75, softness: 0.5 },
      fog: copy(FOG), sky: copy(SKY), particles: { preset: 'Confetti', enabled: false, height: 250, intensity: 1, despawn: false } });
  }
  function S() { return store.get(KEY); }
  var gesture = null;
  function put(s, label) { store.set(KEY, s, label ? { history: true, label: label } : null); }
  function set(path, v, label, phase) {
    var s = copy(S()), p = path.split('.');
    if (p.length > 1) s[p[0]][p[1]] = v; else s[path] = v;
    /* the fog cannot end before it starts: the other end is pushed along */
    if (path === 'fog.start' && s.fog.end < v) s.fog.end = v;
    if (path === 'fog.end' && s.fog.start > v) s.fog.start = v;
    var record = !(phase === 'drag' || phase === 'end') || gesture !== path;
    if (phase === 'drag') gesture = path; else if (phase === 'end') gesture = null;
    put(s, record ? label : null);
  }
  function get(path) { var p = path.split('.'), s = S(); return p.length > 1 ? s[p[0]][p[1]] : s[path]; }
  function hug(el) { el.style.alignSelf = 'flex-start'; return el; }

  /* ---------------------------------------------------------------- styles of this drawer */
  (function style() {
    if (document.getElementById('dr-weather')) return;
    var css = [
      /* the four names have different lengths: every tab is as wide as its name and the rest is shared */
      '.wx-tabs .dk-seg__item, .wx-tabs .dk-seg__item.is-selected { flex: 1 1 auto; padding: 0 9px; }',
      /* the three particle names share the width evenly */
      '.wx-even .dk-seg__item.is-selected, .wx-even .dk-seg__item.is-selected:is(:hover, .is-hover) { padding: 0; }',
      '.wx-label { flex: none; width: 64px; }',
      /* checkbox: 5 px to its name, 6 to the info icon, a 1 px rim */
      '.wx-check.dk-check, .wx-check .dk-check { gap: 5px; }',
      '.wx-check.dk-checkrow { gap: 6px; }',
      /* these four start 15 px under their title (the engine gives 20) */
      ['fog', 'sky', 'ground', 'lens'].map(function (n) { return '.dl-section[data-section-id="weather.' + n + '"] .dl-body'; }).join(', ') + ' { padding-top: 15px; }',
      '.wx-heading { display: block; flex: none; width: 12px; height: 12px; margin-left: auto; color: var(--c-text-label); }',
      '.wx-heading + .dk-slider__value { margin-left: 4px; }',
      /* a heading is a place, not an amount: no blue part */
      '.wx-direction .dk-slider__fill { visibility: hidden; }',
      '.wx-conditions[hidden] { display: none; }',
      '@keyframes wx-in { from { opacity: 0; } to { opacity: 1; } }',
      '.wx-in { animation: wx-in var(--t-pop-in) var(--ease-out); }'
    ];
    TABS.forEach(function (t) {
      var at = '.dl-drawer[data-wx-tab="' + t.value + '"] ', off = [], away = [];
      TABBED.forEach(function (id) {
        if (t.sections.indexOf(id) >= 0) return;
        away.push('[data-section-id="' + id + '"]');
        var sel = at + '.dl-section[data-section-id="' + id + '"]';
        off.push(sel, sel + ' + .dl-divider');
      });
      /* only Conditions has rows under the tabs; on the others the section follows the tabs without a line */
      if (t.value !== 'conditions') off.push(at + '[data-section-id="' + HEAD + '"] + .dl-divider', at + '.dl-ph[data-for="' + HEAD + '"] + .dl-divider');
      css.push(off.join(',\n') + ' { display: none; }');
      /* a line between two sections you see has the field stroke colour (Figma); the one on the card's edge stays quiet */
      css.push(at + '.dl-divider:has(~ .dl-section:not(' + away.join(', ') + ')) { background: var(--c-field-border); }');
    });
    var s = document.createElement('style');
    s.id = 'dr-weather';
    s.textContent = css.join('\n');
    document.head.appendChild(s);
  })();

  /* ---------------------------------------------------------------- controls that follow the store
   * every control registers the path it shows and when it is disabled */
  var bound = [];
  function bind(el, path, off) { bound.push({ el: el, path: path, off: off }); return el; }
  function never() { return false; }
  function weatherOff(s) { return s.preset === 'Off'; }
  function lensOff(s) { return !s.lens.on; }
  function particlesOff(s) { return !s.particles.enabled; }

  function slider(path, label, o) {
    var s = k.slider({ label: label, min: o.min, max: o.max, step: o.step || 0, value: get(path), default: o.def, format: o.format, map: o.map,
      labelWidth: LW, trackWidth: TRACK, onChange: function (v, phase) { set(path, v, label, phase); } });
    if (o.tip) k.tooltip(s, o.tip, { delay: 500 });
    return bind(s, path, o.off || weatherOff);
  }
  function check(path, label, o) {
    o = o || {};
    var c = hug(k.checkbox({ label: label, checked: !!get(path), info: o.info, onChange: function (on) { set(path, on, label); } }));
    c.classList.add('wx-check');
    if (o.tip) k.tooltip(c, o.tip, { delay: 500 });
    return bind(c, path, o.off || weatherOff);
  }
  function labelled(label, control) {
    return k.row({ gap: 10 }, [h('span', { 'class': 'dk-label wx-label', text: label }), control]);
  }
  /* a colour: the kit's colour field (a chip and its hex, the same one as a light's colour); a press opens the colour popup */
  function colorField(path, title) {
    var b = k.swatch({ value: get(path), title: title, onClick: function () {
      var open = k.colorPickerOpen();
      if (open && b._picker === open) { open.close(true); return; }
      b._picker = k.colorPicker({ anchor: b, value: get(path), onPreview: function (hex) { b.setValue(hex); }, onCommit: function (hex) { set(path, hex, title); } });
    } });
    return bind(b, path, never);
  }
  function resetButton(label, part, defaults, title) {
    return k.toolbarButton({ label: label, icon: 'reset', tone: 'quiet', onClick: function () {
      var s = copy(S());
      if (JSON.stringify(s[part]) === JSON.stringify(defaults)) return;
      s[part] = copy(defaults);
      put(s, title);
    } });
  }
  function disclosure(label, rows, off) {
    var d = k.disclosure({ label: label, open: false, gap: 15, content: function () {
      var c = k.stack({ gap: 10 }, rows());
      setTimeout(sync, 0);
      return c;
    } });
    return bind(d, null, off);
  }
  function sync() {
    var s = S();
    bound.forEach(function (b) {
      if (b.path && b.el.setValue) b.el.setValue(get(b.path));
      var off = b.off ? b.off(s) : false;
      if (b.el.setDisabled) b.el.setDisabled(off);
      else if (b.el.row) { b.el.row.disabled = off; b.el.row.style.opacity = off ? '0.5' : ''; b.el.row.style.cursor = off ? 'default' : ''; }
    });
  }
  store.subscribe(KEY, sync);

  /* Rail icon, Figma: Icon / Weather, 23 px. The kit still has the older 20 px glyph and keeps its icon table to itself, so
   * the drawer is registered with an element (the 16 px form the Move to list shows) and kit.icon draws the 23 px form for
   * the rail, as drawers/fx.js does. When the kit's own 'weather' is 23 px wide this steps aside. */
  var ICON = 'weather';
  (function () {
    var kit = Dolly.kit, kitIcon = kit.icon, GLYPH = '<path d="M6.4 12.2C4.2 12.2 2.6 10.8 2.6 8.9C2.6 7.1 4 5.7 5.8 5.7C6.4 3.4 8.4 1.9 10.9 1.9C13.7 1.9 15.9 3.9 16.2 6.5C18.3 6.6 20 8.1 20 10C20 11.2 19.1 12.2 17.8 12.2H6.4Z"/><path d="M7.6 15.2L6.2 19.4M12 15.2L10.6 19.4M16.4 15.2L15 19.4"/>';
    if (kitIcon('weather').getAttribute('width') !== '20') return;
    function drawn(size) {
      var svg = kitIcon('weather', { size: size });
      svg.setAttribute('viewBox', '0 0 23 23');
      svg.innerHTML = '<g stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round">' + GLYPH + '</g>';
      return svg;
    }
    var el = ICON = kit.h('span', { 'class': 'dk-menu__glyph' }, [drawn(16)]);
    kit.icon = function (n, o) { return n === el ? drawn((o && o.size) || 23) : kitIcon(n, o); };
  })();
  Dolly.registerDrawer({ id: DRAWER, title: 'Weather', icon: ICON, side: 'left', columns: 1, modes: ['stage'] });

  /* A section of this drawer, with one addition for the engine's drag. It measures every section of a column, also
   * those of the other tabs, and counts 41 px (gap, divider, gap) after each: a section that is not shown answers
   * -41 px, and the tabs row, whose divider is not shown on three tabs, 21 px less, so the neighbours stay put. */
  function section(o) {
    var render = o.render;
    o.drawer = DRAWER;
    o.column = 0;
    o.render = function (body, ctx) {
      var el = ctx.el, rect = window.Element.prototype.getBoundingClientRect;
      el.getBoundingClientRect = function () {
        var r = rect.call(el), col = el.parentNode;
        if (!Dolly.layout.isDragging() || !col || !col.classList || !col.classList.contains('dl-col')) return r;
        if (!el.getClientRects().length) {
          var c = rect.call(col);
          return { x: c.left, y: c.top, left: c.left, top: c.top, right: c.right, bottom: c.top - PITCH, width: c.width, height: -PITCH };
        }
        var d = el.nextElementSibling;
        if (o.id !== HEAD || !d || !d.classList.contains('dl-divider') || d.getClientRects().length) return r;
        return { x: r.left, y: r.top, left: r.left, top: r.top, right: r.right, bottom: r.bottom - 21, width: r.width, height: r.height - 21 };
      };
      render(body, ctx);
      sync();
      /* back from a floating panel or from another drawer: its own tab opens, so it does not vanish */
      var away = null;
      ctx.onMove(function (loc) {
        var home = !!loc && loc.type === 'dock' && loc.drawer === DRAWER, back = away === true && home;
        away = !home;
        if (back) TABS.forEach(function (t) { if (t.sections.indexOf(o.id) >= 0 && S().tab !== t.value) set('tab', t.value); });
      });
    };
    Dolly.registerSection(o);
  }

  /* ---------------------------------------------------------------- the title, the tabs, and the rows of Conditions */
  section({
    id: HEAD, order: 0, title: 'Weather', info: null,
    render: function (body, ctx) {
      var tabs = k.segmented({ options: TABS.map(function (t) { return { value: t.value, label: t.label }; }), value: S().tab, title: 'Weather page',
        onChange: function (v) { set('tab', v); } });
      tabs.classList.add('wx-tabs');

      var preset = k.dropdown({ options: PRESETS, value: S().preset, title: 'Preset', onChange: function (v) { set('preset', v, 'Weather preset'); } });
      bind(preset, 'preset', never);
      var joined = k.joined({ control: preset, fill: true, titles: ['Previous preset', 'Next preset'] });
      var quality = k.segmented({ options: ['Standard', 'High'], value: S().detail, width: FIELD, title: 'Quality', onChange: function (v) { set('detail', v, 'Quality'); } });
      k.tooltip(quality, 'Weather detail for live preview and video exports. High adds finer sand, reflections and puddle ripples.', { delay: 500 });
      bind(quality, 'detail', weatherOff);
      var conditions = h('div', { 'class': 'wx-conditions' }, [k.stack({ gap: 15 }, [
        k.stack({ gap: 10 }, [labelled('Preset', joined), labelled('Quality', quality)]),
        k.stack({ gap: 10 }, [
          slider('intensity', 'Intensity', { min: 0.1, max: 2, map: 'log', format: '%.2f', def: 1 }),
          slider('buildup', 'Build-up', { min: 0, max: 60, map: 'log1p', format: '%.0f s', def: 0,
            tip: 'Seconds from the shot start for snow, sand or wetness to settle. 0 starts settled.' })
        ])
      ])]);
      body.appendChild(k.stack({ gap: 20 }, [tabs, conditions]));

      /* the tab on screen. The drawer takes its new height on the engine's spring (ctx.reflow); what comes in fades
       * in at its place. A key changes it at once. */
      var shown = null;
      function apply(tab) {
        Dolly.rail.item(DRAWER).drawer.setAttribute('data-wx-tab', tab);
        conditions.hidden = tab !== 'conditions';
      }
      function arrive(tab) {
        var els = tab === 'conditions' ? [conditions] : [];
        TABS.forEach(function (t) { if (t.value === tab) t.sections.forEach(function (id) { els.push(Dolly.layout.sectionEl(id)); }); });
        els.forEach(function (el) {
          if (!el || !el.closest('.dl-drawer[data-wx-tab]')) return;
          el.classList.remove('wx-in');
          void el.offsetWidth;
          el.classList.add('wx-in');
          el.addEventListener('animationend', function end(e) { if (e.target !== el) return; el.removeEventListener('animationend', end); el.classList.remove('wx-in'); });
        });
      }
      function showTab() {
        var tab = S().tab;
        if (!TABS.some(function (t) { return t.value === tab; })) tab = 'conditions';
        tabs.setValue(tab);
        if (tab === shown) return;
        var first = shown === null;
        shown = tab;
        if (first || k.keyed()) { apply(tab); return; }
        ctx.reflow(function () { apply(tab); });
        /* a section that was not on screen has no place to slide from: it is simply there */
        TABBED.forEach(function (id) {
          var l = ctx.kit && Dolly.layout.locate(id), s = Dolly.layout.probe(id).room;
          if (s && l && l.type === 'dock' && l.drawer === DRAWER) s.jump(0);
        });
        arrive(tab);
      }
      store.subscribe(KEY, showTab);
      showTab();
    }
  });

  section({
    id: 'weather.wind', order: 1, title: 'Wind', info: null,
    render: function (body) {
      var direction = slider('direction', 'Direction', { min: 0, max: 360, format: '%.0f\u00b0', def: 30 });
      /* the small arrow before the number points where the wind goes */
      direction.classList.add('wx-direction');
      var t = document.createElement('span');
      t.innerHTML = '<svg class="wx-heading" width="12" height="12" viewBox="0 0 12 12" fill="none" stroke="currentColor" stroke-width="1.2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M2 6H10M7 3L10 6L7 9"/></svg>';
      var arrow = t.firstChild;
      direction.insertBefore(arrow, direction.valueEl);
      bind({ setValue: function (v) { arrow.style.transform = 'rotate(' + (-v).toFixed(1) + 'deg)'; }, setDisabled: function (off) { arrow.style.opacity = off ? '0.5' : ''; } }, 'direction', weatherOff);
      body.appendChild(k.stack({ gap: 10 }, [
        direction,
        slider('speed', 'Speed', { min: 0, max: 400, map: 'log1p', format: '%.0f units/s', def: 140 }),
        slider('gusts', 'Gusts', { min: 0, max: 2.5, format: '%.2f', def: 0.6 }),
        check('wakes', 'Hero wakes', { info: 'Heroes part the wind, haze and flakes around them.' })
      ]));
    }
  });

  section({
    id: 'weather.precipitation', order: 2, title: 'Precipitation', info: null,
    render: function (body) {
      body.appendChild(k.stack({ gap: 10 }, [
        slider('size', 'Size', { min: 0.25, max: 2.5, map: 'log', format: '%.2fx', def: 1 }),
        slider('density', 'Density', { min: 0.2, max: 2, map: 'log', format: '%.2fx', def: 1 })
      ]));
    }
  });

  /* ---------------------------------------------------------------- Sky and fog */
  section({
    id: 'weather.fog', order: 3, title: 'Fog', info: null,
    render: function (body) {
      body.appendChild(k.stack({ gap: 15 }, [
        k.row({ gap: 10, justify: 'between' }, [labelled('Color', colorField('fog.color', 'Fog color')), resetButton('Reset', 'fog', FOG, 'Reset fog')]),
        k.stack({ gap: 10 }, [
          slider('fog.opacity', 'Opacity', { min: 0, max: 100, step: 1, format: '%.0f%', def: FOG.opacity, off: never }),
          slider('fog.start', 'Start', { min: 0, max: 8000, map: 'log1p', format: '%.0f units', def: FOG.start, off: never }),
          slider('fog.end', 'End', { min: 100, max: 20000, map: 'log', format: '%.0f units', def: FOG.end, off: never }),
          check('fog.indoors', 'Clear indoors', { off: never })
        ])
      ]));
    }
  });

  section({
    id: 'weather.sky', order: 4, title: 'Sky', info: null,
    render: function (body) {
      var image = k.dropdown({ options: SKIES, value: S().sky.image, width: 'fill', title: 'Sky image', onChange: function (v) { set('sky.image', v, 'Sky image'); } });
      bind(image, 'sky.image', never);
      var align = k.button({ label: 'Align to sun', type: 'secondary', onClick: function () { if (S().sky.yaw !== SUN_YAW) set('sky.yaw', SUN_YAW, 'Align to sun'); } });
      var lock = check('sky.lockSun', 'Lock sun to sky', { off: never });
      lock.style.alignSelf = 'center';
      body.appendChild(k.stack({ gap: 15 }, [
        labelled('Image', image),
        k.stack({ gap: 10 }, [
          slider('sky.yaw', 'Yaw', { min: 0, max: 360, format: '%.0f\u00b0', def: 0, off: never }),
          slider('sky.exposure', 'Exposure', { min: 0.1, max: 3, map: 'log', format: '%.2fx', def: 1, off: never }),
          k.row({ gap: 10, justify: 'between' }, [labelled('Tint', colorField('sky.tint', 'Sky tint')), resetButton('Reset sky', 'sky', SKY, 'Reset sky')])
        ]),
        k.row({ gap: 15, justify: 'between' }, [lock, align])
      ]));
    }
  });

  /* ---------------------------------------------------------------- Ground and lens */
  section({
    id: 'weather.ground', order: 5, title: 'Ground and haze', info: null,
    render: function (body) {
      body.appendChild(k.stack({ gap: 15 }, [
        k.stack({ gap: 10 }, [
          slider('coating', 'Coating', { min: 0, max: 1, format: '%.2f', def: 0.15, tip: 'Coating settles where open sky is above.' }),
          check('tracks', 'Hero tracks', { tip: 'Heroes leave footprints in snow, sand, dust and ash. Dolly keeps where they walk while the replay plays.',
            off: function (s) { return !!NO_TRACKS[s.preset]; } })
        ]),
        k.stack({ gap: 10 }, [
          slider('wetness', 'Wetness', { min: 0, max: 1, format: '%.2f', def: 0 }),
          slider('ceiling', 'Ceiling', { min: 0, max: 1500, map: 'log1p', format: '%.0f units', def: 320, tip: 'Haze rises to the ceiling.' })
        ]),
        check('effects', 'Include in Effects layer', { tip: 'Weather is always in Color and World, never in Players or Depth.' })
      ]));
    }
  });

  section({
    id: 'weather.lens', order: 6, title: 'Lens', info: null,
    render: function (body) {
      body.appendChild(k.stack({ gap: 15 }, [
        check('lens.on', 'Rain on the lens', { off: never, tip: 'Drops land, run down and leave trails. Under a roof no new drops land. Drawn on Color and World only.' }),
        k.stack({ gap: 10 }, [
          slider('lens.amount', 'Amount', { min: 0, max: 1, format: '%.2f', def: 0.35, off: lensOff }),
          slider('lens.drop', 'Drop size', { min: 0.25, max: 3, map: 'log', format: '%.2fx', def: 1, off: lensOff }),
          slider('lens.motion', 'Motion', { min: 0, max: 1, format: '%.2f', def: 0, off: lensOff })
        ]),
        disclosure('Runoff and glass', function () {
          return [
            slider('lens.slide', 'Slide', { min: 0, max: 2, format: '%.2f', def: 1, off: lensOff }),
            slider('lens.trails', 'Trails', { min: 0, max: 1, format: '%.2f', def: 0.35, off: lensOff }),
            slider('lens.refraction', 'Refraction', { min: 0, max: 1, format: '%.2f', def: 0.75, off: lensOff }),
            slider('lens.softness', 'Softness', { min: 0, max: 1, format: '%.2f', def: 0.5, off: lensOff })
          ];
        }, lensOff)
      ]));
    }
  });

  /* ---------------------------------------------------------------- Particles */
  section({
    id: 'weather.particles', order: 7, title: 'Ambient particles', info: 'Follows the rendered camera and game time.',
    render: function (body) {
      var type = k.segmented({ options: ['Confetti', 'Frozen flakes', 'Crystals'], value: S().particles.preset, title: 'Particle type',
        onChange: function (v) { set('particles.preset', v, 'Particle type'); } });
      type.classList.add('wx-even');
      bind(type, 'particles.preset', never);
      body.appendChild(k.stack({ gap: 15 }, [
        type,
        check('particles.enabled', 'Enable particles', { off: never }),
        k.stack({ gap: 10 }, [
          slider('particles.height', 'Height', { min: 100, max: 1500, step: 1, format: '%.0f units', def: 250, off: particlesOff }),
          slider('particles.intensity', 'Intensity', { min: 0.25, max: 3, step: 0.01, map: 'log', format: '%.2fx', def: 1, off: particlesOff }),
          check('particles.despawn', 'Despawn on ground', { off: particlesOff })
        ])
      ]));
    }
  });
})();
