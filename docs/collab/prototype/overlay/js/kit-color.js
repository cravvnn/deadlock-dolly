/* Dolly overlay prototype - kit-color.js : the light colour controls (OVERLAY-SPEC B1 Colour row, B6 HSV popup)
 * Adds to Dolly.kit (built only from its public parts):
 *
 *   k.swatch({ value: '#FFD9A6', title, onClick(e, el) })   the 34 px colour field: a chip and its hex (Foundation 2984:7064)
 *       el.setValue(hex), el.getValue()
 *   k.tempDots({ value, onPick(hex) })   the four temperature dots (3200K, 5600K, 8000K, 2200K), 16 px; the one that
 *       matches the value has a 1 px white ring. el.setValue(hex)
 *   k.colorPicker({ anchor, value, onPreview(hex), onCommit(hex), onClose() }) -> { close(commit), isOpen(), el,
 *       setHex(hex), drag(part, x, y, phase) }   the HSV popup [F] 813:294 / 2099:8376: 262 x 300 (as captured),
 *       6 px under its anchor (above it when it would leave the screen). A drag in the square or the hue bar previews
 *       live and commits on release (one Undo step); the hex field commits on Enter; a preset commits at once. A
 *       press outside closes it and commits what it shows; Esc closes it and keeps the last committed colour.
 *   k.hsv.toHex(h, s, v) / k.hsv.fromHex(hex) -> {h, s, v}   (h 0..360, s and v 0..1)
 *   k.TEMPS  [{ label: '3200K', hex: '#FFD9A6' }, ...]
 * Motion: the popup comes in like the kit's menus (opacity and scale from --pop-scale on --t-pop-in, the custom
 * ease-out curve) and leaves by fading (--t-pop-out). Nothing bounces.
 */
(function () {
  'use strict';
  var Dolly = window.Dolly, k = Dolly.kit, h = k.h;

  var TEMPS = [
    { label: '3200K', hex: '#FFD9A6' }, { label: '5600K', hex: '#F4F7FF' },
    { label: '8000K', hex: '#9EC8FF' }, { label: '2200K', hex: '#FF9F4A' }
  ];
  k.TEMPS = TEMPS;

  /* ---------------------------------------------------------------- colour maths */
  function clamp(v, a, b) { return v < a ? a : v > b ? b : v; }
  function normHex(s) {
    s = String(s || '').trim().replace(/^#/, '');
    if (/^[0-9a-fA-F]{3}$/.test(s)) s = s.charAt(0) + s.charAt(0) + s.charAt(1) + s.charAt(1) + s.charAt(2) + s.charAt(2);
    return /^[0-9a-fA-F]{6}$/.test(s) ? '#' + s.toUpperCase() : null;
  }
  function toHex(hh, s, v) {
    hh = ((hh % 360) + 360) % 360;
    var c = v * s, x = c * (1 - Math.abs((hh / 60) % 2 - 1)), m = v - c, r = 0, g = 0, b = 0;
    if (hh < 60) { r = c; g = x; } else if (hh < 120) { r = x; g = c; } else if (hh < 180) { g = c; b = x; }
    else if (hh < 240) { g = x; b = c; } else if (hh < 300) { r = x; b = c; } else { r = c; b = x; }
    function p(n) { var t = Math.round((n + m) * 255).toString(16).toUpperCase(); return t.length < 2 ? '0' + t : t; }
    return '#' + p(r) + p(g) + p(b);
  }
  function fromHex(hex) {
    hex = normHex(hex) || '#FFFFFF';
    var r = parseInt(hex.substr(1, 2), 16) / 255, g = parseInt(hex.substr(3, 2), 16) / 255, b = parseInt(hex.substr(5, 2), 16) / 255;
    var mx = Math.max(r, g, b), mn = Math.min(r, g, b), d = mx - mn, hh = 0;
    if (d) {
      if (mx === r) hh = 60 * (((g - b) / d) % 6);
      else if (mx === g) hh = 60 * ((b - r) / d + 2);
      else hh = 60 * ((r - g) / d + 4);
    }
    return { h: (hh + 360) % 360, s: mx ? d / mx : 0, v: mx };
  }
  /* dark text on a light swatch, white on a dark one */
  function inkFor(hex) {
    var c = fromHex(hex), n = normHex(hex) || '#FFFFFF';
    var r = parseInt(n.substr(1, 2), 16), g = parseInt(n.substr(3, 2), 16), b = parseInt(n.substr(5, 2), 16);
    return (0.299 * r + 0.587 * g + 0.114 * b) > 150 || c.v > 0.92 && c.s < 0.3 ? '#0F1012' : '#FFFFFF';
  }
  k.hsv = { toHex: toHex, fromHex: fromHex, normHex: normHex };

  /* ---------------------------------------------------------------- swatch and dots */
  k.swatch = function (o) {
    o = o || {};
    var value = normHex(o.value) || '#FFFFFF';
    var chip = h('span', { 'class': 'dk-swatch__chip' }), hex = h('span', { 'class': 'dk-swatch__hex' });
    var el = h('button', { type: 'button', 'class': 'dk-swatch', 'aria-haspopup': 'dialog', 'aria-label': o.title || 'Colour' }, [chip, hex]);
    function render() { chip.style.background = value; hex.textContent = value.slice(1); }
    el.addEventListener('click', function (e) { if (!el.disabled && o.onClick) o.onClick(e, el); });
    el.setValue = function (v) { v = normHex(v); if (v) { value = v; render(); } };
    el.getValue = function () { return value; };
    el.setDisabled = function (d) { el.disabled = !!d; };
    render();
    return el;
  };
  k.tempDots = function (o) {
    o = o || {};
    var value = normHex(o.value);
    var el = h('div', { 'class': 'dk-temps', role: 'group', 'aria-label': 'Light temperature' });
    var dots = TEMPS.map(function (t) {
      var b = h('button', { type: 'button', 'class': 'dk-temp', 'aria-label': t.label }, h('span', { 'class': 'dk-temp__dot', style: { background: t.hex } }));
      k.tooltip(b, t.label, { delay: 500 });
      b.addEventListener('click', function () { if (o.onPick) o.onPick(t.hex); });
      el.appendChild(b);
      return b;
    });
    function render() { TEMPS.forEach(function (t, i) { dots[i].classList.toggle('is-selected', t.hex === value); dots[i].setAttribute('aria-pressed', String(t.hex === value)); }); }
    el.setValue = function (v) { value = normHex(v); render(); };
    render();
    return el;
  };

  /* ---------------------------------------------------------------- HSV popup */
  var current = null;
  k.colorPicker = function (o) {
    o = o || {};
    if (current) current.close(true);
    var committed = normHex(o.value) || '#FFFFFF', shown = committed, hsv = fromHex(committed);
    var M = Dolly.motion;
    var sv = h('div', { 'class': 'dk-hsv__sv' }, [h('div', { 'class': 'dk-hsv__svw' }), h('div', { 'class': 'dk-hsv__svb' })]);
    var svKnob = h('span', { 'class': 'dk-hsv__knob' });
    sv.appendChild(svKnob);
    var hue = h('div', { 'class': 'dk-hsv__hue' });
    var hueKnob = h('span', { 'class': 'dk-hsv__hueknob' });
    hue.appendChild(hueKnob);
    var hex = h('input', { type: 'text', 'class': 'dk-hsv__hex', spellcheck: 'false', maxlength: '7', 'aria-label': 'Hex colour' });
    var presets = h('div', { 'class': 'dk-hsv__presets' }, TEMPS.map(function (t) {
      var b = h('button', { type: 'button', 'class': 'dk-hsv__preset', text: t.label });
      b.addEventListener('click', function () { setHsv(fromHex(t.hex)); commit(); });
      return b;
    }));
    var el = h('div', { 'class': 'dk-hsv', role: 'dialog', 'aria-label': 'Colour' }, [h('div', { 'class': 'dk-hsv__top' }, [sv, hue]), hex, presets]);
    k.layer('menu').appendChild(el);

    function paint() {
      sv.style.background = toHex(hsv.h, 1, 1);
      svKnob.style.left = (hsv.s * 100) + '%';
      svKnob.style.top = ((1 - hsv.v) * 100) + '%';
      svKnob.style.background = shown;
      hueKnob.style.top = (hsv.h / 360 * 100) + '%';
      if (document.activeElement !== hex) hex.value = shown;
    }
    function setHsv(c) { hsv = c; shown = toHex(c.h, c.s, c.v); paint(); if (o.onPreview) o.onPreview(shown); }
    function commit() {
      if (shown !== committed) { committed = shown; if (o.onCommit) o.onCommit(committed); }
    }
    /* drag: part 'sv' | 'hue', page x / y, phase 'start' | 'move' | 'end' (also the self test's way in) */
    function drag(part, x, y, phase) {
      var r = (part === 'sv' ? sv : hue).getBoundingClientRect();
      var c = { h: hsv.h, s: hsv.s, v: hsv.v };
      if (part === 'sv') { c.s = clamp((x - r.left) / r.width, 0, 1); c.v = clamp(1 - (y - r.top) / r.height, 0, 1); }
      else c.h = clamp((y - r.top) / r.height, 0, 1) * 359.999;
      setHsv(c);
      if (phase === 'end') commit();
    }
    function press(part) {
      return function (e) {
        if (e.button !== 0) return;
        e.preventDefault();
        drag(part, e.clientX, e.clientY, 'start');
        k.trackPointer(function (ev) { drag(part, ev.clientX, ev.clientY, 'move'); },
          function (ev, cancelled) { if (cancelled) { setHsv(fromHex(committed)); return; } drag(part, ev.clientX, ev.clientY, 'end'); });
      };
    }
    sv.addEventListener('pointerdown', press('sv'));
    hue.addEventListener('pointerdown', press('hue'));
    hex.addEventListener('keydown', function (e) {
      if (e.key === 'Enter') { e.preventDefault(); var v = normHex(hex.value); if (v) { setHsv(fromHex(v)); commit(); hex.value = committed; } else hex.value = shown; }
      else if (e.key === 'Escape') { e.preventDefault(); e.stopPropagation(); close(false); }
    });

    /* place: 6 px under the anchor, or above it when it would pass the screen bottom */
    var a = o.anchor ? o.anchor.getBoundingClientRect() : { left: 100, bottom: 100, top: 100 };
    var W = window.innerWidth, H = window.innerHeight, w = el.offsetWidth, hh = el.offsetHeight;
    var x = Math.round(clamp(a.left, 8, W - 8 - w)), y = Math.round(a.bottom + 6);
    if (y + hh > H - 8) y = Math.round(a.top - 6 - hh);
    el.style.left = x + 'px';
    el.style.top = Math.max(8, y) + 'px';
    el.style.transformOrigin = (a.left - x + 16) + 'px ' + (y < a.top ? '100%' : '0');
    paint();
    if (!M.instant && !M.reduced) { el.classList.add('is-entering'); void el.offsetWidth; el.classList.remove('is-entering'); }

    function outside(e) {
      if (el.contains(e.target) || (o.anchor && o.anchor.contains(e.target))) return;
      close(true);
    }
    function onKey(e) {
      if (e.key !== 'Escape' || e.defaultPrevented) return;
      e.preventDefault(); e.stopPropagation();
      close(false);
    }
    document.addEventListener('pointerdown', outside, true);
    document.addEventListener('keydown', onKey, true);
    var open = true;
    function close(keep) {
      if (!open) return;
      open = false;
      if (keep) commit();
      else if (shown !== committed) { shown = committed; if (o.onPreview) o.onPreview(committed); }
      document.removeEventListener('pointerdown', outside, true);
      document.removeEventListener('keydown', onKey, true);
      if (current === api) current = null;
      if (M.instant || M.reduced) { if (el.parentNode) el.parentNode.removeChild(el); }
      else {
        el.classList.add('is-leaving');
        M.after(0.12, function () { if (el.parentNode) el.parentNode.removeChild(el); });
      }
      if (o.onClose) o.onClose();
    }
    var api = { el: el, close: close, isOpen: function () { return open; }, drag: drag,
      setHex: function (v) { v = normHex(v); if (v) { setHsv(fromHex(v)); commit(); } }, value: function () { return shown; } };
    current = api;
    return api;
  };
  k.colorPickerOpen = function () { return current; };
})();
