/* Dolly overlay prototype - rail.js
 * The top rail: rounded pills hanging from the top edge (Overlay / Rail pill, 65 x 65, 5 px apart, 59 px from the
 * screen edge; left group and right group). Clicking a pill opens its drawer in the pill's slot: the drawer hangs
 * from the top edge with its Handle (64 px, icon) at the bottom, the pills after it shift along. One drawer open per
 * side. Clicking the handle (or the pill) closes it.
 *
 * rail.js only renders and opens / closes. Pointer handling (click vs drag, pill reordering, drops) lives in
 * layout.js, which also owns the rail order (it is part of the saved layout).
 *
 *   Dolly.rail.open(id, {animate}) / close(id) / toggle(id) / isOpen(id) / openIds()
 *   Dolly.rail.item(id) -> { def, slot, pill, drawer, card, cols, colEls[], empties[], handle }
 *   Dolly.rail.group('left' | 'right'), Dolly.rail.sideOf(id), Dolly.rail.on(fn(type, id))
 *   Dolly.rail.slotSpring(id)  the slot's translateX spring (pills making room, FLIP of the rail)
 *   Dolly.rail.pushSlot(id, px) / slotPush(id)   how far the thing held on the rail has shoved the slot (layout.js)
 *   Dolly.rail.press(id, on)   the pill's press scale (0.96 on the press token)
 *   Dolly.rail.slotLeft(id)    the slot's layout left (its rect without the spring's translate)
 *   Dolly.rail.hover(id, on)   the pointer is over the pill (the pill's own pointer events call this)
 *   Dolly.rail.springHint(id, on)  a dragged section is held over the closed pill (.is-spring; layout.js)
 *   Dolly.rail.syncHover()     re-evaluate every pill (a drag started or ended)
 *   Dolly.rail.holdPill(id, on) the pill is held by the hand (a rail drag, layout.js): it keeps its hover shape
 *   Dolly.rail.hoverSpring(id) / pressSpring(id) / slideSpring(id)   the springs (films, self test)
 *
 * Motion (UX3 / UX4), all on Dolly.motion springs, transforms only:
 *   - A pill is a fixed 65 x 65 box (the pointer target, it never moves) with a body inside: 65 x 90, hanging 25 px
 *     above the screen edge. Hover lets the body drop 25 px (`hover` in, `hoverOut` back), press scales it about the
 *     screen edge (`press`); both are one transform on the body. At rest the body has no transform. The body has no
 *     hover fill: the icon goes to white on a CSS transition (hover tokens in css/kit.css). While hovered the target
 *     reaches down over the dropped part.
 *   - A drawer slides open on drawer400 / drawer810 and closed on drawerClose / drawerClose810 (faster), with walls:
 *     it hangs from the top edge and is never drawn below it (no gap above the card). A click mid-slide reverses it
 *     from where it is, with the speed it has. At rest the drawer has no inline style: the end state is the CSS one.
 *     The drawer's own pill is stacked under it from the click that opens it until the close has come to rest
 *     (.is-open / .is-closing on the slot): the drawer covers and uncovers the pill, the pill never covers the drawer.
 *   - A slot takes its new width at once and the other slots slide from where they were (FLIP) on the same spring.
 *     Same token, same kick, one row: no swing (the 70 px pitch holds in every frame). A slot whose place does not
 *     change is left alone. Switching two drawers of one side is one move (flipSlots: a speed from the inner flip
 *     that points away from where the slot ends is not kept).
 *     The shove (UX5, the shove token) is OFF since 12-10 (Kara: "opening and closing animation feels weird now"):
 *     rail.open passes it to flipSlots only when M.tokens.shove.on is true, and nothing sets that. When on, the
 *     slots an opening drawer displaces coast about 2 px past their place and settle back, caught 3 px past it;
 *     the slot next to the drawer first, each one after it 5 % slower and carried by the one behind it once their
 *     gap is down to 2 px (paintChain).
 *   - UX5: a pill or an open drawer that is dragged stays in its slot and slides along the edge with the hand
 *     (layout.js moves it with its slot spring). While held, a closed pill hangs in its hover shape (holdPill).
 *
 * Side edges (OVERLAY-SPEC A3, the Stage layout, rail.setEdges(true), .dl-mode-stage on the stage): the same two
 * groups become columns flush with the left and right screen edges, first pill top at y 390, pitch 70. Everything
 * above turns 90 degrees: the pill body slides 25 px out of the edge on hover, the press scales it about the edge,
 * the drawer (card + a 64 px handle strip on its outer side) slides in sideways, the open slot is as tall as its
 * drawer and the pills below slide down on the drawer's spring (flipSlots measured at the top edge). Fit (O8): the
 * band is y 84 .. transport top - 22; when the open drawer would end below it, the whole group glides up on the
 * drawer's spring (group top never above 84; the card's height is capped so the drawer and every other pill of the
 * edge fit the band, Kara 12-12 "Keep them visible"; the card scrolls). Only in a window too short for that do the
 * pills pushed below the band recede (slide out past the edge and fade, drawerClose) until it closes. The edges are
 * click only (layout.js starts no drag there) and never overlap, so rail.fit does nothing there.
 * Action pills (registerDrawer action: Stage, Dolly) are pills without a drawer: toggle / Enter run the action.
 * Slots of drawers that are not in the current mode wait in a hidden park (render).
 * Mode switch (js/mode.js): rail.groupSpring(side) slides a whole group out of its edge and back (px).
 */
(function () {
  'use strict';
  var Dolly = window.Dolly = window.Dolly || {};
  var kit = Dolly.kit, h = kit.h, M = Dolly.motion;

  var stage = null, park = null, edges = false;
  var groups = {};
  var items = Object.create(null);     /* no prototype: ?open=constructor must not find anything */
  var openSet = Object.create(null);
  var listeners = [];

  var rail = Dolly.rail = {};

  function emit(type, id) { listeners.slice().forEach(function (fn) { try { fn(type, id); } catch (e) { console.error(e); } }); }
  rail.on = function (fn) { listeners.push(fn); return function () { var i = listeners.indexOf(fn); if (i >= 0) listeners.splice(i, 1); }; };

  rail.build = function (stageEl, defs) {
    stage = stageEl;
    groups.left = h('div', { 'class': 'dl-rail dl-rail--left dl-chrome', 'data-side': 'left', role: 'toolbar', 'aria-label': 'Drawers' });
    groups.right = h('div', { 'class': 'dl-rail dl-rail--right dl-chrome', 'data-side': 'right', role: 'toolbar', 'aria-label': 'Drawers' });
    park = h('div', { 'class': 'dl-rail-park', 'aria-hidden': 'true' });
    stage.appendChild(groups.left);
    stage.appendChild(groups.right);
    stage.appendChild(park);
    defs.forEach(function (d) {
      if (d.action) { buildAction(d); return; }
      var body = h('div', { 'class': 'dl-pill__body' }, railIcon(d.icon));
      var pill = h('div', { 'class': 'dl-pill', role: 'button', tabindex: '0', 'aria-label': d.title, 'aria-expanded': 'false', 'data-drawer': d.id }, body);
      var colEls = [], empties = [];
      for (var i = 0; i < d.columns; i++) {
        colEls.push(h('div', { 'class': 'dl-col', 'data-col': String(i) }));
        empties.push(h('div', { 'class': 'dl-empty', text: 'Drag a section here' }));
      }
      var cols = h('div', { 'class': 'dl-cols' }, colEls);
      var card = h('div', { 'class': 'dl-card' }, cols);
      var handle = h('div', { 'class': 'dl-handle', role: 'button', tabindex: '0', 'aria-label': 'Close ' + d.title, 'data-drawer': d.id }, railIcon(d.icon));
      var drawer = h('div', { 'class': 'dl-drawer', role: 'region', 'aria-label': d.title, 'data-drawer': d.id }, [card, handle]);
      var slot = h('div', { 'class': 'dl-slot', 'data-drawer': d.id }, [pill, drawer]);
      /* last used on top: pressing inside an open drawer lifts the drawers above floating panels */
      drawer.addEventListener('pointerdown', function () { rail.raise(); }, true);
      [pill, handle].forEach(function (el) {
        el.addEventListener('keydown', function (e) {
          if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); rail.toggle(d.id); }
        });
        /* the pills are icons only: name the drawer. A pill under the pointer is drawn 25 px taller than its box:
         * its tooltip hangs under what is drawn (it used to sit on the pill's lower end). */
        kit.tooltip(el, d.title, el === pill ? { delay: 500, rect: function () { return tipRect(d.id); } } : { delay: 500 });
      });
      var it = items[d.id] = { def: d, slot: slot, pill: pill, body: body, drawer: drawer, card: card, cols: cols, colEls: colEls, empties: empties, handle: handle,
        over: false, hint: false, held: false, hovered: false, push: 0 };
      /* Hover is driven from here (not from :hover), so it is one state for the spring, the colour and the target,
       * and a film can replay it. Mouse and pen only, and only where the main pointer can hover. */
      pill.addEventListener('pointerenter', function (e) { if (canHover(e)) { it.over = true; syncHover(it); } });
      pill.addEventListener('pointermove', function (e) { if (!it.over && canHover(e)) { it.over = true; syncHover(it); } });
      pill.addEventListener('pointerleave', function () { if (it.over) { it.over = false; syncHover(it); } });
      if (window.ResizeObserver) new window.ResizeObserver(function () { edgeResized(it); }).observe(drawer);
    });
  };
  /* The rail icons are 23 px. The 0.8.11 studio icons (Scene, Library, Weather, Settings) are drawn on 20 px: they are
   * scaled to 23 like the others. The Stage icon (cloud over cube, 20 x 44) keeps its size; the Dolly mark is Kara's
   * 20 px raster image, drawn as a mask over the icon colour (css/overlay.css). */
  function railIcon(name) {
    if (name === 'dolly-mark') return h('span', { 'class': 'dl-mark', 'aria-hidden': 'true' });
    var svg = kit.icon(name);
    if (svg.getAttribute('width') === '20' && svg.getAttribute('height') === '20') svg = kit.icon(name, { size: 23 });
    return svg;
  }
  /* An action pill (Stage, Dolly): the pill alone, in a slot like the others (it takes part in the top rail's drag) */
  function buildAction(d) {
    var tall = d.icon === 'stage';
    var body = h('div', { 'class': 'dl-pill__body' + (tall ? ' dl-pill__body--tall' : '') }, railIcon(d.icon));
    var pill = h('div', { 'class': 'dl-pill dl-pill--action', role: 'button', tabindex: '0', 'aria-label': d.title, 'data-drawer': d.id }, body);
    var slot = h('div', { 'class': 'dl-slot dl-slot--action', 'data-drawer': d.id }, [pill]);
    pill.addEventListener('keydown', function (e) {
      if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); rail.toggle(d.id); }
    });
    kit.tooltip(pill, d.title, { delay: 500, rect: function () { return tipRect(d.id); } });
    var it = items[d.id] = { def: d, slot: slot, pill: pill, body: body, drawer: null, card: null, cols: null, colEls: [], empties: [], handle: null,
      over: false, hint: false, held: false, hovered: false, push: 0, action: true };
    pill.addEventListener('pointerenter', function (e) { if (canHover(e)) { it.over = true; syncHover(it); } });
    pill.addEventListener('pointermove', function (e) { if (!it.over && canHover(e)) { it.over = true; syncHover(it); } });
    pill.addEventListener('pointerleave', function () { if (it.over) { it.over = false; syncHover(it); } });
  }

  /* order = { left: [ids], right: [ids] } - re-append slots with as few DOM moves as possible */
  rail.render = function (order, opts) {
    /* drawers of the other mode wait in the park (closed) */
    var listed = Object.create(null);
    ['left', 'right'].forEach(function (side) { (order[side] || []).forEach(function (id) { listed[id] = true; }); });
    Object.keys(items).forEach(function (id) {
      if (listed[id] || items[id].slot.parentNode === park) return;
      if (openSet[id]) rail.close(id, { animate: false });
      park.appendChild(items[id].slot);
    });
    ['left', 'right'].forEach(function (side) {
      var g = groups[side], ids = order[side] || [];
      for (var i = 0; i < ids.length; i++) {
        var slot = items[ids[i]] && items[ids[i]].slot;
        if (!slot) continue;
        if (g.children[i] !== slot) g.insertBefore(slot, g.children[i] || null);
      }
    });
    /* one open drawer per side after a cross-group move */
    var seen = {};
    rail.openIds().forEach(function (id) {
      var s = rail.sideOf(id);
      if (seen[s]) rail.close(id, { animate: !opts || opts.animate !== false });      /* UX5: it slides shut (it was gone in one frame) */
      else seen[s] = id;
    });
    rail.refresh();
  };

  /* Stacking (see overlay.css): the open drawers and the floating panels swap places, the last one used is on top.
   * raise(): drawers above panels (a drawer opened or pressed); lower(): panels above drawers (a panel pressed, popped
   * out, dropped or shown). Pills are always above both. */
  rail.raise = function () { if (stage) stage.classList.add('dl-drawers-top'); };
  rail.lower = function () { if (stage) stage.classList.remove('dl-drawers-top'); };
  rail.isRaised = function () { return !!stage && stage.classList.contains('dl-drawers-top'); };

  rail.item = function (id) { return items[id]; };
  rail.group = function (side) { return groups[side]; };
  rail.sideOf = function (id) { return items[id] && groups.right.contains(items[id].slot) ? 'right' : 'left'; };
  rail.isParked = function (id) { return !!items[id] && items[id].slot.parentNode === park; };
  rail.isAction = function (id) { return !!(items[id] && items[id].action); };
  /* the side edges (Stage) or the top rail (Replay). Every inline geometry of the other orientation goes. */
  rail.setEdges = function (on) {
    on = !!on;
    edges = on;
    if (stage) stage.classList.toggle('dl-mode-stage', on);
    rider = {};
    Object.keys(items).forEach(function (id) {
      var it = items[id];
      drop(it);
      if (it.wait) { it.wait.cancel(); it.wait = null; it.hold = false; }
      if (it.back) { it.back.cancel(); it.back = null; if (!openSet[id]) it.slot.style.width = ''; }
      if (it.rc) { it.rc.jump(0); }
      it.pill.classList.remove('is-receded');
      if (it.card) { it.card.style.maxHeight = ''; it.slot.style.height = ''; }
      paintSlot(it); paintPill(it);
    });
    ['left', 'right'].forEach(function (side) { if (fitS[side]) fitS[side].jump(0); paintGroup(side); });
  };
  rail.edges = function () { return edges; };
  rail.isOpen = function (id) { return !!openSet[id]; };
  rail.openIds = function () { return Object.keys(openSet); };

  function width(id) {
    var it = items[id], d = it.drawer;
    if (!d) return PILL;
    return it.w || parseFloat(d.style.width) || d.offsetWidth || 400;
  }
  /* The width an open slot takes. layout.js sets it (mountDrawer). The drawer's own box may still be wider for a
   * moment: a second column that goes is wiped away first and the box follows at rest. */
  rail.setWidth = function (id, w) { if (items[id]) items[id].w = w > 0 ? w : 0; };
  rail.widthOf = function (id) { return items[id] ? width(id) : 0; };
  function withoutAnimation(fn) {
    stage.classList.add('no-anim');
    fn();
    void stage.offsetWidth;
    setTimeout(function () { stage.classList.remove('no-anim'); }, 0);
  }

  /* ---------------------------------------------------------------- springs */
  /* A slot is drawn at its spring plus its push: the push is how far the thing held on the rail has shoved it out
   * of the way (UX5, js/layout.js: a function of where the hand is, not a spring). Nothing at rest. */
  function paintSlot(it) {
    if (it.shoved && it.tx.done) { it.tx.walls(); it.shoved = false; }     /* the shove's wall goes with the shove */
    if (chain && it.push && it.tx && it.tx.done && !dragOwnsPushes()) it.push = 0;   /* at rest nothing carries it */
    var x = (it.tx ? it.tx.x : 0) + it.push, v = Math.round(x * 100) / 100;
    it.slot.style.transform = Math.abs(x) > 0.004 ? (edges ? 'translate3d(0,' + v + 'px,0)' : 'translate3d(' + v + 'px,0,0)') : '';
  }
  function slotSpring(id) {
    var it = items[id];
    if (!it.tx) it.tx = M.spring({ token: 'makeRoom', value: 0, render: function () { paintSlot(it); } });
    return it.tx;
  }
  rail.slotSpring = function (id) { return items[id] ? slotSpring(id) : null; };
  rail.pushSlot = function (id, u) { var it = items[id]; if (it && it.push !== u) { it.push = u; paintSlot(it); } };
  rail.slotPush = function (id) { return items[id] ? items[id].push : 0; };
  rail.slotLeft = function (id) {
    var it = items[id];
    return it.slot.getBoundingClientRect().left - (it.tx ? it.tx.x : 0) - it.push;
  };

  /* ---------------------------------------------------------------- the pill: hover drop + press scale, one transform
   * body transform = scale(press) translateY(drop), origin at the screen edge (25 px down the body): the drop moves
   * it, the press scale hangs from the edge whatever the drop is. Nothing at rest (drop 0, scale 1). */
  var DROP = 25;               /* Overlay / Rail pill: Default 65 x 65, Hover 65 x 90 */
  var RECEDE = 90;              /* a receding side pill slides this far out past its edge (65 + 25) */
  function paintPill(it) {
    var y = it.hv ? it.hv.x : 0, sc = it.ps ? it.ps.x : 1;
    if (!edges) {
      it.body.style.transform = (sc !== 1 ? 'scale(' + sc + ')' : '') + (sc !== 1 && y ? ' ' : '') + (y ? 'translate3d(0,' + y + 'px,0)' : '');
      it.body.style.opacity = '';
      return;
    }
    /* side edge: the hover slide goes out of the edge (right on the left edge), the recede back past it */
    var r = it.rc ? it.rc.x : 0, dir = rail.sideOf(it.def.id) === 'right' ? -1 : 1, x = dir * (y - r * RECEDE);
    if (it.park && (r > 0.98 || !it.rc || it.rc.to !== 1)) { it.park = false; if (it.tx) { it.tx.jump(0); paintSlot(it); } }
    var cy = Math.round(stay(it) * 100) / 100;
    x = Math.round(x * 100) / 100;
    it.body.style.transform = (sc !== 1 ? 'scale(' + sc + ')' : '') + (sc !== 1 && (x || cy) ? ' ' : '') + (x || cy ? 'translate3d(' + x + 'px,' + cy + 'px,0)' : '');
    it.body.style.opacity = r > 0.001 ? String(Math.max(0, Math.round((1 - r) * 1000) / 1000)) : '';
  }
  function hoverSpring(it) {
    /* the wall: the body never rides up into the screen edge (the pill is never drawn shorter than 65 px) */
    if (!it.hv) it.hv = M.spring({ token: 'hover', value: 0, min: 0, render: function () { paintPill(it); } });
    return it.hv;
  }
  function pressSpring(it) {
    if (!it.ps) it.ps = M.spring({ token: 'press', value: 1, kind: 'scale', render: function () { paintPill(it); } });
    return it.ps;
  }
  /* (hover: hover) and (pointer: fine): no hover motion for touch, nor where the main pointer cannot hover */
  var mqHover = null;
  try { mqHover = window.matchMedia ? window.matchMedia('(hover: hover) and (pointer: fine)') : null; } catch (e) { mqHover = null; }
  rail.hoverCapable = function () { return !mqHover || mqHover.matches; };
  function canHover(e) { return (!e || e.pointerType !== 'touch') && rail.hoverCapable(); }
  /* hovered = the pointer is over a closed pill and nothing is being dragged, or a dragged section is held over it,
   * or the pill itself is held (a rail drag: it is pulled toward the hand and still hangs from the edge; with
   * reduced motion it does not drop) */
  function syncHover(it) {
    var id = it.def.id, dragging = document.body.classList.contains('dl-dragging');
    var on = it.hint || (it.held && !openSet[id] && !M.reduced) || (it.over && !dragging && !openSet[id]);
    if (on === it.hovered) return;
    it.hovered = on;
    it.pill.classList.toggle('is-hover', on);          /* the icon colour (CSS) and the taller pointer target */
    var s = hoverSpring(it);
    if (M.reduced) { s.jump(on ? DROP : 0); return; }  /* reduced motion: the state changes, nothing travels */
    if (on) s.set(DROP, { token: 'hover' }).kick(M.tokens.hover.kick);
    else s.set(0, { token: 'hoverOut' });
  }
  rail.hover = function (id, on) { var it = items[id]; if (it) { it.over = !!on; syncHover(it); } };
  rail.springHint = function (id, on) {
    var it = items[id];
    if (!it) return;
    it.hint = !!on;
    it.pill.classList.toggle('is-spring', it.hint);
    syncHover(it);
  };
  /* forget: the pointer is on none of them any more (a drag starts); keepId: except this one (the pill under the hand) */
  rail.syncHover = function (forget, keepId) {
    Object.keys(items).forEach(function (id) { if (forget && id !== keepId) items[id].over = false; syncHover(items[id]); });
  };
  rail.holdPill = function (id, on) { var it = items[id]; if (it) { it.held = !!on; syncHover(it); } };
  /* the box a pill's tooltip hangs under: the pill as it is drawn once its hover drop has settled */
  function tipRect(id) {
    var it = items[id], r = it.pill.getBoundingClientRect(), drop = it.hovered ? DROP : 0;
    if (edges) {
      var right = rail.sideOf(id) === 'right';
      var l = right ? r.left - drop : r.left, w = r.width + drop;
      return { left: l, top: r.top, right: l + w, width: w, height: r.height, bottom: r.bottom };
    }
    return { left: r.left, top: r.top, right: r.right, width: r.width, height: r.height + drop, bottom: r.bottom + drop };
  }
  rail.isHovered = function (id) { return !!(items[id] && items[id].hovered); };
  rail.hoverSpring = function (id) { return items[id] ? hoverSpring(items[id]) : null; };
  rail.pressSpring = function (id) { return items[id] ? pressSpring(items[id]) : null; };
  /* Pill press: 0.96 from pointer-down (a push: it starts moving in the same frame), back to 1 on the same
   * critically damped spring (no bounce) */
  rail.press = function (id, on) {
    var it = items[id];
    if (!it) return;
    var s = pressSpring(it);
    s.set(on ? M.pressScale() : 1, { token: 'press' });
    if (on) s.kick(M.tokens.press.kick);
  };

  /* ---------------------------------------------------------------- the drawer slide */
  function drawerToken(id, open) {
    var wide = width(id) > 400;
    return open === false ? (wide ? 'drawerClose810' : 'drawerClose') : (wide ? 'drawer810' : 'drawer400');
  }
  /* The slide: y = 0 open, y = -height closed. At rest the inline style is cleared and CSS holds the end state. */
  function slideSpring(it) {
    if (!it.sy) {
      it.sy = M.spring({ token: 'drawer400', value: 0, render: function () { paintDrawer(it); } });
      /* closed and at rest: the pill goes back on top of the stage (it sat under its closing drawer) */
      it.sy.onRest = function () { paintDrawer(it); if (!openSet[it.def.id]) it.slot.classList.remove('is-closing'); };
    }
    return it.sy;
  }
  rail.slideSpring = function (id) { return items[id] ? slideSpring(items[id]) : null; };
  /* Kara 12-18 "the opening itself needs a better animation" (both layouts). Filmed, the old slide pushed a 400 px slab
   * across the screen: an empty edge first, the content only halfway, everything smeared while it travelled. Now the
   * drawer still moves on its spring (its rect, its handle and everything that measures it are as before: the handle
   * pulls it out), but the card inside is held back where it rests and the moving edge uncovers it, the way a sidebar
   * opens in a good desktop app (content still, only the edge moves). It drifts the last REVEAL.drift px with the edge,
   * so it is not pasted on. Then the content settles in: each section's title row, then its body, top to bottom (one
   * column after the other in a wide drawer), REVEAL.shift px along the way the drawer comes and from transparent,
   * one after the other on the slide's own progress (no timers: interruptible, reversible, the same path closing).
   * Reduced motion: no movement at all, the drawer fades on the reduced spring. At rest every inline style is gone. */
  var REVEAL = { drift: 24, lead: 0.1, step: 0.045, span: 0.42, shift: 10, max: 7 };
  /* Kara 12-18 "make replay like stage in terms of animation": the top rail (Replay) opens in Stage's order and with
   * Stage's reveal. First the room: the pills beside the slot slide aside on the drawerClose token (in Stage the
   * other buttons leave first); then, OUT_SEEN ms later, the drawer comes down from the top edge with its card held
   * still and the moving edge uncovering it, the content settling in unit by unit (the same REVEAL as the side
   * edges, turned 90 degrees). Closing plays it back: the drawer goes up first, inWait ms later the pills come back.
   * (12-18 afternoon it grew out of its pill instead, BLOOM; Kara asked for Stage's motion in both layouts.) */
  function revealUnits(it) {
    var units = [];
    (it.colEls || []).forEach(function (col, c) {
      var j = 0;
      Array.prototype.forEach.call(col.children, function (sec) {
        if (!sec.classList || !sec.classList.contains('dl-section')) return;
        Array.prototype.forEach.call(sec.children, function (part) { units.push({ el: part, at: Math.min(REVEAL.max, j + c) }); j++; });
      });
    });
    return units;
  }
  function clearReveal(it) {
    if (!it.revealing) return;
    it.revealing = false;
    it.drawer.style.opacity = '';
    if (it.card) { it.card.style.transform = ''; it.card.style.clipPath = ''; }
    (it.units || []).forEach(function (u) { u.el.style.opacity = ''; u.el.style.transform = ''; });
    it.units = null;
  }
  function paintDrawer(it) {
    var s = it.sy;
    if (!s || s.done) { it.drawer.style.transform = ''; it.drawer.style.visibility = ''; clearReveal(it); return; }
    /* closing and out of sight: the pill is uncovered, so it goes back on top now (the spring finishes unseen) */
    if (!openSet[it.def.id] && s.x <= -(it.hgt || 0)) it.slot.classList.remove('is-closing');
    var right = edges && rail.sideOf(it.def.id) === 'right', hgt = it.hgt || 1, p = clamp01(1 + s.x / hgt);
    it.drawer.style.visibility = 'visible';
    it.revealing = true;
    if (M.reduced) { it.drawer.style.transform = 'none'; it.drawer.style.opacity = p.toFixed(3); return; }
    /* the same number on every edge: 0 = open, -size = out of sight (up, left, or right on the right edge) */
    it.drawer.style.transform = !edges ? 'translate3d(0,' + s.x + 'px,0)' : 'translate3d(' + (right ? -s.x : s.x) + 'px,0,0)';
    if (!it.card) return;
    /* out = how far the drawer is pushed out; the card goes back in by all of it but the drift, and is cut where the
     * moving edge (the handle's inner side) is */
    var out = -s.x, back = out - (1 - p) * REVEAL.drift, cut = Math.max(0, back);
    it.card.style.transform = !edges ? 'translate3d(0,' + back.toFixed(2) + 'px,0)' : 'translate3d(' + (right ? -back : back).toFixed(2) + 'px,0,0)';
    it.card.style.clipPath = !edges ? 'inset(0 0 ' + cut.toFixed(2) + 'px 0)' : right ? 'inset(0 0 0 ' + cut.toFixed(2) + 'px)' : 'inset(0 ' + cut.toFixed(2) + 'px 0 0)';
    if (!it.units) it.units = revealUnits(it);
    it.units.forEach(function (u) {
      var q = clamp01((p - REVEAL.lead - REVEAL.step * u.at) / REVEAL.span), e = 1 - (1 - q) * (1 - q) * (1 - q), d = (1 - e) * REVEAL.shift;
      u.el.style.opacity = e > 0.999 ? '' : e.toFixed(3);
      u.el.style.transform = d < 0.05 ? '' : !edges ? 'translate3d(0,' + (-d).toFixed(2) + 'px,0)' : 'translate3d(' + (right ? d : -d).toFixed(2) + 'px,0,0)';
    });
  }
  function clamp01(v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
  function slide(id, open, animate) {
    var it = items[id], s = slideSpring(it), hgt = (edges ? it.drawer.offsetWidth : it.drawer.offsetHeight) || 1;
    /* walls: the drawer hangs from the top edge. It is never drawn below it (no gap above the card), whatever speed
     * a reversed slide still carries, and never further up than its own height. */
    var name = drawerToken(id, open), tok = M.tokens[name];
    /* closing: it aims `past` px beyond the edge, so it is still moving when its lower edge leaves the screen
     * (never drawn: that part is above the edge). No such thing without motion. */
    var past = open || !animate || M.instant || M.reduced ? 0 : (tok.past || 0);
    it.hgt = hgt;
    s.token(name);
    if (!animate) { s.walls(-hgt, 0); s.jump(open ? 0 : -hgt); return; }
    if (s.done) s.x = open ? -hgt : 0;            /* from where it rests; mid-slide: from where it is, at its speed */
    else if (open && s.x < -hgt) { s.x = -hgt; if (s.v < 0) s.v = 0; }     /* it was already out of sight: back from the edge */
    s.walls(-hgt - past, 0);
    s.set(open ? 0 : -hgt - past);
    s.kick(tok.kick);                             /* the click's push: the first frame already moves */
  }
  rail.isSliding = function (id) { var it = items[id]; return !!(it && it.sy && !it.sy.done); };
  /* Slot widths change at once; every slot that moved slides from where it was drawn (FLIP) on `token`.
   * What "moved" means is measured at the edge the slot's content hangs from: its left edge on the left rail, its
   * right edge on the right rail (pill and drawer sit at right: 0 there). A right-rail slot that only gets wider
   * or narrower has not moved at all. (Measured at the left edge for both, the drawer on the right rail jumped a
   * whole 335 px sideways on every open and close and then slid in diagonally.) */
  /* The shove by places (shove token). chain.ids: the shoved slots, the one next to the drawer first. After the
   * springs of every frame each slot is drawn at its own spring or, if that is further back, `give` px behind the
   * slot that pushes it (gap 5 - give = push.minGap). dir: +1 on the left rail (they move right), -1 on the right. */
  var chain = null, chainPainter = null;
  function dragOwnsPushes() { return !!stage && stage.classList.contains('dl-rail-drag'); }   /* layout.js draws the rows */
  function paintChain() {
    if (!chain) return;
    if (dragOwnsPushes()) { endChain(false); return; }
    var give = GAP - M.tokens.push.minGap, prev = null, alive = false, dir = chain.dir;
    chain.ids.forEach(function (id) {
      var it = items[id];
      if (!it) return;
      var s = slotSpring(id), x = s.x, d = x;
      if (prev !== null) d = dir > 0 ? Math.max(x, prev - give) : Math.min(x, prev + give);
      if (s.done) d = x;
      rail.pushSlot(id, d - x);
      prev = d;
      if (!s.done) alive = true;
    });
    if (!alive) endChain(false);
  }
  /* fold: what is drawn becomes the springs' own, so the next move starts where each slot is seen */
  function endChain(fold) {
    if (!chain) return;
    var ids = chain.ids;
    chain = null;
    if (chainPainter) { M.removePainter(chainPainter); chainPainter = null; }
    if (fold) ids.forEach(function (id) {
      var it = items[id];
      if (!it || !it.push) return;
      if (it.tx && !it.tx.done) it.tx.x += it.push;
      it.push = 0;
      paintSlot(it);
    });
  }
  function flipSlots(fn, animate, token, shove) {
    var ids = Object.keys(items), before = {};
    if (animate && !dragOwnsPushes()) endChain(true);
    if (animate) ids.forEach(function (id) { var r = items[id].slot.getBoundingClientRect(), s = slotSpring(id); before[id] = { left: r.left, right: r.right, top: r.top, x: s.x, v: s.v }; });
    fn();
    if (!animate) return;
    var name = token || 'makeRoom', tok = M.tokens[name];
    /* shove (a drawer opens): the drawer's time, but the slots coast a little past their place (the shove token) */
    var live = !!shove && !M.reduced && !M.instant, moved = [], shoved = [];
    ids.forEach(function (id) {
      var it = items[id], edge = edges ? 'top' : rail.sideOf(id) === 'right' ? 'right' : 'left';
      var s = slotSpring(id), b = before[id], at = it.slot.getBoundingClientRect()[edge] - s.x, shift = (b[edge] - b.x) - at;
      /* a slot whose place in the row did not change is left alone: one that still slides goes on as it was (it
       * used to be aimed and pushed again by every open and close anywhere on the rail). A flip inside this one (the
       * drawer that the opening one closes) may have moved it meanwhile: then it is put back where it was. */
      if (Math.abs(shift) < 0.5) {
        if (s.x !== b.x) { s.x = b.x; s.v = b.v; s.set(0); }
        return;
      }
      /* Stage: a button on its way out is not pushed along: out of sight it takes its new place at once, still
       * fading it holds where it was drawn and takes its place the moment it is out (paintPill) */
      if (edges && solo() && it.rc && it.rc.to === 1) {
        s.walls();
        if (it.rc.x > 0.98) { s.jump(0); it.park = false; } else { s.jump(b.x + shift); it.park = true; }
        paintSlot(it);
        return;
      }
      s.walls();                                   /* walls belong to the move that set them (a landing on the rail) */
      it.shoved = false;
      s.x = b.x + shift;                           /* drawn where it was */
      /* ... and as fast as it was. A flip inside this one (the drawer that the opening one closes) has aimed the slot
       * the other way and pushed it there in this same instant: with that speed left in, every pill right of both
       * drawers jerked 10 to 14 px the wrong way for one frame before it turned (measured with a real mouse, 12-10).
       * Two flips in one instant are one move: a speed that points away from where it ends is not kept. */
      if (s.v * s.x > 0) s.v = b.v;
      /* shoved: pushed away from the start of its rail by the drawer that opens. A slot that moves the other way
       * (the opening drawer closed another one) is let go, as in any close: no swing. */
      var away = edge === 'right' ? s.x > 0 : s.x < 0, m = { id: id, it: it, s: s, at: at, right: edge === 'right', shoved: live && away };
      moved.push(m);
      if (m.shoved) shoved.push(m);
    });
    /* places: the slot next to the drawer is place 0 */
    shoved.sort(function (a, c) { return a.right ? c.at - a.at : a.at - c.at; });
    shoved.forEach(function (m, j) { m.j = j; });
    moved.forEach(function (m) {
      if (m.shoved) {                              /* caught `cap` px past its place */
        if (m.s.x > 0) m.s.walls(-shove.cap); else m.s.walls(undefined, shove.cap);
        m.it.shoved = true;
        m.s.set(0, { token: { T: tok.T * (1 + (shove.place || 0) * m.j), z: shove.z } });
      } else m.s.set(0, { token: name });
      m.s.kick(tok.kick);                          /* pills pushed along by a drawer start with it */
    });
    if (shoved.length > 1 && shove.place && !dragOwnsPushes()) {
      chain = { ids: shoved.map(function (m) { return m.id; }), dir: shoved[0].right ? -1 : 1 };
      if (!chainPainter) chainPainter = M.addPainter(paintChain);
      paintChain();
    }
    return moved.length;
  }
  rail.flip = function (fn, token) { flipSlots(fn, true, token); };

  rail.open = function (id, opts) {
    var it = items[id];
    if (!it || openSet[id] || it.action || rail.isParked(id)) return false;
    var animate = !opts || opts.animate !== false;
    var side = rail.sideOf(id);
    var run = function () {
      flipSlots(function () {
        rail.openIds().forEach(function (o) { if (o !== id && rail.sideOf(o) === side) rail.close(o, { animate: animate }); });
        openSet[id] = true;
        it.slot.classList.remove('is-closing');
        it.slot.classList.add('is-open');
        if (edges) { capCard(id); it.slot.style.height = it.drawer.offsetHeight + 'px'; rider[side] = id; }
        else it.slot.style.width = width(id) + 'px';
        it.pill.setAttribute('aria-expanded', 'true');
        rail.fit(id, { animate: animate });
      }, animate, drawerToken(id, true), M.tokens.shove.on && !edges ? { z: width(id) > 400 ? M.tokens.shove.zWide : M.tokens.shove.z, cap: M.tokens.shove.cap, place: M.tokens.shove.place } : null);
      if (edges) fitEdge(side, animate, drawerToken(id, true));
      slide(id, true, animate);
      rail.raise();
      /* two wide side drawers that would meet in the middle: the older one makes way, so the 3D tools keep their place */
      if (edges) rail.openIds().forEach(function (o) {
        if (rail.sideOf(o) !== side && it.drawer.offsetWidth + items[o].drawer.offsetWidth + 150 > window.innerWidth) rail.close(o, { animate: animate });
      });
      it.over = false;                            /* the pill is gone under its drawer: it lets go */
      syncHover(it);
    };
    if (it.back) { it.back.cancel(); it.back = null; }     /* reopened while its room was still to be given back */
    if (animate && edges && solo() && !M.instant && !M.reduced) waveOpen(id, side, run);
    else if (animate && !edges && !M.instant && !M.reduced) topOpen(id, side);
    else if (animate) run(); else withoutAnimation(run);
    emit('open', id);
    return true;
  };

  rail.close = function (id, opts) {
    var it = items[id];
    if (!it || !openSet[id]) return false;
    var animate = !opts || opts.animate !== false, side = rail.sideOf(id), at = shown(side).indexOf(it.slot);
    if (it.wait) {                                 /* closed while the others were still leaving: they come back */
      it.wait.cancel(); it.wait = null; it.hold = false;
      delete openSet[id];
      it.pill.setAttribute('aria-expanded', 'false');
      if (edges) fitEdge(side, animate, 'drawer400', { at: at, wait: 0, token: 'drawer400' });
      else flipSlots(function () { it.slot.style.width = ''; }, animate, 'drawerClose');     /* the room it was given */
      emit('close', id);
      return true;
    }
    /* the top rail: the drawer goes up first, then the pills beside it come back (topOpen played backwards) */
    if (animate && !edges && !M.instant && !M.reduced) {
      delete openSet[id];
      it.slot.classList.remove('is-open');
      it.slot.classList.add('is-closing');
      it.pill.setAttribute('aria-expanded', 'false');
      slide(id, false, true);
      if (it.back) it.back.cancel();
      it.back = M.after(inWait(id) / 1000, function () { it.back = null; giveBack([id]); });
      emit('close', id);
      return true;
    }
    var run = function () {
      flipSlots(function () {
        delete openSet[id];
        it.slot.classList.remove('is-open');
        /* the pill comes back UNDER the leaving drawer, which uncovers it (overlay.css); never over its content */
        if (animate) it.slot.classList.add('is-closing');
        it.slot.style.width = '';
        it.slot.style.height = '';
        it.pill.setAttribute('aria-expanded', 'false');
      }, animate, drawerToken(id, false));
      if (edges) {
        if (solo()) rider[side] = id;              /* it rides the group back down under its leaving drawer */
        fitEdge(side, animate, drawerToken(id, false), solo() ? { at: at, wait: inWait(id), token: 'drawer400', liftAfter: inWait(id) } : null);
      }
      slide(id, false, animate);
      if (!rail.isSliding(id)) it.slot.classList.remove('is-closing');
    };
    if (animate) run(); else withoutAnimation(run);
    emit('close', id);
    return true;
  };

  rail.toggle = function (id, opts) {
    var it = items[id];
    if (it && it.action) { it.def.action(); return false; }     /* Stage / Dolly: switch the layout (js/mode.js) */
    return openSet[id] ? rail.close(id, opts) : rail.open(id, opts);
  };
  rail.closeAll = function (opts) { rail.openIds().forEach(function (id) { rail.close(id, opts); }); };

  rail.isOff = function (id) { return !!items[id] && items[id].slot.classList.contains('is-off'); };
  rail.setOff = function (id, off, animate) {
    var it = items[id];
    if (!it || rail.isOff(id) === !!off) return false;
    if (off && openSet[id]) rail.close(id, { animate: false });
    flipSlots(function () { it.slot.classList.toggle('is-off', !!off); if (!off && animate) it.slot.classList.add('is-new'); }, !!animate, 'makeRoom');
    if (!off && animate) { void it.slot.offsetWidth; it.slot.classList.remove('is-new'); }
    if (edges) ['left', 'right'].forEach(function (s) { fitEdge(s, !!animate, 'makeRoom'); paintGroup(s); });
    return true;
  };

  /* Keep open slots as wide as their drawer (the drawer width follows its non-empty columns). */
  rail.refresh = function () {
    if (edges) { refreshEdges(); return; }
    var ids = Object.keys(openSet).filter(function (id) { return !items[id].hold; });     /* not one still waiting for its room */
    var change = ids.some(function (id) { return items[id].slot.style.width !== width(id) + 'px'; });
    if (!change) return;
    flipSlots(function () {
      ids.forEach(function (id) { items[id].slot.style.width = width(id) + 'px'; });
    }, !!stage && !stage.classList.contains('no-anim'), 'makeRoom');
  };

  /* The left and right groups must never overlap. With two-column drawers on both sides (after rail moves) an open
   * drawer on one side can reach the other side's open drawer or pills; then the other side's drawer closes.
   * Widths come from the target sizes, not the animated ones. keepId: the drawer the user is acting on. */
  var EDGE = 59, GAP = 5, PILL = 65;
  function extent(side) {
    var kids = shown(side), sum = 0;
    for (var i = 0; i < kids.length; i++) {
      var id = kids[i].getAttribute('data-drawer');
      sum += (openSet[id] ? width(id) : PILL) + (i ? GAP : 0);
    }
    return sum;
  }
  rail.overlaps = function () {
    if (!groups.left || edges) return false;           /* the side edges never reach each other (2 x 874 < 1920) */
    return EDGE + extent('left') + GAP > window.innerWidth - EDGE - extent('right');
  };
  rail.fit = function (keepId, opts) {
    if (!rail.overlaps()) return false;
    var keepSide = keepId && items[keepId] ? rail.sideOf(keepId) : 'left';
    var other = keepSide === 'left' ? 'right' : 'left', closed = false;
    rail.openIds().forEach(function (o) { if (rail.sideOf(o) === other) { rail.close(o, opts); closed = true; } });
    return closed;
  };

  /* ---------------------------------------------------------------- side edges: fit, recede, heights (OVERLAY-SPEC A3, O8) */
  /* Here the bar is often taller than the app's (Anim with lanes), so the band follows it: the group rests at 390 or
   * higher when its last button would not fit above the bar, and an open drawer may start at 12 instead of 84. The
   * buttons under an open drawer may stand beside the bar where the window is wide enough for that. */
  var PITCH = 70, BAND_GAP = 22;
  function bandTop() { return Math.max(12, Math.min(84, bandBottom() - 700)); }
  function pillBottom() {
    var T = Dolly.transport, side = T && typeof T.side === 'function' ? T.side() : 0;
    return side >= 75 ? window.innerHeight - 8 : bandBottom();
  }
  function shown(side) {
    return groups[side] ? Array.prototype.filter.call(groups[side].children, function (c) { return !c.classList.contains('is-off'); }) : [];
  }
  /* Kara 12-18 "isnt it logical that drawers are always centralised": the buttons of both edges sit in the middle of
   * the window's height (the taller edge decides) and stay there when the timeline drops or comes back. Only a bar
   * that reaches under them (less than 75 px free beside it) lifts them clear of it. */
  function edgeTop() {
    var n = Math.max(shown('left').length, shown('right').length, 1), H = n * PITCH - 5;
    return Math.max(bandTop(), Math.min(Math.round((window.innerHeight - H) / 2), pillBottom() - H));
  }
  rail.edgeTop = edgeTop;
  var TRANSPORT_H = 188, TRANSPORT_BOTTOM = 8;        /* the transport's Replay / Campaths view (C1), until js/transport.js is up */
  /* the band's lower end: 22 px above the transport's docked top (Dolly.transport.top(): its height now, without its move offset) */
  function bandBottom() {
    var T = Dolly.transport, top = T && typeof T.top === 'function' ? T.top() : null;
    if (typeof top !== 'number' || !isFinite(top)) top = window.innerHeight - TRANSPORT_BOTTOM - TRANSPORT_H;
    return top - BAND_GAP;
  }
  rail.band = function () { return { top: bandTop(), bottom: bandBottom() }; };
  /* how low an open drawer may reach: the window's bottom, over the bar (Kara 12-18: "it can just be on top of replay",
   * the bar fades under it). The buttons still rest above the bar. */
  function dropBottom() { return window.innerHeight - 12; }
  /* The card is capped so that, with the group at its highest (top at 84), the drawer AND every other pill of its edge
   * fit the band (Kara 12-12, "Keep them visible": an open drawer never hides the other side pills; a taller card
   * scrolls). Pills above take i pitches, pills below the rest: (n - 1) pitches in all. Only a window too short for
   * even that (the PILL floor) still lets the pills below recede, as before. */
  /* Stage (Kara 12-18): an open side drawer has its edge to itself. The other buttons of that edge slide out of it,
   * the drawer sits centred in the window's height (12-18 evening; a taller one rises to the top of the band and may
   * reach the window's bottom); closing brings them back. Replay keeps
   * the 12-12 rule (every pill stays in sight). */
  function solo() { return edges && Dolly.mode && Dolly.mode.get() === 'stage'; }
  rail.solo = solo;
  /* Stage, the order of things (Kara 12-18: "first each drawer goes left and then the selected goes right").
   * Opening: the other buttons of the edge leave first, a wave from the chosen one outwards (the nearest first; 40 ms a
   * ring, a little less each ring: a wave, not a queue). The drawer comes out as the last ring is mostly gone and rises
   * to the top as it slides. Closing plays it back: the drawer goes in, then the buttons return, the nearest first.
   * The buttons leave and return where they stand; only the chosen one rides the group up and down (stay()). */
  var WAVE = 40, WAVE_DECAY = 0.84, OUT_SEEN = 110, rider = {};
  function inWait(id) { return width(id) > 400 ? 185 : 120; }   /* the drawer is mostly in before the buttons return */
  function ringDelay(d) { var t = 0, g = WAVE; for (var i = 1; i < d; i++) { t += g; g *= WAVE_DECAY; } return t; }
  function drop(it) { if (it.rt) { it.rt.cancel(); it.rt = null; } }
  function later(it, ms, fn) {
    drop(it);
    if (ms > 0) it.rt = M.after(ms / 1000, function () { it.rt = null; fn(); }); else fn();
  }
  function stay(it) {
    if (!edges || !solo()) return 0;
    var side = rail.sideOf(it.def.id);
    return rider[side] === it.def.id || openSet[it.def.id] || !fitS[side] ? 0 : fitS[side].x;
  }
  /* every other button of the edge to its place in `recede`, ring by ring out from slot `at`; the last ring's start */
  function wave(side, at, recede, wait, token) {
    var last = wait;
    shown(side).forEach(function (k, j) {
      if (j === at) return;
      var it = items[k.getAttribute('data-drawer')], on = !!recede[it.def.id], t = wait + ringDelay(Math.abs(j - at));
      if (!on && !it.rc) { drop(it); return; }
      last = Math.max(last, t);
      later(it, t, function () {
        var rs = recedeSpring(it);
        it.pill.classList.toggle('is-receded', on);
        rs.set(on ? 1 : 0, { token: token });
      });
    });
    return last;
  }
  /* opening in Stage: the others go first, then run() brings the drawer out */
  /* Kara 12-18 evening, one move at a time: filmed, a centred drawer slid out AND rose (or sank) 100 px at once, a
   * drift on a diagonal. Now the chosen button glides to its place in the middle while the others leave, and the
   * drawer comes out straight; closing, the drawer goes in first and the button glides home as the others return. */
  var liftT = {};
  function liftAfter(side, ms) {
    if (!liftT) liftT = {};
    if (liftT[side]) { liftT[side].cancel(); liftT[side] = null; }
    var go = function () {
      liftT[side] = null;
      var f = fitSpring(side), pl = edgePlan(side).lift;
      f.token('drawer400'); f.walls(Math.min(0, pl, f.x)); f.set(pl);
      if (f.to !== f.x) f.kick(M.tokens.drawer400.kick);
    };
    if (ms > 0) liftT[side] = M.after(ms / 1000, go); else go();
  }
  function waveOpen(id, side, run) {
    var it = items[id], at = shown(side).indexOf(it.slot);
    var old = rail.openIds().filter(function (o) { return o !== id && rail.sideOf(o) === side; });
    openSet[id] = true;                              /* open now (state, events); its drawer after the wave */
    it.hold = true;
    it.pill.setAttribute('aria-expanded', 'true');
    old.forEach(function (o) { rail.close(o); });    /* the drawer it replaces goes in first */
    rider[side] = id;                                /* the chosen button rides the group to its place */
    capCard(id);
    liftAfter(side, old.length ? inWait(old[0]) : 0);
    drop(it);
    var last = wave(side, at, edgePlan(side).recede, old.length ? inWait(old[0]) : 0, 'drawerClose');
    it.wait = M.after((last + OUT_SEEN) / 1000, function () { it.wait = null; it.hold = false; run(); });
  }
  /* the top rail (Replay), Stage's order: room first, then the drawer. The drawers it replaces go up first and hand
   * their room over in the same move (one sideways glide, not a back and forth). */
  function giveBack(ids) {
    flipSlots(function () { ids.forEach(function (o) { if (!openSet[o]) { items[o].slot.style.width = ''; items[o].slot.style.height = ''; } }); }, true, 'drawerClose');
  }
  function topOpen(id, side) {
    var it = items[id];
    var old = rail.openIds().filter(function (o) { return o !== id && rail.sideOf(o) === side; });
    openSet[id] = true;                              /* open now (state, events); its drawer after the room */
    it.hold = true;
    it.pill.setAttribute('aria-expanded', 'true');
    old.forEach(function (o) { rail.close(o); var ot = items[o]; if (ot.back) { ot.back.cancel(); ot.back = null; } });
    var show = function () {
      it.wait = null; it.hold = false;
      it.slot.classList.remove('is-closing');
      it.slot.classList.add('is-open');
      slide(id, true, true);
      rail.raise();
      it.over = false;                            /* the pill is gone under its drawer: it lets go */
      syncHover(it);
    };
    var room = function () {
      var moved = flipSlots(function () {
        old.forEach(function (o) { if (!openSet[o]) { items[o].slot.style.width = ''; items[o].slot.style.height = ''; } });
        it.slot.style.width = width(id) + 'px';
        rail.fit(id, { animate: true });
      }, true, 'drawerClose');
      if (moved) it.wait = M.after(OUT_SEEN / 1000, show); else show();
    };
    if (old.length) it.wait = M.after(inWait(old[0]) / 1000, room); else room();
  }
  function capCard(id) {
    var it = items[id], kids = shown(rail.sideOf(id)), at = Math.max(0, kids.indexOf(it.slot));
    if (solo()) { it.card.style.maxHeight = Math.max(200, dropBottom() - bandTop()) + 'px'; return; }
    var room = Math.min(dropBottom() - bandTop() - at * PITCH, pillBottom() - bandTop() - Math.max(0, kids.length - 1) * PITCH);
    it.card.style.maxHeight = Math.max(200, room) + 'px';
  }
  /* fitS[side]: how far the group is lifted (px, a spring painted as the group's top; a top, not a transform, so the
   * group makes no stacking context and drawers and floating panels still swap). */
  var fitS = {}, outS = {};
  function fitSpring(side) {
    if (!fitS[side]) fitS[side] = M.spring({ token: 'drawer400', value: 0, min: 0, render: function () { paintGroup(side); } });
    return fitS[side];
  }
  /* where the open drawer of a side wants the group and which pills it pushes out of the band */
  function edgePlan(side) {
    var kids = shown(side), open = null, H = 0, plan = { lift: 0, recede: {} };
    for (var i = 0; i < kids.length; i++) {
      var id = kids[i].getAttribute('data-drawer');
      if (openSet[id]) { open = i; H = items[id].drawer.offsetHeight; break; }
    }
    if (open === null) return plan;
    /* the group lifts until its LAST pill ends at the band (the drawer, then a pitch for each pill below it), so no
     * pill below is pushed out (Kara 12-12, "Keep them visible"); never above 84 */
    var bottom = pillBottom(), rest = edgeTop(), top = rest + open * PITCH, below = kids.length - 1 - open;
    if (solo()) {
      /* Kara 12-18 "way better if every drawer would be centric": the drawer sits in the middle of the window's height;
       * a drawer too tall for that starts at the top of the band and may reach the window's bottom */
      var want = Math.max(bandTop(), Math.min(Math.round((window.innerHeight - H) / 2) + (yOff[kids[open].getAttribute('data-drawer')] || 0), dropBottom() - H));
      plan.lift = top - want;                    /* (12-18 evening: also while it waits, see liftAfter) */
      kids.forEach(function (k, j) { if (j !== open) plan.recede[k.getAttribute('data-drawer')] = true; });
      return plan;
    }
    plan.lift = Math.max(0, Math.min(Math.max(top + H - dropBottom(), top + H + below * PITCH - bottom), rest - bandTop()));
    var y = top - plan.lift + H + GAP;
    for (var j = open + 1; j < kids.length; j++) {
      var o = kids[j].getAttribute('data-drawer');
      if (y + PILL > bottom) plan.recede[o] = true;
      y += PITCH;
    }
    return plan;
  }
  function recedeSpring(it) {
    /* 0..1 (how far the pill is out): rests like an opacity (0.005), 0.45 px of the 90 px slide */
    if (!it.rc) it.rc = M.spring({ token: 'drawerClose', value: 0, kind: 'opacity', min: 0, max: 1, render: function () { paintPill(it); } });
    return it.rc;
  }
  /* the group glides to its place and the pills below the band go or come back, on `token` (the drawer's) */
  function fitEdge(side, animate, token, seq) {
    if (!edges || !groups[side]) return;
    var plan = edgePlan(side), f = fitSpring(side), live = animate !== false && !M.instant && !M.reduced;
    if (!liftT) liftT = {};
    if (liftT[side]) { liftT[side].cancel(); liftT[side] = null; }
    f.token(token || 'drawer400');
    f.walls(Math.min(0, plan.lift, f.x));            /* a centred drawer may sit lower than the buttons' rest; no jump on the way back */
    if (live && seq && seq.liftAfter) liftAfter(side, seq.liftAfter);
    else if (live) { f.set(plan.lift); if (f.to !== f.x) f.kick(M.tokens[token || 'drawer400'].kick); } else f.jump(plan.lift);
    if (live && seq) { wave(side, seq.at, plan.recede, seq.wait || 0, seq.token || 'drawerClose'); return; }
    Array.prototype.forEach.call(groups[side].children, function (slot) {
      var id = slot.getAttribute('data-drawer'), it = items[id], on = !!plan.recede[id];
      drop(it);
      if (!it.rc && !on) return;
      var r = recedeSpring(it);
      it.pill.classList.toggle('is-receded', on);
      if (live) r.set(on ? 1 : 0, { token: 'drawerClose' }); else r.jump(on ? 1 : 0);
    });
  }
  /* Kara 12-18 "make it so you can later manually make the whole drawer go up and down and it snaps at center":
   * Stage, the handle of an open drawer dragged up or down moves the drawer along its edge (a click still closes it;
   * js/layout.js starts the drag). Within Y_NEAR px of the middle it snaps there, as the bar does (mv.js NEAR). Each
   * drawer keeps its place (localStorage) and opens there again; it never leaves the band. */
  var Y_KEY = 'dolly-drawer-y', Y_NEAR = 24, yOff = {};
  try { yOff = JSON.parse(window.localStorage.getItem(Y_KEY) || '{}') || {}; } catch (e) { yOff = {}; }
  rail.drawerY = function (id) { return yOff[id] || 0; };
  rail.moveDrawerY = function (id, off, phase) {
    var it = items[id];
    if (!it || !openSet[id] || !solo()) return 0;
    var H = it.drawer.offsetHeight, c = Math.round((window.innerHeight - H) / 2), lo = bandTop(), hi = Math.max(lo, dropBottom() - H);
    off = Math.max(lo, Math.min(hi, c + off)) - c;
    if (Math.abs(off) < Y_NEAR) off = 0;
    if (off) yOff[id] = Math.round(off); else delete yOff[id];
    if (phase !== 'drag') { try { window.localStorage.setItem(Y_KEY, JSON.stringify(yOff)); } catch (e) { /* private mode */ } }
    var side = rail.sideOf(id), plan = edgePlan(side), f = fitSpring(side);
    f.walls(Math.min(0, plan.lift, f.x));
    if (phase === 'drag' || M.instant || M.reduced) f.jump(plan.lift);
    else if (f.to !== plan.lift || !f.done) f.set(plan.lift, { token: phase === 'cancel' ? 'cancel' : 'drawer400' });
    return yOff[id] || 0;
  };
  rail.fitEdge = function (side, opts) { fitEdge(side, !(opts && opts.animate === false), opts && opts.token); };
  rail.lift = function (side) { return fitS[side] ? fitS[side].x : 0; };
  rail.recedeSpring = function (id) { return items[id] ? recedeSpring(items[id]) : null; };
  rail.isReceded = function (id) { return !!(items[id] && items[id].pill.classList.contains('is-receded')); };
  /* an open side drawer that changes its height (a section collapses, moves in or out): its slot follows at once, in
   * the same frame (the change itself already moves on its own spring), and the group fits again on makeRoom */
  function edgeResized(it) {
    if (!edges || !openSet[it.def.id] || rail.isParked(it.def.id)) return;
    var hgt = it.drawer.offsetHeight + 'px';
    if (it.slot.style.height === hgt) return;
    it.slot.style.height = hgt;
    fitEdge(rail.sideOf(it.def.id), !stage.classList.contains('no-anim'), 'makeRoom');
  }
  function refreshEdges() {
    var animate = !!stage && !stage.classList.contains('no-anim');
    var change = Object.keys(openSet).filter(function (id) { return items[id].slot.style.height !== items[id].drawer.offsetHeight + 'px'; });
    if (!change.length) return;
    flipSlots(function () {
      change.forEach(function (id) { capCard(id); items[id].slot.style.height = items[id].drawer.offsetHeight + 'px'; });
    }, animate, 'makeRoom');
    change.forEach(function (id) { fitEdge(rail.sideOf(id), animate, 'makeRoom'); });
  }

  /* the band moved (the window changes size, or the transport's height changes: js/transport.js calls this on every
   * frame of its makeRoom spring, so the drawers follow it): it follows at once; open side drawers are capped and
   * fitted again */
  function bandMoved() {
    if (!edges) return;
    Object.keys(openSet).forEach(function (id) {
      if (!items[id] || rail.isParked(id)) return;
      capCard(id);
      items[id].slot.style.height = items[id].drawer.offsetHeight + 'px';
    });
    /* a group still gliding keeps gliding, to its new place; a group at rest lands there at once */
    ['left', 'right'].forEach(function (side) {
      var f = fitS[side];
      if (f && !f.done) f.set(edgePlan(side).lift); else fitEdge(side, false);
      paintGroup(side);
    });
  }
  rail.bandMoved = bandMoved;
  window.addEventListener('resize', bandMoved);

  /* ---------------------------------------------------------------- the whole group out of its edge (mode switch) */
  /* outS[side].x: px out (0 = in place). Top rail: up; left edge: to the left; right edge: to the right. */
  function paintGroup(side) {
    var g = groups[side];
    if (!g) return;
    var o = outS[side] ? outS[side].x : 0, lift = edges && fitS[side] ? fitS[side].x : 0;
    o = Math.abs(o) > 0.004 ? Math.round(o * 100) / 100 : 0;
    g.style.transform = !o ? '' : edges ? 'translate3d(' + (side === 'right' ? o : -o) + 'px,0,0)' : 'translate3d(0,' + (-o) + 'px,0)';
    g.style.top = edges ? (Math.round((edgeTop() - lift) * 100) / 100) + 'px' : '';
    if (edges && solo()) Array.prototype.forEach.call(g.children, function (c) { var it = items[c.getAttribute('data-drawer')]; if (it) paintPill(it); });
  }
  rail.groupSpring = function (side) {
    if (!groups[side]) return null;
    if (!outS[side]) outS[side] = M.spring({ token: 'drawerClose', value: 0, render: function () { paintGroup(side); } });
    return outS[side];
  };
  /* everything of the rail to its rest at once (a mode switch swaps the groups while they are out of sight) */
  rail.settle = function () {
    endChain(false);
    Object.keys(items).forEach(function (id) {
      var it = items[id];
      if (it.tx && !it.tx.done) it.tx.jump(it.tx.to);
      it.push = 0;
      if (it.sy && !it.sy.done) it.sy.jump(it.sy.to);
      if (!openSet[id]) it.slot.classList.remove('is-closing');
      if (it.drawer) paintDrawer(it);
      paintSlot(it);
    });
  };
})();
