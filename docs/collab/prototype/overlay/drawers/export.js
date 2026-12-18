/* Dolly overlay prototype - drawers/export.js
 * Figma: Final drawers > Drawer / Export 2185:11363 (810 x 628, two columns). Read-only source of layout and text.
 *   Column / Left  2185:11366
 *     Section / Preview and stills 2185:11367: Row / Preview (gap 8) = Button Play shot (fill) + Screenshot (hero + plate) (hug)
 *     Section / Capture 2185:11374 (title only) + Group / Output settings 2185:11376 (95) + Divider + Group / Record 2185:11390 (60)
 *       -> one section; body 95 + 20 + 1 + 20 + 60 = 196
 *       Row / FPS + speed (gap 16): Field / Video FPS 172 = "FPS" 10 dropdown(fill) "60"; Field / Export speed 172 = "Speed" 10 dropdown "1x"
 *       Row / Fixed-step + encoder (gap 10): Checkbox Fixed-step export (on), Disclosure Encoder and quality (collapsed; Figma writes &, the copy rule is no ampersands)
 *       Group / Record (gap 10): Button Record video (primary, 360), Estimate "480 frames | 8.0 s of video" Inter 12/16 #8B8B93
 *   Column / Right 2185:11394
 *     Section / Camera source 2185:11395 (rows 95) + Divider + Group / RenderLock camera 2185:11405 (62) -> body 198
 *       Field / Source (hug): "Source" 10 dropdown(hug) "Camera path / Bone camera"; Group / Camera files (gap 10): 2 checkboxes off
 *       Group / RenderLock camera (gap 10): "RenderLock camera (.crav)" Inter Medium 12/18 #FFFFFF, Button Export .crav (secondary, 360)
 *     Section / Capture layers 2185:11409 (rows 208)
 *       Group / Depth (gap 10): "Depth" #8B8B93, Depth master (.mov) off, EXR and hint (gap 4): EXR sequence (float) disabled,
 *       Hint (padding-left 20) "Turn on Depth master to use EXR" #8B8B93; Group / Render layers (gap 10): "Layers", World, Players, Effects
 *
 * Kara 12-18 "export doesn't follow our design rules": FPS and Speed are short fixed fields (79, like Updates/s in Camera)
 *   that hug instead of stretching; Play shot and Screenshot are equal (176 + 8 + 176); "RenderLock camera (.crav)" is a
 *   dim group label like Depth and Layers (same job, one look); Depth and Layers sit a row gap (15) apart, not a group gap (10).
 * Behaviour from the dev's dolly_rail_drawers.cpp (tab 4) and USER_GUIDE.md:
 *   option lists (FPS 30 / 60 / 120 / 300 / 600, export speeds 0.05x ... 4x, bitrate 10 / 20 / 40 Mbps, 11 encoders,
 *   Source "Camera path / Bone camera" | "Player POV"), Record video ->
 *   "Finish recording" -> "Finalizing video...", Record POV, the estimate / progress line formats, EXR only with Depth master,
 *   layer takes after the color take (they require Fixed-step export), Export .crav -> "Cancel camera export".
 * Shared state goes through Dolly.store: 'export' (settings), 'recording' (take state, shared with other drawers),
 * 'exportCrav' (the .crav export), 'replay' (Play shot), 'cameras' (shot length).
 */
(function () {
  'use strict';
  var Dolly = window.Dolly;
  var k = Dolly.kit;
  var store = Dolly.store;

  /* ---------------------------------------------------------------- options (dev code) */
  var FPS = [30, 60, 120, 300, 600];
  var SPEEDS = [0.05, 0.1, 0.25, 0.5, 1, 2, 4];
  var BITRATES = [10, 20, 40];
  var ENCODERS = ['Auto (hardware)', 'NVIDIA H.264', 'NVIDIA HEVC', 'Windows H.264', 'CPU H.264', 'CPU HEVC',
    'Intel H.264', 'Intel HEVC', 'AMD H.264', 'AMD HEVC', 'Lossless FFV1'];
  var SRC_PATH = 'Camera path / Bone camera', SRC_POV = 'Player POV';
  var LAYERS = [['world', 'World'], ['players', 'Players'], ['effects', 'Effects']];
  var TICKS_PER_SECOND = 64;          /* same mock rate as store.actions.seekCamera */
  /* Mock numbers (not in the dev code): the last camera holds 0.5 s, so the default four cameras (0 ... 7.5 s) make the
   * 8.0 s shot of the designer's estimate line; Player POV records 10 s (the in-game Replay duration row is not in the design). */
  var HOLD_SECONDS = 0.5;
  var POV_SECONDS = 10;
  var NO_SHOT = 'Capture at least two camera views to record a shot.';   /* dev notice text */

  function speedLabel(v) { return v + 'x'; }
  function fmtInt(n) { return Math.round(n).toLocaleString('en-US'); }

  /* ---------------------------------------------------------------- shared state */
  if (!store.get('export')) {
    store.set('export', {
      fps: 60, speed: 1, fixedStep: true, bitrate: 20, encoder: ENCODERS[0], source: SRC_PATH,
      aeCamera: false, usdCamera: false, depth: false, exr: false, world: false, players: false, effects: false
    });
  }
  if (!store.get('exportCrav')) store.set('exportCrav', { state: 'idle' });

  function X() { return store.get('export'); }
  function patch(p) { store.set('export', Object.assign({}, X(), p)); }
  function rec() { return store.get('recording') || { state: 'idle', frames: 0 }; }
  function recording() { return rec().state === 'recording' || rec().state === 'starting'; }
  function finishing() { return rec().state === 'finalizing'; }
  function busy() { return recording() || finishing(); }
  function playing() { var r = store.get('replay'); return !!(r && r.playing); }
  function cams() { return store.get('cameras') || []; }
  function pov() { return X().source === SRC_POV; }
  function cravBusy() { var c = store.get('exportCrav'); return !!(c && c.state === 'exporting'); }

  /* Shot length in seconds (0 = unknown: a free-camera take). */
  function shotSeconds() {
    if (pov()) return POV_SECONDS;
    var list = cams();
    if (list.length < 2) return 0;
    var last = 0;
    list.forEach(function (c) { if (c.arrive > last) last = c.arrive; });
    return last + HOLD_SECONDS;
  }
  function videoSeconds() { var s = shotSeconds(); return s ? s / X().speed : 0; }
  function takeFrames() { return Math.round(videoSeconds() * X().fps); }

  function leftText(seconds) {
    seconds = Math.max(0, seconds);
    if (seconds >= 60) return 'about ' + Math.max(1, Math.round(seconds / 60)) + ' min left';
    return 'about ' + Math.max(1, Math.ceil(seconds)) + ' s left';
  }
  /* "480 frames | 8.0 s of video", while recording "120 / 480 frames | about 6 s left", or "4.2 s  |  252 frames". */
  function estimateText() {
    var r = rec();
    if (recording()) {
      if (r.total) return fmtInt(Math.floor(r.frames || 0)) + ' / ' + fmtInt(r.total) + ' frames \u00B7 ' + leftText((r.total - (r.frames || 0)) / (r.rate || 1));
      return (r.elapsed || 0).toFixed(1) + ' s  |  ' + fmtInt(Math.floor(r.frames || 0)) + ' frames';
    }
    var frames = takeFrames();
    if (!frames) return NO_SHOT;
    return fmtInt(frames) + ' frames \u00B7 ' + videoSeconds().toFixed(1) + ' s of video';
  }

  /* ---------------------------------------------------------------- Play shot (mock replay playback) */
  var playTimer = 0;
  function stopShot() {
    if (playTimer) { clearInterval(playTimer); playTimer = 0; }
    if (playing()) store.update('replay', function (r) { return Object.assign({}, r, { playing: false, paused: true }); });
  }
  function playShot() {
    var list = cams(), secs = shotSeconds();
    if (list.length < 2 || !secs) return;
    var start = Infinity;
    list.forEach(function (c) { if (c.arrive < start) start = c.arrive; });
    var t0 = Date.now(), tick0 = Math.round(start * TICKS_PER_SECOND);
    store.update('replay', function (r) { return Object.assign({}, r, { playing: true, paused: false, tick: tick0 }); });
    k.toast('Playing shot');
    clearInterval(playTimer);
    playTimer = setInterval(function () {
      if (!playing()) { clearInterval(playTimer); playTimer = 0; return; }   /* paused elsewhere (Camera drawer) */
      var t = (Date.now() - t0) / 1000;
      if (t >= secs) { stopShot(); return; }
      store.update('replay', function (r) { return Object.assign({}, r, { tick: tick0 + Math.round(t * TICKS_PER_SECOND) }); });
    }, 100);
  }

  /* ---------------------------------------------------------------- recording (mock take: color, then each ticked layer) */
  var recTimer = 0, finTimer = 0;
  function setRec(o) { store.set('recording', o); }
  function startPass(passes, index) {
    var total = takeFrames();
    var wall = total ? Math.min(videoSeconds(), 10) : 0;           /* a pass takes at most 10 s in the prototype */
    var r = { state: 'recording', frames: 0, total: total, rate: total ? total / Math.max(0.5, wall) : X().fps,
      elapsed: 0, passes: passes, pass: index };
    setRec(r);
    if (index > 0) k.toast('Recording ' + passes[index] + ' layer');
    var t0 = Date.now();
    clearInterval(recTimer);
    recTimer = setInterval(function () {
      var cur = rec();
      if (cur.state !== 'recording') { clearInterval(recTimer); recTimer = 0; return; }
      var el = (Date.now() - t0) / 1000;
      var frames = el * cur.rate;
      if (cur.total && frames >= cur.total) { endPass(); return; }
      setRec(Object.assign({}, cur, { frames: frames, elapsed: el }));
    }, 100);
  }
  function endPass() {
    clearInterval(recTimer); recTimer = 0;
    var cur = rec(), passes = cur.passes || ['Color'], next = (cur.pass || 0) + 1;
    if (next < passes.length) { startPass(passes, next); return; }
    var frames = Math.floor(cur.total || cur.frames || 0);
    setRec({ state: 'finalizing', frames: frames });
    clearTimeout(finTimer);
    finTimer = setTimeout(function () {
      setRec({ state: 'idle', frames: 0 });
      var extra = passes.length > 1 ? ' and ' + (passes.length - 1) + ' layer take' + (passes.length > 2 ? 's' : '') : '';
      k.toast('Video' + extra + ' saved (' + fmtInt(frames) + ' frames)');
    }, 1500);
  }
  function startRecording() {
    if (busy() || cravBusy()) return;
    stopShot();
    var x = X(), passes = ['Color'];
    var layers = LAYERS.filter(function (l) { return x[l[0]]; }).map(function (l) { return l[1]; });
    if (layers.length && !x.fixedStep) k.toast('Layer takes require Fixed-step export');
    else passes = passes.concat(layers);
    startPass(passes, 0);
  }

  /* ---------------------------------------------------------------- small local pieces (same tokens as kit.css) */
  /* Label + dropdown, as Figma "Field / ..." (label #A6A6A6, gap 10). width: number (dropdown fills the rest) or null (hug). */
  function field(label, dd, width, labelWidth) {
    var f = k.field({ label: label, control: dd, gap: 10, labelWidth: labelWidth });
    f.style.flex = 'none';
    f.style.alignSelf = 'flex-start';
    if (width) f.style.width = width + 'px';
    return f;
  }
  function hug(el) { el.style.alignSelf = 'flex-start'; return el; }
  /* Dec 18: the checkbox rim is the kit's (one for every drawer) */
  function check(o) { var c = k.checkbox(o); c.classList.add('export-check'); return c; }
  /* Muted text line (Estimate: Inter 12 / 16 #8B8B93; Hint: Inter 12 / 18 #8B8B93). */
  function muted(text, lineHeight) {
    return k.h('div', { text: text, style: {
      font: '400 12px/' + lineHeight + 'px var(--font-ui)', color: 'var(--c-text-muted)', whiteSpace: 'pre-wrap' } });
  }

  /* ---------------------------------------------------------------- drawer */
  Dolly.registerDrawer({ id: 'export', title: 'Export', icon: 'export', side: 'right', columns: 2, modes: ['replay', 'stage'] });   /* both layouts, right (OVERLAY-SPEC A2 / A3) */

  /* Preview and stills -------------------------------------------------------------------------------------------- */
  Dolly.registerSection({
    id: 'export.preview-and-stills', drawer: 'export', column: 0, order: 0,
    title: 'Preview and stills', info: 'Output folder and FFmpeg runtime: desktop Export tab.',
    render: function (body) {
      var play = k.button({ label: 'Play shot', type: 'secondary', width: 176, onClick: playShot });
      var shot = k.button({ label: 'Screenshot (hero + plate)', type: 'secondary', width: 176,
        onClick: function () { k.toast('Screenshot saved (hero + plate)'); } });
      body.appendChild(k.row({ gap: 8 }, [play, shot]));
      function sync() {
        play.setDisabled(cams().length < 2 || playing() || pov() || busy());
        shot.setDisabled(busy() || playing() || pov());
      }
      ['replay', 'cameras', 'recording', 'export'].forEach(function (key) { store.subscribe(key, sync); });
      sync();
    }
  });

  /* Capture ------------------------------------------------------------------------------------------------------- */
  Dolly.registerSection({
    id: 'export.capture', drawer: 'export', column: 0, order: 1,
    title: 'Capture', info: null,
    render: function (body) {
      var x = X();
      var fps = k.dropdown({ options: FPS.map(function (v) { return { value: v, label: String(v) }; }), value: x.fps, width: 79,
        title: 'FPS', onChange: function (v) { patch({ fps: v }); } });
      var speed = k.dropdown({ options: SPEEDS.map(function (v) { return { value: v, label: speedLabel(v) }; }), value: x.speed, width: 79,
        title: 'Speed', onChange: function (v) { patch({ speed: v }); } });
      var fixed = check({ label: 'Fixed-step export', checked: x.fixedStep, onChange: function (v) { patch({ fixedStep: v }); } });
      var bitrate = k.dropdown({ options: BITRATES.map(function (v) { return { value: v, label: v + ' Mbps' }; }), value: x.bitrate,
        title: 'Bitrate', onChange: function (v) { patch({ bitrate: v }); } });
      var encoder = k.dropdown({ options: ENCODERS, value: x.encoder, title: 'Encoder', onChange: function (v) { patch({ encoder: v }); } });
      var disc = k.disclosure({ label: 'Encoder and quality', open: false, gap: 15, content: function () {
        return k.stack({ gap: 15 }, [field('Bitrate', bitrate, null, 48), field('Encoder', encoder, null, 48)]   /* one label width: the two boxes start on one line */);
      } });

      var output = k.stack({ gap: 15 }, [
        k.row({ gap: 20 }, [field('FPS', fps, null), field('Speed', speed, null)]),
        k.stack({ gap: 10 }, [hug(fixed), disc])
      ]);
      var recBtn = k.button({ label: 'Record video', type: 'primary', width: '100%', onClick: function () {
        if (recording()) endPass(); else startRecording();
      } });
      var estimate = muted('', 16);
      var record = k.stack({ gap: 10 }, [recBtn, estimate]);
      body.appendChild(k.stack({ gap: 20 }, [output, k.divider(), record]));

      function sync() {
        var cur = X();
        fps.setValue(cur.fps); speed.setValue(cur.speed); fixed.setValue(cur.fixedStep);
        bitrate.setValue(cur.bitrate); encoder.setValue(cur.encoder);
        recBtn.setLabel(recording() ? 'Finish recording' : finishing() ? 'Finalizing video...' : pov() ? 'Record POV' : 'Record video');
        recBtn.setDisabled(finishing() || (!recording() && cravBusy()));
        var inert = busy() || playing();
        [fps, speed, fixed, bitrate, encoder].forEach(function (c) { c.setDisabled(inert); });
        estimate.textContent = estimateText();
      }
      ['export', 'recording', 'cameras', 'replay', 'exportCrav'].forEach(function (key) { store.subscribe(key, sync); });
      sync();
    }
  });

  /* Camera source ------------------------------------------------------------------------------------------------- */
  Dolly.registerSection({
    id: 'export.camera-source', drawer: 'export', column: 1, order: 2,
    title: 'Camera source', info: null,
    render: function (body) {
      var x = X();
      var source = k.dropdown({ options: [SRC_PATH, SRC_POV], value: x.source, title: 'Source',
        onChange: function (v) { patch({ source: v }); } });
      var ae = check({ label: 'Export After Effects camera (.jsx)', checked: x.aeCamera, onChange: function (v) { patch({ aeCamera: v }); } });
      var usd = check({ label: 'Export USD camera (.usda)', checked: x.usdCamera, onChange: function (v) { patch({ usdCamera: v }); } });
      var rows = k.stack({ gap: 15 }, [field('Source', source, null), k.stack({ gap: 10 }, [hug(ae), hug(usd)])]);

      var sub = k.label('RenderLock camera (.crav)', { tone: 'muted' });
      k.tooltip(sub, 'Saves this shot\'s camera as .crav beside your video output, without recording video. Normal speed; uses Video FPS.');
      var cravTimer = 0;
      var crav = k.button({ label: 'Export .crav', type: 'secondary', width: '100%', onClick: function () {
        if (cravBusy()) {
          clearTimeout(cravTimer);
          store.set('exportCrav', { state: 'idle' });
          k.toast('Camera export cancelled');
          return;
        }
        store.set('exportCrav', { state: 'exporting' });
        cravTimer = setTimeout(function () {
          store.set('exportCrav', { state: 'idle' });
          k.toast('Camera saved as .crav beside your video output');
        }, 2500);
      } });
      var renderlock = k.stack({ gap: 10 }, [hug(sub), crav]);
      body.appendChild(k.stack({ gap: 20 }, [rows, k.divider(), renderlock]));

      function sync() {
        var cur = X();
        source.setValue(cur.source); ae.setValue(cur.aeCamera); usd.setValue(cur.usdCamera);
        var inert = busy() || playing() || cravBusy();
        [source, ae, usd].forEach(function (c) { c.setDisabled(inert); });
        crav.setLabel(cravBusy() ? 'Cancel camera export' : 'Export .crav');
        crav.setDisabled(!cravBusy() && (busy() || playing() || pov() || cams().length < 2));
      }
      ['export', 'recording', 'cameras', 'replay', 'exportCrav'].forEach(function (key) { store.subscribe(key, sync); });
      sync();
    }
  });

  /* Capture layers ------------------------------------------------------------------------------------------------ */
  Dolly.registerSection({
    id: 'export.capture-layers', drawer: 'export', column: 1, order: 3,
    title: 'Capture layers', info: null,
    render: function (body) {
      var x = X();
      var depth = check({ label: 'Depth master (.mov)', checked: x.depth, onChange: function (v) {
        patch(v ? { depth: true } : { depth: false, exr: false });   /* EXR is only selectable with Depth master */
      } });
      var exr = check({ label: 'EXR sequence (float)', checked: x.exr, disabled: !x.depth, onChange: function (v) { patch({ exr: v }); } });
      /* UX5: the hint is a kit.reveal. It used to be cut in and out (`hidden`), and the Layers group, the drawer's
       * lower edge and its handle jumped 22 px (the 18 px line and the 4 px gap above it). Now that height opens on
       * `expand` and closes on `collapse`. gap 4 = the gap of the stack it stands in, below. */
      var hint = k.reveal(k.h('div', { style: { paddingLeft: '20px' } }, muted('Turn on Depth master to use EXR', 18)), { gap: 4, shown: !x.depth });
      var layerBoxes = LAYERS.map(function (l) {
        return hug(check({ label: l[1], checked: x[l[0]], onChange: function (v) { var p = {}; p[l[0]] = v; patch(p); } }));
      });
      body.appendChild(k.stack({ gap: 15 }, [
        k.stack({ gap: 10 }, [
          hug(k.label('Depth', { tone: 'muted' })),
          hug(depth),
          k.stack({ gap: 4 }, [hug(exr), hug(hint)])
        ]),
        k.stack({ gap: 10 }, [hug(k.label('Layers', { tone: 'muted' }))].concat(layerBoxes))
      ]));

      function sync() {
        var cur = X(), inert = busy() || playing();
        depth.setValue(cur.depth); exr.setValue(cur.exr);
        depth.setDisabled(inert);
        exr.setDisabled(inert || !cur.depth);
        hint.setShown(!cur.depth, !k.keyed());     /* the hint explains the disabled EXR box; it goes once EXR can be ticked (ticked with a key: at once) */
        LAYERS.forEach(function (l, i) { layerBoxes[i].setValue(cur[l[0]]); layerBoxes[i].setDisabled(inert); });
      }
      ['export', 'recording', 'replay'].forEach(function (key) { store.subscribe(key, sync); });
      sync();
    }
  });
})();
