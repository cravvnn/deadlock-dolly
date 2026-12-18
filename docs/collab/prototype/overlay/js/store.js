/* Dolly overlay prototype - store.js
 * window.Dolly.store: tiny shared state so drawers that show the same replay data stay in sync
 * (Camera "Capture camera here" adds a row to the Campaths table, the Export record state, the replay tick ...).
 * Keys and actions are documented in ENGINE.md > Store.
 *
 *   store.get(key)                       current value (treat as read-only; set a new object to change it)
 *   store.set(key, value, {history})     replace and notify; history:true makes the change undoable
 *   store.update(key, fn, {history})     set(key, fn(current))
 *   store.subscribe(key | '*', fn)       fn(value, previous, key); returns an unsubscribe function
 *   store.emit(event, payload) / store.on(event, fn)   one-off events (returns unsubscribe)
 *   store.undo() / store.redo() / store.canUndo() / store.canRedo()   history of keys set with {history:true}
 *   store.actions.*                      shared camera / replay / recording actions (below)
 */
(function () {
  'use strict';
  var Dolly = window.Dolly = window.Dolly || {};

  var data = {};
  var subs = {};
  var events = {};
  var undoStack = [], redoStack = [];
  var HISTORY_LIMIT = 100;

  function notify(key, value, prev) {
    (subs[key] || []).slice().forEach(function (fn) { try { fn(value, prev, key); } catch (e) { console.error(e); } });
    (subs['*'] || []).slice().forEach(function (fn) { try { fn(value, prev, key); } catch (e) { console.error(e); } });
  }

  var store = Dolly.store = {
    get: function (key) { return data[key]; },
    set: function (key, value, opts) {
      var prev = data[key];
      if (opts && opts.history) {
        undoStack.push({ key: key, value: prev, label: opts.label || key });
        if (undoStack.length > HISTORY_LIMIT) undoStack.shift();
        redoStack.length = 0;
      }
      data[key] = value;
      notify(key, value, prev);
      if (opts && opts.history) notify('history', null, null);
      return value;
    },
    update: function (key, fn, opts) { return store.set(key, fn(data[key]), opts); },
    subscribe: function (key, fn) {
      (subs[key] = subs[key] || []).push(fn);
      return function () { var l = subs[key]; var i = l ? l.indexOf(fn) : -1; if (i >= 0) l.splice(i, 1); };
    },
    on: function (event, fn) {
      (events[event] = events[event] || []).push(fn);
      return function () { var l = events[event]; var i = l ? l.indexOf(fn) : -1; if (i >= 0) l.splice(i, 1); };
    },
    emit: function (event, payload) {
      (events[event] || []).slice().forEach(function (fn) { try { fn(payload); } catch (e) { console.error(e); } });
    },
    keys: function () { return Object.keys(data); },
    canUndo: function () { return undoStack.length > 0; },
    canRedo: function () { return redoStack.length > 0; },
    undo: function () {
      var step = undoStack.pop(); if (!step) return false;
      redoStack.push({ key: step.key, value: data[step.key], label: step.label });
      var prev = data[step.key]; data[step.key] = step.value; notify(step.key, step.value, prev); notify('history', null, null);
      return true;
    },
    redo: function () {
      var step = redoStack.pop(); if (!step) return false;
      undoStack.push({ key: step.key, value: data[step.key], label: step.label });
      var prev = data[step.key]; data[step.key] = step.value; notify(step.key, step.value, prev); notify('history', null, null);
      return true;
    }
  };

  /* ---------------------------------------------------------------- heroes (assets/heroes, 96 x 96 PNG) */
  var HEROES = [[1, 'Infernus'], [2, 'Seven'], [3, 'Vindicta'], [4, 'Lady Geist'], [6, 'Abrams'], [7, 'Wraith'], [8, 'McGinnis'],
    [10, 'Paradox'], [11, 'Dynamo'], [12, 'Kelvin'], [13, 'Haze'], [14, 'Holliday'], [15, 'Bebop'], [16, 'Calico'], [17, 'Grey Talon'],
    [18, 'Mo & Krill'], [19, 'Shiv'], [20, 'Ivy'], [25, 'Warden'], [27, 'Yamato'], [31, 'Lash'], [35, 'Viscous'], [50, 'Pocket'],
    [52, 'Mirage'], [58, 'Vyper'], [60, 'Sinclair'], [63, 'Mina'], [64, 'Drifter'], [65, 'Venator'], [66, 'Victor'], [67, 'Paige'],
    [69, 'The Doorman'], [72, 'Billy'], [76, 'Graves'], [77, 'Apollo'], [78, 'Deadman Danny'], [79, 'Rem'], [80, 'Silver'],
    [81, 'Celeste'], [84, 'Rat King'], [85, 'Solomon'], [86, 'Violet'], [88, 'Baba']];
  function pad3(n) { return ('00' + n).slice(-3); }
  Dolly.heroes = HEROES.map(function (h) { var file = pad3(h[0]) + '.png'; return { id: h[0], name: h[1], file: file, src: (Dolly.base || '') + 'heroes/' + file }; });
  Dolly.heroIcon = function (name) {
    for (var i = 0; i < Dolly.heroes.length; i++) if (Dolly.heroes[i].name === name) return Dolly.heroes[i].src;
    return null;
  };

  /* ---------------------------------------------------------------- default state (mock replay matching the Figma frames) */
  function cam(i, arrive, bank) {
    return { id: 'cam-' + i, name: 'Camera ' + ('0' + i).slice(-2), arrive: arrive, aspect: 1.78, bank: bank };
  }
  store.set('replay', { paused: true, playing: false, tick: 3470, speed: 0.25, tickStep: 1 });
  store.set('cameras', [cam(1, 0, 0), cam(2, 2.5, 0), cam(3, 5, 15), cam(4, 7.5, 0)]);
  store.set('selectedCamera', 1);
  store.set('recording', { state: 'idle', frames: 0 });
  /* Players in the replay: slot = the number shown after the hero name, "Ivy (2)". */
  var lineup = ['Infernus', 'Ivy', 'Haze', 'Abrams', 'Seven', 'Lady Geist', 'Vindicta', 'Paradox', 'Dynamo', 'Kelvin', 'Wraith', 'McGinnis'];
  store.set('players', lineup.map(function (name, i) { return { slot: i + 1, hero: name, label: name + ' (' + (i + 1) + ')', icon: Dolly.heroIcon(name) }; }));

  /* ---------------------------------------------------------------- shared actions
   * Camera edits go through history so Campaths Undo / Redo also undo a capture made from the Camera drawer. */
  var nextCam = 5;
  function cams() { return (data.cameras || []).slice(); }
  store.actions = {
    /* Capture a camera at the current view. Inserted after the selected one (end when nothing is selected). */
    captureCamera: function () {
      var list = cams();
      var sel = data.selectedCamera;
      var at = sel >= 0 && sel < list.length ? sel + 1 : list.length;
      var prevArrive = at > 0 ? list[at - 1].arrive : -2.5;
      var c = { id: 'cam-' + nextCam, name: 'Camera ' + ('0' + nextCam).slice(-2), arrive: Math.round((prevArrive + 2.5) * 100) / 100, aspect: 1.78, bank: 0 };
      nextCam++;
      list.splice(at, 0, c);
      store.set('cameras', list, { history: true, label: 'Capture camera' });
      store.set('selectedCamera', at);
      store.emit('camera-captured', c);
      return c;
    },
    replaceCamera: function (index) {
      var list = cams();
      if (index < 0 || index >= list.length) return false;
      list[index] = Object.assign({}, list[index], { replacedAt: Date.now() });
      store.set('cameras', list, { history: true, label: 'Replace camera' });
      return true;
    },
    deleteCamera: function (index) {
      var list = cams();
      if (index < 0 || index >= list.length) return false;
      list.splice(index, 1);
      store.set('cameras', list, { history: true, label: 'Delete camera' });
      store.set('selectedCamera', Math.min(index, list.length - 1));
      return true;
    },
    clearCameras: function () {
      store.set('cameras', [], { history: true, label: 'Clear cameras' });
      store.set('selectedCamera', -1);
    },
    updateCamera: function (index, patch, opts) {
      var list = cams();
      if (index < 0 || index >= list.length) return false;
      list[index] = Object.assign({}, list[index], patch);
      store.set('cameras', list, opts && opts.history === false ? null : { history: true, label: 'Edit camera' });
      return true;
    },
    selectCamera: function (index) { store.set('selectedCamera', index); },
    /* Seek the replay to a camera's arrive time (mock: 64 ticks per second). */
    seekCamera: function (index) {
      var c = cams()[index]; if (!c) return;
      store.update('replay', function (r) { return Object.assign({}, r, { tick: Math.round(c.arrive * 64) }); });
      store.set('selectedCamera', index);
    },
    stepTicks: function (n) {
      store.update('replay', function (r) { return Object.assign({}, r, { tick: Math.max(0, r.tick + n) }); });
    },
    setRecording: function (state, frames) {
      store.set('recording', { state: state, frames: frames || 0 });
    }
  };
})();
