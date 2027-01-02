// pixfrog web UI demo: a box in the browser (GitHub Pages, no hardware).
//
// Loaded before the SPA. Answers what the SPA asks a real box: fetch() and
// XMLHttpRequest on /api/..., the /api/ws WebSocket, the two downloads. The
// state starts from tools/demo/snapshot.json (the firmware's own answers,
// captured from the host build) and lives in this browser: every change is
// kept in localStorage, so a show prepared here survives a reload and leaves
// as a configuration or show file (Maintenance) to import on a box. Nothing
// leaves the browser. What the outputs show is drawn by the firmware's own
// code, the page's drawing engine (engine.wasm, components/web_config/engine).
(function () {
  'use strict';
  var SNAP = window.PF_SNAPSHOT;
  var STORE = 'pf-demo-box';
  var S = (function () {  // the box's state: what this browser kept, else the snapshot
    try {
      var kept = JSON.parse(localStorage.getItem(STORE) || 'null');
      if (kept && kept.config && kept.config.version === SNAP.config.version && kept.config.triggers) return kept;
    } catch (e) {}
    return JSON.parse(JSON.stringify(SNAP));
  })();
  var T0 = Date.now();
  var FX_SOLID = 0;
  var saveTimer = null, writes = 0;
  function save() {
    try { localStorage.setItem(STORE, JSON.stringify({ config: S.config, playlist: S.playlist, fseq_files: S.fseq_files, status: S.status, logs: S.logs, fixture: S.fixture, diag: S.diag })); } catch (e) {}
  }
  function persist() {  // after a write: soon, once, and never in the way
    writes += 1;
    if (saveTimer) return;
    saveTimer = setTimeout(function () { saveTimer = null; save(); }, 300);
  }
  // A reload or a closed tab inside those 300 ms would lose the last write:
  // what is pending is written at once on the way out.
  window.addEventListener('pagehide', function () {
    if (!saveTimer) return;
    clearTimeout(saveTimer);
    saveTimer = null;
    save();
  });
  function forget() {  // and nothing pending may write it back on the way out
    if (saveTimer) { clearTimeout(saveTimer); saveTimer = null; }
    try { localStorage.removeItem(STORE); } catch (e) {}
  }

  function clone(v) { return JSON.parse(JSON.stringify(v)); }
  function ok(extra) { return Object.assign({ ok: true }, extra || {}); }
  function bad(code, msg) { return { __status: code, __text: msg }; }
  // What a file may leave out, and its scenes as the firmware keeps them.
  function complete(c) {
    ['palettes', 'triggers'].forEach(function (k) { if (!c[k]) c[k] = clone(SNAP.config[k]); });
    ['groups', 'stage', 'midi'].forEach(function (k) { if (!c[k]) c[k] = []; });
    c.scenes.forEach(tidyScene);
  }
  complete(S.config);

  // ── the box's routes ──────────────────────────────────────────────────────
  function configJson() {
    var c = clone(S.config);
    c.active_scene = S.status.active_scene;
    c.playlist = clone(S.playlist);
    return c;
  }
  function backupJson() {
    var c = S.config;
    return { backup_version: 4, firmware: c.version + ' (demo)', global: clone(c.global),
             channels: clone(c.channels), effects: clone(c.effects), palettes: clone(c.palettes),
             scenes: clone(c.scenes), triggers: clone(c.triggers), live_layout: clone(c.live_layout),
             control: clone(c.control), playlist: clone(S.playlist), groups: clone(c.groups || []),
             profiles: clone(c.profiles || []), stage: clone(c.stage), midi: clone(c.midi) };
  }
  // A profile as the box exports it (OFL JSON, GET /api/profile/<n>/fixture):
  // the channels in order, each with its value ranges — the sketch the DMX
  // chart and the patch sheet read, after the firmware's own ladders.
  function profileFixture(pf) {
    var names = {}, avail = {}, mode = [];
    function gen(c) { return { type: 'Generic', comment: c }; }
    function range(lo, hi, cap) { cap.dmxRange = [lo, hi]; return cap; }
    function shut(effect, lo, hi, s0, s1) { var c = { type: 'ShutterStrobe', shutterEffect: effect }; if (s0) { c.speedStart = s0; c.speedEnd = s1; } return range(lo, hi, c); }
    function bank(none, colour) {
      var caps = [range(0, 0, gen(none)), range(1, 7, gen(colour))];
      S.config.effects.forEach(function (e, i) { caps.push(range(8 * (i + 1), 8 * (i + 1) + 7, { type: 'Effect', effectName: e.name })); });
      if (8 * (S.config.effects.length + 1) <= 255) caps.push(range(8 * (S.config.effects.length + 1), 255, { type: 'NoFunction' }));
      return caps;
    }
    var waves = ['the effect\'s own', 'no phaser', 'sine', 'cosine', 'ramp up', 'ramp down', 'triangle', 'PWM', 'bump'];
    var own = function (what) { return [range(0, 0, { type: 'NoFunction' }), range(1, 255, gen(what))]; };
    (pf.slots || []).forEach(function (sl) {
      var fn = sl.fn, col = (sl.index || 0) + 1, cap = null, name = null, fine = false;
      switch (fn) {
        case 'dimmer': name = 'Dimmer'; cap = { capability: { type: 'Intensity' } }; fine = !!sl.fine; break;
        case 'red': case 'green': case 'blue': name = fn[0].toUpperCase() + fn.slice(1) + (col > 1 ? ' ' + col : ''); cap = { capability: { type: 'ColorIntensity', color: name.split(' ')[0] } }; break;
        case 'white': name = 'White'; cap = { capability: { type: 'ColorIntensity', color: 'White' } }; break;
        case 'shutter': name = 'Shutter'; cap = { capabilities: [shut('Closed', 0, 31), shut('Open', 32, 63), shut('Strobe', 64, 95, '1Hz', '25Hz'), shut('Open', 96, 127), shut('Pulse', 128, 159, '0.5Hz', '10Hz'), shut('Open', 160, 191), shut('RandomStrobe', 192, 223, '1Hz', '20Hz'), shut('Open', 224, 255)] }; break;
        case 'strobe': name = 'Strobe'; cap = { capabilities: [shut('Open', 0, 9), shut('Strobe', 10, 255, '1Hz', '25Hz')] }; break;
        case 'bank': name = 'Effect'; cap = { capabilities: bank('No effect: colour 1, steady (its pixels, under pixel mapping)', 'Colour 1, steady') }; break;
        case 'speed': name = 'Speed'; cap = { capabilities: [range(0, 0, { type: 'NoFunction' }), range(1, 127, { type: 'EffectSpeed', speedStart: '1/10 of the stored tempo', speedEnd: 'the stored tempo' }), range(128, 128, gen('The stored tempo')), range(129, 255, { type: 'EffectSpeed', speedStart: 'the stored tempo', speedEnd: '10x the stored tempo' })] }; break;
        case 'param': name = 'Adjust'; cap = { capabilities: [range(0, 0, { type: 'NoFunction' }), range(1, 255, { type: 'EffectParameter', parameterStart: 'low', parameterEnd: 'high' })] }; break;
        case 'ph_wave': name = 'Phaser wave'; cap = { capabilities: waves.map(function (w, i) { return range(8 * i, 8 * i + 7, gen(w)); }).concat([range(72, 255, { type: 'NoFunction' })]) }; break;
        case 'ph_rate': name = 'Phaser rate'; cap = { capabilities: own('rate override') }; break;
        case 'ph_spread': name = 'Phaser spread'; cap = { capabilities: own('spread override') }; break;
        case 'ph_width': name = 'Phaser width'; cap = { capabilities: own('width override') }; break;
        case 'ph_attack': name = 'Phaser attack'; cap = { capabilities: [range(0, 0, { type: 'NoFunction' }), range(1, 1, gen('none (hard edge)')), range(2, 255, gen('share of the lit part'))] }; break;
        case 'ph_decay': name = 'Phaser decay'; cap = { capabilities: [range(0, 0, { type: 'NoFunction' }), range(1, 1, gen('none (hard edge)')), range(2, 255, gen('share of the lit part'))] }; break;
        case 'block': case 'groups': case 'wings': name = fn[0].toUpperCase() + fn.slice(1); cap = { capabilities: [range(0, 0, { type: 'NoFunction' }), range(1, 1, gen('off')), range(2, 255, gen('N'))] }; break;
        case 'fx_fade': name = 'Effect fade'; cap = { capabilities: [range(0, 0, { type: 'NoFunction' }), range(1, 255, gen('Effect change crossfade, value x 0.1 s'))] }; break;
        default: name = 'Spare'; cap = { capability: { type: 'NoFunction' } };
      }
      var n = name, k = 2;
      while (avail[n]) n = name + ' ' + (k++);
      if (fine) cap.fineChannelAliases = [n + ' fine'];
      avail[n] = cap; mode.push(n);
      if (fine) mode.push(n + ' fine');
    });
    return { $schema: 'https://raw.githubusercontent.com/OpenLightingProject/open-fixture-library/master/schemas/fixture.json',
             name: 'pixfrog ' + (pf.name || 'fixture'), categories: ['Pixel Bar'], meta: { authors: ['pixfrog (demo)'] },
             availableChannels: avail, modes: [{ name: mode.length + '-channel', channels: mode }] };
  }
  // How a part, or a look, crosses the stage: nothing when it does not.
  function crossing(p) {
    return !p.across || p.across === 'off' ? {}
         : { across: p.across, turn: p.turn || 0, x: p.x != null ? p.x : 128, y: p.y != null ? p.y : 128, phaser_only: !!p.phaser_only };
  }
  // A scene as the firmware keeps it: one part for a place of a layer, the first; and
  // a blend and a level for each layer it uses.
  function tidyScene(sc) {
    var seen = {}, top = 0;
    sc.parts = (sc.parts || []).map(function (p) {
      return Object.assign({ group: p.group >= 0 ? p.group : -1, layer: p.layer | 0, effect: p.effect | 0, palette: p.palette >= 0 ? p.palette : -1,
                             fixture_mode: p.fixture_mode || 'each', reverse: !!p.reverse }, crossing(p));
    }).filter(function (p) {
      var at = p.layer + ':' + p.group, first = !seen[at];
      seen[at] = true;
      top = Math.max(top, p.layer);
      return first;
    });
    for (var l = 0, was = sc.layers || [], now = sc.layers = []; l <= top; ++l) now.push(Object.assign({ blend: 'cover', level: 100 }, was[l]));
    return sc;
  }
  function inUse(what, i) {
    return S.config.scenes.some(function (sc) { return sc.parts.some(function (p) { return p[what] === i; }); })
        || S.config.triggers.some(function (g) { return g.scene < 0 && g[what] === i; });
  }
  // What is numbered follows an edit of its list — a "scene", an "effect", a
  // "palette", a "trigger": `fn` gives its new number, null when it is gone. The
  // scenes' parts, the triggers and the MIDI map.
  function renumber(what, fn) {
    function follow(p) { if (p[what] >= 0) { var x = fn(p[what]); p[what] = x === null ? -1 : x; } }
    if (what !== 'scene') S.config.scenes.forEach(function (sc) { sc.parts.forEach(follow); });
    S.config.triggers.forEach(follow);
    S.config.midi = S.config.midi.map(function (l) {
      var m = l.match(new RegExp('^(\\S+ ' + what + ':)(\\d+)(.*)$')), x = m && fn(+m[2]);
      return !m ? l : x === null ? null : m[1] + x + m[3];
    }).filter(Boolean);
  }
  function renumberScenes(fn) {
    renumber('scene', fn);
    return edit(function (b) {
      b.rows.forEach(function (r) { if (r.scene >= 0) { var x = fn(r.scene); if (x === null) drop(r); else r.scene = x; } });
    });
  }
  function without(i) { return function (x) { return x > i ? x - 1 : x === i ? null : x; }; }
  function moved(a, b) {
    return function (x) { return x === a ? b : a < b && x > a && x <= b ? x - 1 : b < a && x >= b && x < a ? x + 1 : x; };
  }
  // The lists of looks and of triggers, edited alike: one entry, add, move.
  function bankRoute(p, body, list, what, blank, max) {
    var m = p.match(/^(\d+)(\/delete)?$/);
    if (m) {
      var i = +m[1];
      if (!list[i]) return bad(404, 'no such ' + what);
      if (m[2]) {
        if (inUse(what, i)) return bad(409, what + ' in use');
        list.splice(i, 1);
        renumber(what, without(i));
        return ok();
      }
      Object.keys(body).forEach(function (k) { list[i][k] = body[k]; });
      return ok();
    }
    if (p === 'add') {
      if (list.length >= max) return bad(409, what + ' list full');
      list.push(Object.assign(blank, body));
      return ok({ index: list.length - 1 });
    }
    var a = body.from, b = body.to;
    if (!(a in list) || !(b in list)) return bad(400, what + ' index');
    list.splice(b, 0, list.splice(a, 1)[0]);
    renumber(what, moved(a, b));
    return ok();
  }
  // ── what plays, and the live controls ─────────────────────────────────────
  // After the firmware's own rules (dmx_manager/src/board_logic.h and
  // picture_logic.h), without the fades. The status is the state: its "rows" are
  // what each place of a layer is asked, a place being a group or everything (-1).
  // `turn`, kept with them: when it was taken — between two groups the later shows.
  var LIVE = -2, SAME = -2, BLACK = -3;  // the scene of a look by hand; two effects
  var TINTS = ['palette', 'colors', 'slots'], SHOWS = TINTS.concat('effect', 'generator');
  var SHAPE = ['param', 'generator', 'wave', 'rate', 'spread', 'width', 'attack', 'decay', 'block', 'groups', 'wings'];
  var presses = [], clock = { at: 0, last: Date.now() };
  function asks(set, fields) { return fields.some(function (k) { return set[k] != null; }); }
  function shows(r) { return !!r && r.scene !== -1; }
  function board() { return { rows: clone(S.status.show.rows), layers: clone(S.status.show.layers) }; }
  function setBoard(b) {
    var sh = S.status.show;
    b.rows.forEach(function (r) { if (r.scene === LIVE && !asks(r.set, SHOWS)) r.scene = -1; });  // over: nobody asks a look of it
    sh.rows = b.rows.filter(function (r) { return shows(r) || Object.keys(r.set).length; })
                    .sort(function (x, y) { return x.layer - y.layer || x.group - y.group; });
    sh.layers = b.layers;
    S.status.active_scene = sh.rows.map(function (r) { return r.scene; }).filter(function (n) { return n >= 0; }).concat([-1])[0];
  }
  function edit(fn) { var b = board(); fn(b); setBoard(b); return ok(); }
  function rowAt(b, l, g) { return b.rows.filter(function (r) { return r.layer === l && r.group === g; })[0]; }
  function place(b, l, g) {
    var r = rowAt(b, l, g);
    if (!r) b.rows.push(r = { layer: l, group: g, scene: -1, set: {}, turn: 0 });
    return r;
  }
  function turns(b) { return b.rows.reduce(function (m, r) { return Math.max(m, r.turn || 0); }, 0); }
  function drop(r) { r.scene = -1; r.set = {}; }
  // `on`: the places, bit 0 = everything and g + 1 = a group, none = all of them; and
  // the layer, -1 = all of them.
  function covers(on, r) { return (on.layer < 0 || on.layer === r.layer) && (!on.rows || (on.rows >> (r.group + 1)) & 1); }
  function partAt(sc, l, g) { return sc.parts.filter(function (p) { return p.layer === l && p.group === g; })[0]; }
  function layerFor(sc, l) { return !sc.parts.length || sc.parts.some(function (p) { return p.layer === l; }) ? l : sc.parts[0].layer; }
  function partFor(sc, l, g) {  // on a place it may have nothing for
    l = layerFor(sc, l);
    return partAt(sc, l, g) || partAt(sc, l, -1) || sc.parts[0];
  }
  function startScene(b, n, on) {
    var sc = S.config.scenes[n], all = !on.rows, named = on.layer >= 0, from = turns(b);
    var whole = all && (named || partAt(sc, 0, -1));
    b.layers.forEach(function (_, l) {
      if (named && l !== on.layer) return;
      var of = named ? layerFor(sc, l) : l, there = sc.parts.some(function (p) { return p.layer === of; }), took = false, alone = true;
      for (var g = -1; g < S.config.groups.length; ++g) {
        var p = all ? partAt(sc, of, g) : (on.rows >> (g + 1)) & 1 && there ? partFor(sc, of, g) : null, r = rowAt(b, l, g);
        if (p) {
          Object.assign(place(b, l, g), { scene: n, set: {}, turn: from + 1 + sc.parts.indexOf(p) });
          took = true;
        } else if (whole && r) drop(r);
        else if (shows(r)) alone = false;
      }
      if (took && (all || alone) && !named) b.layers[l] = clone(sc.layers[l] || { blend: 'cover', level: 100 });
    });
  }
  // One that plays as it was stored goes where its parts go now.
  function sceneEdited(b, n, was) {
    var sc = S.config.scenes[n], top = turns(b);
    if (!b.rows.some(function (r) { return r.scene === n && partAt(was, r.layer, r.group); })) return;
    b.rows.forEach(function (r) { if (r.scene === n && partAt(was, r.layer, r.group) && !partAt(sc, r.layer, r.group)) drop(r); });
    sc.parts.forEach(function (p) {
      var r = place(b, p.layer, p.group);
      if (r.scene !== n && !partAt(was, p.layer, p.group)) Object.assign(r, { scene: n, set: {}, turn: ++top });
    });
    b.layers.forEach(function (_, l) {
      if (b.rows.some(function (r) { return r.scene === n && r.layer === l; }) && JSON.stringify(was.layers[l]) !== JSON.stringify(sc.layers[l]))
        b.layers[l] = clone(sc.layers[l] || { blend: 'cover', level: 100 });
    });
  }
  function change(r, set) {
    if ('effect' in set) SHAPE.forEach(function (k) { delete r[k]; });
    if ('palette' in set || 'colors' in set) TINTS.forEach(function (k) { delete r[k]; });
    if (set.mode != null && set.across == null && !r.phaser_only) delete r.across;
    Object.keys(set).forEach(function (k) { if (set[k] == null) delete r[k]; else r[k] = clone(set[k]); });
  }
  function take(b, r, set, light) {
    if (light || !(shows(r) || Object.keys(r.set).length)) r.turn = turns(b) + 1;
    if (light && !shows(r)) r.scene = LIVE;
    change(r.set, set);
  }
  function ride(b, on, set) {
    var l = Math.max(0, on.layer), lights = asks(set, SHOWS), effect = set.effect != null, idle = !b.rows.some(shows);
    if (on.rows) {
      for (var g = -1; g < S.config.groups.length; ++g) if ((on.rows >> (g + 1)) & 1) take(b, place(b, l, g), set, lights);
      return;
    }
    var all = place(b, l, -1);
    b.rows.forEach(function (r) {
      if (r.layer !== l || r.group < 0) return;
      if (effect) drop(r);
      else if (r.scene >= 0 || (shows(r) && !shows(all))) change(r.set, set);
      else {  // it follows everything: what it asked for itself goes
        var undo = {};
        Object.keys(set).forEach(function (k) { undo[k] = null; });
        change(r.set, undo);
      }
    });
    take(b, all, set, lights && (effect || idle));
  }
  // What a place draws: the part, what is asked over it, the group it runs along.
  // Null when it shows nothing.
  function asked(b, l, g) {
    var own = rowAt(b, l, g), all = rowAt(b, l, -1), under = all ? all.set : {}, scenes = S.config.scenes;
    if (!own) return null;
    var set = clone(own.set), part = own.scene >= 0 ? partFor(scenes[own.scene], l, g) : { effect: -1, palette: -1, fixture_mode: g < 0 ? 'each' : 'chain' };
    if (g < 0) return shows(own) ? { part: part, set: set, run: -1 } : null;
    var follows = !shows(own) || (set.effect == null && (own.scene === LIVE || part.effect === SAME));
    if (follows && shows(all)) {
      if (!shows(own) && !Object.keys(set).length) return null;
      if (own.scene >= 0 && part.palette >= 0 && !asks(set, TINTS)) set.palette = part.palette;
      if (asks(set, TINTS)) { under = clone(under); TINTS.forEach(function (k) { delete under[k]; }); }
      return { part: all.scene >= 0 ? partFor(scenes[all.scene], l, -1) : { effect: -1, palette: -1, fixture_mode: 'each' },
               run: asks(set, ['mode', 'across', 'reverse']) ? g : -1, follows: true, set: Object.assign({}, under, set) };
    }
    if (!shows(own)) return null;
    if (own.scene === LIVE) {  // along the group, and the rest from everything
      if (!asks(set, TINTS)) TINTS.forEach(function (k) { if (under[k] != null) set[k] = under[k]; });
      if (!asks(set, TINTS) && all && all.scene >= 0) { var p = partFor(scenes[all.scene], l, -1); if (p.palette >= 0) set.palette = p.palette; }
      if (set.speed == null && under.speed != null) set.speed = under.speed;
    }
    return { part: part, set: set, run: g };
  }
  function rideOver(fx, r) {
    var k = r.speed ? Math.pow(10, (r.speed - 128) / 127) : 1;
    fx = clone(fx); fx.phaser = fx.phaser || {}; fx.matricks = fx.matricks || {};
    ['param', 'generator'].forEach(function (f) { if (r[f] != null) fx[f] = r[f]; });
    ['wave', 'rate', 'spread', 'width', 'attack', 'decay'].forEach(function (f) { if (r[f] != null) fx.phaser[f] = r[f]; });
    ['block', 'groups', 'wings'].forEach(function (f) { if (r[f] != null) fx.matricks[f] = r[f]; });
    fx.speed = Math.min(255, Math.round((fx.speed || 0) * k)); fx.phaser.rate = Math.min(255, Math.round((fx.phaser.rate || 0) * k));
    return fx;
  }
  function lookOf(part, r) {
    var pal = r.colors || (S.config.palettes[r.palette != null ? r.palette : part.palette] || {}).colors;
    var which = r.effect != null ? r.effect : part.effect, bank = S.config.effects[which], cols = which === BLACK ? ['#000000'] : pal || ['#ffffff'];
    var fx = rideOver(bank || { generator: r.generator == null && cols.length > 1 ? 4 : FX_SOLID, colors: cols, speed: 0, param: 0 }, r);
    if (bank && pal) fx.colors = pal.slice(0, bank.colors.length);
    (r.slots || []).forEach(function (c, k) { if (c) fx.colors[k] = c; });
    var way = {};
    ['across', 'turn', 'x', 'y', 'phaser_only'].forEach(function (k) { way[k] = r[k] != null ? r[k] : part[k]; });
    if (r.across == null && r.mode != null && !way.phaser_only) way.across = 'off';
    return Object.assign({ which: which, fx: fx, mode: r.mode || part.fixture_mode, reverse: r.reverse != null ? !!r.reverse : !!part.reverse }, crossing(way));
  }
  // ── triggers: pressed, or on their way out ──
  function pressOf(i) { return presses.filter(function (p) { return p.i === i; })[0]; }
  function letGo(p, when) { p.down = false; p.until = when; }
  function press(i, what) {
    var t = S.config.triggers[i], p = pressOf(i), now = Date.now(), down = p && p.down;
    if (what === 'on') what = down ? 'keep' : 'press';
    if (what === 'keep') { if (p) p.said = now; return; }
    if (what === 'press') {
      if (down && t.mode === 'toggle') return letGo(p, now);
      presses = presses.filter(function (q) { return q !== p; }).concat([{ i: i, down: true, since: now, said: now }]);
    } else if (down && (what === 'off' || t.mode === 'held')) letGo(p, now);
  }
  function settlePresses(now) {
    presses = presses.filter(function (p) {
      var t = S.config.triggers[p.i];
      if (!t) return false;
      if (p.down && t.mode === 'once' && now - p.since >= t.length) letGo(p, p.since + t.length);
      if (p.down && t.mode === 'held' && now - p.said >= 10000) letGo(p, now);  // dmx::kHoldMs
      return p.down || now - p.until < t.fade_out;
    });
    S.status.show.triggers = presses.reduce(function (m, p) { return p.down ? m | 1 << p.i : m; }, 0);
  }
  function pressLevel(p, t, now) {
    function coming(at) { return t.fade_in ? Math.min(1, (at - p.since) / t.fade_in) : 1; }
    return p.down ? coming(now) : coming(p.until) * (t.fade_out ? Math.max(0, 1 - (now - p.until) / t.fade_out) : 0);
  }
  // POST /api/show (web_config/src/api_live.cpp).
  function showCommand(c) {
    var sh = S.status.show, b = board(), G = S.config.groups;
    function listed(list, v) {
      if (typeof v === 'number') return list[v] ? v : -1;
      return list.map(function (x) { return x.name.toLowerCase(); }).indexOf(String(v).toLowerCase());
    }
    var groups = Array.isArray(c.groups) ? c.groups.reduce(function (m, v) { var g = listed(G, v); return g < 0 ? m : m | 1 << g; }, 0) : c.groups | 0;
    if ('groups' in c && !groups && !c.all) return bad(400, 'groups: one at least, or leave it out for everywhere');
    var on = { rows: groups << 1 | (c.all ? 1 : 0), layer: c.layer == null ? -1 : c.layer }, all = !on.rows || c.all;
    var scene = c.scene == null ? -1 : listed(S.config.scenes, c.scene);
    if (c.scene != null && scene < 0) return bad(400, 'scene: one of the scene list, or null');
    if (('level' in c || 'blend' in c) && on.layer < 0) return bad(400, 'level, blend: with a "layer"');
    function there(fn) { b.rows.forEach(function (r) { if (covers(on, r)) fn(r); }); }
    function eachGroup(fn) { G.forEach(function (_, g) { if ((groups >> g) & 1) fn(g); }); }
    if ('fade_ms' in c) sh.fade_ms = c.fade_ms == null ? S.config.global.scene_fade_ms : c.fade_ms;
    if (c.clear) there(function (r) { r.set = {}; });
    if (c.stop != null) there(function (r) { if (r.scene === listed(S.config.scenes, c.stop)) drop(r); });
    if (scene >= 0) startScene(b, scene, on);
    else if ('scene' in c) there(drop);
    if (c.set) ride(b, on, c.set);
    if ('master' in c) { if (all) sh.grand = sh.grand_local = c.master; eachGroup(function (g) { sh.group_master[g] = c.master; }); }
    if ('blackout' in c) {
      var dark = c.blackout === 'toggle' ? (all && !sh.blackout_local) || (sh.group_blackout & groups) !== groups : !!c.blackout;
      if (all) sh.blackout = sh.blackout_local = dark;
      sh.group_blackout = dark ? sh.group_blackout | groups : sh.group_blackout & ~groups;
    }
    if ('strobe_hz' in c) { if (all) sh.strobe_hz = sh.strobe_hz_local = c.strobe_hz; eachGroup(function (g) { sh.group_strobe_hz[g] = c.strobe_hz; }); }
    if ('level' in c) b.layers[on.layer].level = c.level;
    if ('blend' in c) b.layers[on.layer].blend = c.blend;
    Object.keys(c.triggers || {}).forEach(function (k) { var i = listed(S.config.triggers, /^\d+$/.test(k) ? +k : k); if (i >= 0) press(i, c.triggers[k]); });
    settlePresses(Date.now());
    if ('bpm' in c) sh.bpm = c.bpm;
    if (c.beat) clock.at = Math.round(clock.at / 500) * 500;
    if ('freeze' in c) sh.freeze = c.freeze === 'toggle' ? !sh.freeze : !!c.freeze;
    setBoard(b);
    return clone(sh);
  }
  // What plays as a scene: a look tuned by hand joins the banks with it
  // (dmx_manager/src/store_logic.h).
  function storeLive(name) {
    var b = board(), parts = [], C = S.config;
    function bank(list, item, same) {
      for (var i = 0; i < list.length; ++i) if (same(list[i])) return i;
      return list.push(item) - 1;
    }
    b.rows.slice().sort(drawOrder).forEach(function (row) {
      var a = asked(b, row.layer, row.group), r = a && a.set;
      if (!a) return;
      var l = lookOf(a.part, r), p = { group: row.group, layer: row.layer, effect: l.which, palette: r.palette != null ? r.palette : a.part.palette };
      Object.assign(p, { fixture_mode: l.mode, reverse: l.reverse }, crossing(l));
      if (r.colors || r.slots) p.palette = bank(C.palettes, { name: name, colors: l.fx.colors.slice(0, r.colors ? r.colors.length : 4) }, function (x) { return x.colors.join() === l.fx.colors.join(); });
      if (a.follows && a.run < 0 && !asks(row.set, SHAPE.concat('speed'))) {  // the picture of everything, in other colours
        p = { group: row.group, layer: row.layer, effect: SAME, palette: p.palette };
      } else if (l.which !== BLACK && asks(r, SHAPE.concat('speed'))) {
        var fx = rideOver(C.effects[l.which] || l.fx, r);
        fx.name = name;
        p.effect = bank(C.effects, fx, function (x) { return JSON.stringify(Object.assign({}, x, { name: name })) === JSON.stringify(fx); });
      }
      parts.push(p);
    });
    if (!parts.length) return bad(409, 'nothing plays');
    if (parts.length > 12) return bad(409, 'more than 12 looks at once: a scene holds 12 parts');
    C.scenes.push(tidyScene({ name: name, parts: parts, layers: b.layers }));
    return ok({ index: C.scenes.length - 1 });
  }
  function drawOrder(x, y) { return x.layer - y.layer || (y.group < 0) - (x.group < 0) || (x.turn || 0) - (y.turn || 0); }
  var identify = { mask: 0, t0: 0 }, flash = { on: [], t0: 0 };  // outputs in turn; fixtures together
  function bpp(proto) { return proto === 'Off' ? 0 : (proto === 'SK6812' ? 4 : 3); }

  var tell = [];  // sends the status on every open socket
  function route(method, path, body) {
    var r = routeOnce(method, path, body);
    if (method !== 'GET') { persist(); setTimeout(function () { tell.forEach(function (fn) { fn(); }); }, 60); }
    return r;
  }
  function routeOnce(method, path, body) {
    var q = path.indexOf('?');
    var p = q >= 0 ? path.slice(0, q) : path;
    var m;
    if (method === 'GET') {
      if (p === '/api/config') return configJson();
      if (p === '/api/status') return clone(S.status);
      if (p === '/api/diag') return tickDiag();
      if (p === '/api/logs') return { __text: S.logs, __type: 'text/plain' };
      if (p === '/api/fseq/files') return clone(S.fseq_files);
      if (p === '/api/fseq/playlist') return clone(S.playlist);
      if (p === '/api/peers') return [{ name: S.config.global.short_name, ip: location.hostname, port: 80,
                                        fw: S.config.version, self: true }];
      if (p === '/api/control/fixture') return clone(S.fixture);
      if ((m = p.match(/^\/api\/profile\/(\d+)\/fixture$/))) {
        var pf = (S.config.profiles || [])[+m[1]];
        return pf ? profileFixture(pf) : bad(404, 'no such profile');
      }
      if (p === '/api/backup') return backupJson();
      if (p === '/api/coredump') return bad(404, 'no core dump');
      return bad(404, 'not found');
    }
    body = body || {};
    if (p === '/api/global') {
      var g = S.config.global;
      Object.keys(body).forEach(function (k) {
        if (k === 'web_password') g.auth_enabled = !!body[k];
        else if (k in g) g[k] = body[k];
      });
      S.status.name = g.short_name;
      return ok();
    }
    if ((m = p.match(/^\/api\/channel\/(\d)(\/identify)?$/))) {
      var ch = S.config.channels[+m[1]];
      if (!ch) return bad(400, 'channel 0..7');
      if (m[2]) { identify = { mask: 1 << +m[1], t0: Date.now() }; return ok(); }
      if (body.fixtures ? !body.fixtures.length : 'pixel_count' in body) return bad(400, 'fixtures');
      Object.keys(body).forEach(function (k) { if (k in ch) ch[k] = body[k]; });
      // A fixture has every setting; dead LEDs do not count, those left make its pixels.
      ch.leds = ch.pixel_count = 0;
      ch.fixtures = ch.fixtures.map(function (f) {
        var f2 = Object.assign({ reversed: false, brightness: 255, wb: '#ffffff', grouping: 1, profile: 0 }, f);
        if (bpp(ch.protocol) === 4) f2.white = f.white || 'substitute'; else delete f2.white;
        var n = (ch.gaps || []).reduce(function (left, g) {
          return left - Math.max(0, Math.min(f.first + f.count, g[0] + g[1]) - Math.max(f.first, g[0]));
        }, f.count);
        ch.leds += n;
        ch.pixel_count += Math.ceil(n / f2.grouping);
        return f2;
      });
      return ok();
    }
    if (p === '/api/identify' && body.fixtures) { flash = { on: body.fixtures, t0: Date.now() }; return ok(); }
    if (p === '/api/identify') {
      var mask = body.outputs;
      if (mask === undefined) {
        mask = 0;
        S.config.channels.forEach(function (c, i) { if (c.protocol !== 'Off') mask |= 1 << i; });
      }
      identify = { mask: mask, t0: Date.now() };
      return ok({ outputs: mask });
    }
    if (p === '/api/autopatch') {
      // A sketch of the box's layout, in its blocks — the control universe,
      // one universe for the fixtures of each output under fixture control,
      // then the pixels of every output (aligned; whole pixels unless
      // continuous; compact placement is the box's job, not the demo's).
      var uni = body.base || 0, used = 0;
      if (S.config.control.enabled) { S.config.control.universe = uni++; S.config.control.address = 1; used++; }
      var fixUni = body.fix_base >= 0 ? body.fix_base : uni, own = body.fix_base >= 0;
      S.config.channels.forEach(function (c) {
        if (c.protocol === 'Off' || !c.fixture_ctl) return;
        c.fix_universe = fixUni++;
        c.fix_dmx_start = 1;
        used += 1;
      });
      if (!own) uni = fixUni;
      S.config.channels.forEach(function (c) {
        if (body.packing && body.packing !== 'keep') c.packing = body.packing;
        var b = bpp(c.protocol), span = 0;
        if (c.protocol !== 'Off' && c.pixel_map !== false) {
          c.universe_start = uni;
          c.dmx_start = 1;
          span = c.packing === 'continuous' || !c.packing ? Math.ceil(c.pixel_count * b / 512)
                                                          : Math.ceil(c.pixel_count / Math.floor(512 / b));
        } else if (c.protocol !== 'Off' && c.fixture_ctl) { c.universe_start = c.fix_universe; c.dmx_start = 1; }
        c.universes = span + (c.protocol !== 'Off' && c.fixture_ctl ? 1 : 0);
        uni += span;
        used += span;
      });
      return ok({ next_free: uni, universes: used, pool: 72 });
    }
    if (p === '/api/stage') { S.config.stage = clone(body.stage || []); return ok({ stage: S.config.stage }); }
    if (p === '/api/midi') { S.config.midi = clone(body.midi || []); return ok({ midi: S.config.midi }); }
    if ((m = p.match(/^\/api\/effects?\/(.+)$/))) return bankRoute(m[1], body, S.config.effects, 'effect', { name: 'New effect', generator: FX_SOLID, colors: ['#ffffff'], speed: 0, param: 0 }, 31);
    if ((m = p.match(/^\/api\/palettes?\/(.+)$/))) return bankRoute(m[1], body, S.config.palettes, 'palette', { name: 'New palette', colors: ['#ffffff'] }, 63);
    if ((m = p.match(/^\/api\/triggers?\/(.+)$/))) return bankRoute(m[1], body, S.config.triggers, 'trigger', Object.assign(clone(SNAP.config.triggers[0]), { name: 'New trigger' }), 32);
    if (p === '/api/live/layout') { S.config.live_layout = clone(body.live_layout || null); return ok(); }
    if ((m = p.match(/^\/api\/scene\/(\d+)(\/(play|stop|delete))?$/))) {
      var n = +m[1];
      if (!S.config.scenes[n]) return bad(400, 'scene index');
      if (m[3] === 'play') return edit(function (b) { startScene(b, n, { rows: body.group == null ? 0 : 2 << body.group, layer: -1 }); });
      if (m[3] === 'stop') return edit(function (b) { b.rows.forEach(function (r) { if (r.scene === n) drop(r); }); });
      if (m[3] === 'delete') {
        S.config.scenes.splice(n, 1);
        return renumberScenes(without(n));
      }
      var was = clone(S.config.scenes[n]);
      Object.keys(body).forEach(function (k) { S.config.scenes[n][k] = body[k]; });
      tidyScene(S.config.scenes[n]);
      edit(function (b) { sceneEdited(b, n, was); });
      return ok();
    }
    if (p === '/api/scenes/add') {
      if (S.config.scenes.length >= 30) return bad(409, 'scene list full');
      if (body.from === 'live') return storeLive(body.name);
      // Optional body: the new scene's fields (a duplicate sends a whole scene).
      S.config.scenes.push(tidyScene(Object.assign(
        { name: 'New scene', parts: [{ group: -1, effect: 0 }] }, body)));
      return ok({ index: S.config.scenes.length - 1 });
    }
    if (p === '/api/scenes/move') {
      var a = body.from, b = body.to, list = S.config.scenes;
      if (!(a in list) || !(b in list)) return bad(400, 'scene index');
      list.splice(b, 0, list.splice(a, 1)[0]);
      return renumberScenes(moved(a, b));
    }
    if (p === '/api/scenes/stop') return edit(function (b) { b.rows.forEach(drop); });
    if (p === '/api/groups') {
      S.config.groups = clone(body.groups || []);
      var lv = S.status.show;
      lv.group_master = S.config.groups.map(function (_, g) { return lv.group_master[g] == null ? 100 : lv.group_master[g]; });
      lv.group_strobe_hz = S.config.groups.map(function (_, g) { return lv.group_strobe_hz[g] || 0; });
      lv.rows = lv.rows.filter(function (r) { return r.group < S.config.groups.length; });
      return ok();
    }
    if (p === '/api/profiles') {
      // The footprint is the box's to compute: a 16-bit dimmer takes two channels.
      S.config.profiles = clone(body.profiles || []).map(function (pr) {
        pr.footprint = (pr.slots || []).reduce(function (a, sl) { return a + (sl.fn === 'dimmer' && sl.fine ? 2 : 1); }, 0);
        return pr;
      });
      return ok({ profiles: clone(S.config.profiles) });
    }
    if (p === '/api/show') return showCommand(body);
    if (p === '/api/control') { Object.assign(S.config.control, body); return ok(); }
    if (p === '/api/fseq/play') {
      var f = S.status.fseq;
      f.active = body.playlist ? S.playlist.items[0].name : body.filename;
      f.loop = !!body.loop; f.position_ms = 0; f.duration_ms = 60000;
      f.playlist_index = body.playlist ? 0 : -1;
      return ok();
    }
    if (p === '/api/fseq/stop') { S.status.fseq.active = ''; S.status.fseq.position_ms = 0; return ok(); }
    if (p === '/api/fseq/playlist') { S.playlist = clone(body); return ok(); }
    if (p === '/api/fseq/upload') {
      var name = decodeURIComponent((path.match(/name=([^&]+)/) || [])[1] || 'upload.fseq');
      if (S.fseq_files.files.indexOf(name) < 0) S.fseq_files.files.push(name);
      return ok();
    }
    if (p === '/api/restore') {
      ['global', 'channels', 'effects', 'palettes', 'scenes', 'triggers', 'live_layout', 'control', 'groups', 'profiles', 'stage', 'midi'].forEach(function (k) {
        if (k in body) S.config[k] = clone(body[k]);
      });
      complete(S.config);
      S.status.show = clone(SNAP.status.show);
      S.status.show.rows = [];
      presses = [];
      if (body.playlist) S.playlist = clone(body.playlist);
      return ok();
    }
    if (p === '/api/factory-reset') { S = clone(SNAP); forget(); return ok({ rebooting: true }); }
    if (p === '/api/ota') return bad(400, t('demo: no firmware update on a simulated box'));
    if (p === '/api/reboot' || p === '/api/rollback/ack' || p === '/api/loglevel' ||
        p === '/api/audio/test') return ok();
    return bad(404, 'not found');
  }
  function t(s) { return S.config.global.lang === 1 ? 'démo : pas de mise à jour sur un boîtier simulé' : s; }

  // ── a living box: counters, playback, the output preview ──────────────────
  function tickStatus() {
    var st = S.status, up = Math.floor((Date.now() - T0) / 1000);
    st.uptime_s = SNAP.status.uptime_s + up;
    st.fps = S.config.global.refresh_hz - (up % 3 === 0 ? 1 : 0);
    st.artnet_rx = SNAP.status.artnet_rx + up * 250;
    st.sacn_rx = SNAP.status.sacn_rx + up * 40;
    st.osc_running = S.config.global.osc_enabled;
    var f = st.fseq;
    if (f.active) {
      f.position_ms += 1000;
      if (f.position_ms >= f.duration_ms) { if (f.loop || f.playlist_index >= 0) f.position_ms = 0; else f.active = ''; }
    }
    st.identify_channel = identifyChannel();
  }
  function tickDiag() {
    var d = clone(S.diag), up = Math.floor((Date.now() - T0) / 1000);
    d.render.fps = S.status.fps;
    d.render.frames_emitted = (d.render.frames_emitted || 0) + up * 60;
    d.sys.uptime_s = S.status.uptime_s;
    return d;
  }
  function identifyChannel() {
    if (!identify.mask) return -1;
    var idx = Math.floor((Date.now() - identify.t0) / 1500);
    for (var ch = 0; ch < 8; ++ch) if (identify.mask & (1 << ch)) { if (idx-- === 0) return ch; }
    identify.mask = 0;
    return -1;
  }
  // What the outputs show, drawn by the firmware's own engine, which the page
  // brings for its previews (Engine in web_ui.html): the box has one of its
  // own. Dark until it has loaded.
  var engines = [];
  function engine(k) {  // one for what plays, one for the triggers over it
    var E = engines[k];
    if (!E && window.pfEngine) {
      E = engines[k] = { it: window.pfEngine(), rigAt: -1 };
      E.it.load().catch(function () { engines[k] = null; });
    }
    if (!E || !E.it.on()) return null;
    if (E.rigAt !== writes) { E.it.rig(S.config.channels, S.config.groups); E.it.stage(S.config.stage); E.rigAt = writes; }
    return E.it;
  }
  // As if a desk were sending, under what plays.
  var DESK = { generator: 2, colors: ['#ffffff'], speed: 60, param: 0 };
  // The 'L' frame of the firmware's /api/ws, at most `max` samples an output: the
  // layers one over the other, the triggers, the levels, then the identify blinks.
  function ledFrame(max) {
    var e = engine(0), over = engine(1), now = Date.now(), sh = S.status.show, b = board(), o;
    if (!e || !over) return new Uint8Array(2 + 8 * 4).fill(0).map(function (_, i) { return i === 0 ? 76 : i === 1 ? 8 : 0; });
    if (!sh.freeze) clock.at += Math.min(1000, now - clock.last) * sh.bpm / 120;
    clock.last = now;
    settlePresses(now);
    presses.forEach(function (p) { var t = S.config.triggers[p.i]; if (p.down && t.scene >= 0) startScene(b, t.scene, { rows: t.groups << 1, layer: -1 }); });
    function play(on, l, row, run, look, key) { on.effect(look.fx); on.play(l, row + 1, run + 1, look.mode, look.reverse, key, look); }
    e.stop();
    b.layers.forEach(function (y, l) { e.layer(l, y.blend, y.level); });
    if (!shows(rowAt(b, 0, -1))) { e.effect(DESK); e.play(0, 0, 0, 'each', false, 1000); }
    b.rows.sort(drawOrder).forEach(function (r) {
      var a = asked(b, r.layer, r.group);
      if (a && b.layers[r.layer].level) { var l = lookOf(a.part, a.set); play(e, r.layer, r.group, a.run, l, l.which + 16); }
    });
    var out = e.frame(clock.at, max).slice(), seq = identifyChannel(), outs = [];
    for (var at = 2; outs.length < 8; at = outs[outs.length - 1].px + outs[outs.length - 1].n * 3)
      outs.push({ leds: out[at] | out[at + 1] << 8, n: out[at + 2] | out[at + 3] << 8, px: at + 4 });
    // fn(k) for every byte of these fixtures, or of those of the groups of a mask (0 =
    // all there is).
    function bytesOf(list, fn) {
      list.forEach(function (m) {
        var q = outs[m[0]], f = S.config.channels[m[0]].fixtures[m[1]];
        if (!f || !q.leds) return;
        for (var k = q.px + Math.floor((f.first - 1) * q.n / q.leds) * 3, to = q.px + Math.floor((f.first - 1 + f.count) * q.n / q.leds) * 3; k < to; ++k) fn(k);
      });
    }
    function bytes(groups, fn) {
      if (!groups) return outs.forEach(function (q) { for (var k = q.px; k < q.px + q.n * 3; ++k) fn(k); });
      var seen = {};
      bytesOf([].concat.apply([], S.config.groups.filter(function (_, g) { return (groups >> g) & 1; }).map(function (g) { return g.members; }))
        .filter(function (m) { var k = m.join(); return seen[k] ? false : seen[k] = true; }), fn);
    }
    var lit = function (since, hz) { return !hz || (now - since) * hz / 1000 % 1 < .5; };
    presses.forEach(function (p) {
      var t = S.config.triggers[p.i], much = pressLevel(p, t, now) * t.level / 100;
      if (t.scene >= 0) return;
      over.stop(); over.layer(0);
      for (var g = -1, look = lookOf(t, { speed: t.speed || null }); g < S.config.groups.length; ++g)
        if (g < 0 ? !t.groups : (t.groups >> g) & 1) play(over, 0, g, g, look, p.i + 1);
      var px = over.frame(now - p.since, max), dark = !lit(p.since, t.strobe_hz);
      bytes(t.groups, function (k) {
        var x = out[k], v = dark ? 0 : px[k];
        out[k] = t.blend === 'add' ? Math.min(255, x + v * much) : t.blend === 'max' ? Math.max(x, v * much)
               : t.blend === 'mask' ? x * (1 - much + much * v / 255) : x + (v - x) * much;
      });
    });
    function level(groups, v) { if (v < 1) bytes(groups, function (k) { out[k] *= v; }); }
    (S.config.groups || []).forEach(function (_, g) {
      level(1 << g, (sh.group_blackout >> g) & 1 || !lit(0, sh.group_strobe_hz[g]) ? 0 : sh.group_master[g] / 100);
    });
    level(0, sh.blackout || !lit(0, sh.strobe_hz) ? 0 : sh.grand / 100);
    if (seq >= 0) { var q = outs[seq]; out.fill(lit(identify.t0, 2) ? 255 : 0, q.px, q.px + q.n * 3); }
    if (now - flash.t0 < 1500) bytesOf(flash.on, function (k) { out[k] = lit(flash.t0, 2) ? 255 : 0; });
    return out;
  }
  // The dashboard's small preview: the same, as its 'P' frame.
  function previewFrame() {
    var f = ledFrame(64), out = [80, 8], at = 2;
    for (var o = 0; o < 8; ++o) {
      var n = f[at + 2] | f[at + 3] << 8;
      out.push(n);
      for (var k = 0; k < n * 3; ++k) out.push(f[at + 4 + k]);
      at += 4 + n * 3;
    }
    return new Uint8Array(out);
  }
  setInterval(tickStatus, 1000);

  // ── plumbing: fetch, XMLHttpRequest, WebSocket, downloads ─────────────────
  function apiPath(url) { var i = url.indexOf('/api/'); return url.slice(i); }
  function answer(method, url, bodyText) {
    var body;
    try { body = bodyText ? JSON.parse(bodyText) : undefined; } catch (e) { body = bodyText; }
    var r = route(method, apiPath(url), body);
    var status = r && r.__status ? r.__status : 200;
    var text = r && r.__text !== undefined ? r.__text : JSON.stringify(r);
    var type = r && r.__type ? r.__type : (r && r.__status ? 'text/plain' : 'application/json');
    return { status: status, text: text, type: type };
  }
  var realFetch = window.fetch.bind(window);
  window.fetch = function (input, opts) {
    var url = typeof input === 'string' ? input : input.url;
    if (url.indexOf('/api/') !== 0) return realFetch(input, opts);
    opts = opts || {};
    var a = answer((opts.method || 'GET').toUpperCase(), url, typeof opts.body === 'string' ? opts.body : '');
    return new Promise(function (res) {
      setTimeout(function () {
        res(new Response(a.text, { status: a.status, headers: { 'Content-Type': a.type } }));
      }, 40);  // a LAN's round trip
    });
  };

  var RealXHR = window.XMLHttpRequest;
  window.XMLHttpRequest = function () {
    var x = new RealXHR(), fake = null, self = this;
    this.upload = {};
    this.open = function (m, url) {
      if (url.indexOf('/api/') === 0) fake = { method: m, url: url };
      else x.open.apply(x, arguments);
    };
    this.setRequestHeader = function () { if (!fake) x.setRequestHeader.apply(x, arguments); };
    this.send = function (data) {
      if (!fake) { x.onload = self.onload; x.onerror = self.onerror; x.upload.onprogress = self.upload.onprogress; return x.send(data); }
      var total = (data && data.size) || 1, step = 0;
      var timer = setInterval(function () {
        step += 1;
        if (self.upload.onprogress) self.upload.onprogress({ lengthComputable: true, loaded: total * step / 5, total: total });
        if (step < 5) return;
        clearInterval(timer);
        var a = answer(fake.method, fake.url, '');
        self.status = a.status;
        self.responseText = a.text;
        if (self.onload) self.onload();
      }, 120);
    };
  };

  window.WebSocket = function (url) {
    var ws = this, timers = [], leds = false;
    this.readyState = 0;
    this.binaryType = 'blob';
    setTimeout(function () {
      ws.readyState = 1;
      if (ws.onopen) ws.onopen({});
      timers.push(setInterval(function () { if (ws.onmessage && !leds) ws.onmessage({ data: previewFrame().buffer }); }, 200));
      timers.push(setInterval(function () { if (ws.onmessage && leds) ws.onmessage({ data: ledFrame(512).buffer }); }, 40));
      timers.push(setInterval(status, 1000));
      tell.push(status);
    }, 50);
    function status() {
      var st = clone(S.status);
      st.type = 'status';
      if (ws.onmessage) ws.onmessage({ data: JSON.stringify(st) });
    }
    this.send = function (msg) { if (/^leds /.test(msg)) leds = msg[5] === '1'; };
    this.close = function () {
      timers.forEach(clearInterval);
      tell = tell.filter(function (fn) { return fn !== status; });
      ws.readyState = 3;
      if (ws.onclose) ws.onclose({});
    };
  };
  window.WebSocket.OPEN = 1;

  // Downloads: the SPA navigates (backup) or follows a link (fixture).
  function download(url) {
    var a = answer('GET', url, '');
    var name = url.indexOf('/api/backup') === 0 ? 'pixfrog-demo-backup.json' : 'pixfrog-control.json';
    var blob = new Blob([a.text], { type: a.type });
    var link = document.createElement('a');
    link.href = URL.createObjectURL(blob);
    link.download = name;
    document.body.appendChild(link);
    link.click();
    setTimeout(function () { URL.revokeObjectURL(link.href); link.remove(); }, 1000);
  }
  window.pfDemoDownload = download;
  document.addEventListener('click', function (e) {
    var a = e.target.closest && e.target.closest('a[href^="/api/"]');
    if (!a) return;
    e.preventDefault();
    download(a.getAttribute('href'));
  }, true);

  // A banner, so nobody mistakes the demo for a box.
  document.addEventListener('DOMContentLoaded', function () {
    var fr = S.config.global.lang === 1;
    var b = document.createElement('div');
    b.id = 'pf-demo-banner';
    var txt = fr ? 'Démo — boîtier simulé dans votre navigateur. Vos réglages restent dans ce navigateur, rien n\'est envoyé : préparez le show, exportez-le (Maintenance) et importez-le sur le boîtier.'
                 : 'Demo — a simulated box in your browser. Your settings stay in this browser, nothing is sent: prepare the show, export it (Maintenance) and import it on the box.';
    b.innerHTML = '<span>' + txt + '</span> <button id="pf-demo-reset" style="margin-left:10px;background:#08170d;color:#e8b23a;border:0;border-radius:0;padding:3px 9px;font:600 12px Figtree,system-ui,sans-serif;cursor:pointer">' + (fr ? 'Repartir de zéro' : 'Start over') + '</button>';
    b.style.cssText = 'flex:none;padding:7px 16px;background:#e8b23a;color:#08170d;font:600 12.5px Figtree,system-ui,sans-serif;text-align:center';
    document.body.insertBefore(b, document.body.firstChild);
    b.querySelector('#pf-demo-reset').onclick = function () {
      if (!confirm(fr ? 'Oublier les réglages gardés dans ce navigateur et repartir du boîtier de démonstration ?' : 'Forget the settings kept in this browser and start from the demo box again?')) return;
      forget(); location.reload();
    };
  });
})();
