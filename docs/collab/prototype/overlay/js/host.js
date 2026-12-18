/* host.js : what the drawers need from the page they live in (loads after mode.js, before the drawers).
 *
 *   Dolly.host.start({ mode, reset, open })   after the drawers are registered
 *   Dolly.host.setBar({ top, side })          where the bar's top edge is (px from the top of the window) and how much
 *                                             room is free beside it; the buttons keep clear of it, an open drawer may
 *                                             go over it, down to the window's bottom
 *   Dolly.host.ask = function (mode)          the page decides what the Stage and Camera buttons do
 *   Dolly.chrome.fade(on)                     a placement drag: buttons and drawers go to 14 %
 */
(function () {
  'use strict';
  var Dolly = window.Dolly = window.Dolly || {};
  var M = Dolly.motion, kit = Dolly.kit, root = null, bar = { top: 0, side: 0 };
  var faded = false, floatsFade = 1, op = null;

  Dolly.transport = { top: function () { return bar.top || window.innerHeight - 196; }, side: function () { return bar.side; }, guards: function () { return false; } };

  var chrome = Dolly.chrome = {
    stage: function () { return root; },
    setFloatsFade: function (x) { floatsFade = x; paint(); },
    opacity: function () { return op ? op.x : 1; },
    isFaded: function () { return faded; },
    isHidden: function () { return false; },
    fade: function (on, o) {
      on = !!on;
      if (on === faded) return false;
      faded = on;
      if (!op) op = M.spring({ token: 'fade', value: 1, kind: 'opacity', min: 0, max: 1, render: paint });
      if ((o && o.animate === false) || M.reduced || M.instant) op.jump(on ? 0.14 : 1); else op.set(on ? 0.14 : 1, { token: 'fade' });
      return true;
    },
    /* nothing of the overlay or the bar is under this point */
    isEmptyAt: function (x, y) {
      var t = document.elementFromPoint(x, y);
      return !!t && !t.closest('.dl-slot, .dl-float, .dl-clipwin-layer, .dk-layer, #fit, #note');
    },
    closeDrawers: function (which) {
      var R = Dolly.rail, ids = R.openIds();
      if (which === 'right') ids = ids.filter(function (id) { return R.sideOf(id) === 'right'; });
      ids.forEach(function (id) { R.close(id); });
      return ids.length > 0;
    }
  };
  function paint() {
    if (!root) return;
    var x = op ? op.x : 1;
    Array.prototype.forEach.call(root.querySelectorAll('.dl-rail, .dl-floats'), function (el) {
      var v = x * (el.classList.contains('dl-floats') ? floatsFade : 1);
      el.style.opacity = v < 0.999 ? String(Math.round(v * 1000) / 1000) : '';
    });
  }

  /* a drawer from the top rail starts at 64 and may reach 12 px above the window's bottom */
  function cap() { if (root) root.style.setProperty('--dl-cap', Math.max(160, window.innerHeight - 12 - 64) + 'px'); }

  function typing() {
    var a = document.activeElement;
    return !!a && (a.tagName === 'INPUT' || a.tagName === 'TEXTAREA' || a.isContentEditable);
  }
  function onKey(e) {
    if (e.key !== 'Escape' || e.defaultPrevented || typing() || kit.isMenuOpen() || Dolly.layout.isDragging()) return;
    if (chrome.closeDrawers('all')) e.preventDefault();
  }

  var host = Dolly.host = {
    ask: null,
    last: null,   /* where the mouse was last let go over the empty view: a dropped object lands there */
    setBar: function (b) {
      if (Math.abs(b.top - bar.top) < 0.5 && Math.abs(b.side - bar.side) < 0.5) return;
      bar = { top: b.top, side: b.side };
      if (!root) return;
      cap();
      Dolly.rail.bandMoved();
    },
    start: function (o) {
      o = o || {};
      root = o.root || document.getElementById('ov');
      Dolly.mode.start(o.mode === 'stage' ? 'stage' : 'replay');
      cap();
      window.addEventListener('resize', cap);
      Dolly.layout.init(root, { reset: !!o.reset, mode: Dolly.mode.get() });
      (o.open || []).forEach(function (id) { if (id && Dolly.rail.item(id)) Dolly.rail.open(id, { animate: false }); });
      window.addEventListener('keydown', onKey);
      window.addEventListener('pointerup', function (e) { if (chrome.isEmptyAt(e.clientX, e.clientY)) host.last = { x: e.clientX, y: e.clientY, t: performance.now() }; }, true);
      Dolly.ready = true;
    }
  };
})();
