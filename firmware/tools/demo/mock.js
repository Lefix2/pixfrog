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
      if (kept && kept.config && kept.config.version === SNAP.config.version) return kept;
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
  // Looks from before the palettes and the parts' own places — kept by this
  // browser, or in a file. A scene as a whole then played on a group: its
  // first part, along it.
  function upgradeLooks(c) {
    if (!c.palettes) c.palettes = clone(SNAP.config.palettes);
    if (!c.stage) c.stage = [];
    if (!c.midi) c.midi = [];
    c.scenes.forEach(function (sc) {
      if (sc.group >= 0 && sc.parts.length) sc.parts = [Object.assign(sc.parts[0], { group: sc.group })];
      delete sc.group;
      tidyScene(sc);
    });
  }
  upgradeLooks(S.config);

  // ── the box's routes ──────────────────────────────────────────────────────
  function configJson() {
    var c = clone(S.config);
    c.active_scene = S.status.active_scene;
    c.playlist = clone(S.playlist);
    return c;
  }
  function backupJson() {
    var c = S.config;
    return { backup_version: 3, firmware: c.version + ' (demo)', global: clone(c.global),
             channels: clone(c.channels), effects: clone(c.effects), palettes: clone(c.palettes),
             scenes: clone(c.scenes),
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
  // A scene's parts as the firmware keeps them: an output or a group in one
  // part only, a part that plays nowhere dropped — a scene left with none
  // keeps its first, the look it plays on a group it is called on; `mask` is
  // every output its parts play on.
  function tidyScene(sc) {
    var seen = 0, groups = {};
    var all = (sc.parts || []).map(function (p) {
      var g = p.group >= 0 && !groups[p.group] ? p.group : -1, m = p.group >= 0 ? 0 : p.mask & ~seen;
      if (g >= 0) groups[g] = true;
      seen |= m;
      return Object.assign({ mask: m, group: g, effect: p.effect | 0, palette: p.palette >= 0 ? p.palette : -1,
                             fixture_mode: p.fixture_mode || 'each', reverse: !!p.reverse }, crossing(p));
    });
    sc.parts = all.filter(function (p) { return p.mask || p.group >= 0; });
    if (!sc.parts.length && all.length) sc.parts = [all[0]];
    sc.mask = seen;
    return sc;
  }
  function inUse(what, i) {
    return S.config.scenes.some(function (sc) { return sc.parts.some(function (p) { return p[what] === i; }); });
  }
  // What is numbered follows an edit of its list — a "scene", an "effect", a
  // "palette": `fn` gives its new number, null when it is gone. The scenes'
  // parts, and the MIDI map.
  function renumber(what, fn) {
    if (what !== 'scene') S.config.scenes.forEach(function (sc) { sc.parts.forEach(function (p) { if (p[what] >= 0) p[what] = fn(p[what]); }); });
    S.config.midi = S.config.midi.map(function (l) {
      var m = l.match(new RegExp('^(\\S+ ' + what + ':)(\\d+)(.*)$')), x = m && fn(+m[2]);
      return !m ? l : x === null ? null : m[1] + x + m[3];
    }).filter(Boolean);
  }
  function renumberScenes(fn) {
    renumber('scene', fn);
    return edit(function (b) {
      function to(s) { var x = s >= 0 ? fn(s) : s; return x === null ? -1 : x; }
      b.scenes = b.scenes.map(to);
      b.plays = b.plays.map(function (pl) { return [to(pl[0]), pl[1]]; }).filter(function (pl) { return pl[0] !== -1; });
    });
  }
  function without(i) { return function (x) { return x > i ? x - 1 : x === i ? null : x; }; }
  function moved(a, b) {
    return function (x) { return x === a ? b : a < b && x > a && x <= b ? x - 1 : b < a && x >= b && x < a ? x + 1 : x; };
  }
  // The two lists scenes are made from, edited alike: one entry, add, move.
  function bankRoute(p, body, list, what, blank, max) {
    var m = p.match(/^(\d+)(\/delete)?$/);
    if (m) {
      var i = +m[1];
      if (!list[i]) return bad(404, 'no such ' + what);
      if (m[2]) {
        if (inUse(what, i)) return bad(409, what + ' in use by a scene');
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
  // After the firmware's own rules (dmx_manager/src/board_logic.h), without
  // the fades and the fixtures two groups share. The status is the state; the
  // board is that by place, "o0" to "o7" and "g0"…: the scene on each output
  // (-1 none, -2 a live look), those on groups, what is ridden where, and the
  // part a live look started from (`base`: the firmware keeps it to itself).
  var SHOWS = ['effect', 'palette', 'generator', 'colors'], STAYS = ['palette', 'colors', 'speed'];
  var SHAPE = ['param', 'generator', 'wave', 'rate', 'spread', 'width', 'attack', 'decay', 'block', 'groups', 'wings'];
  var STEADY = { mask: 0, group: -1, effect: -1, palette: -1, fixture_mode: 'each', reverse: false };
  var holds = [], clock = { at: 0, last: Date.now() };
  S.status.show = Object.assign(clone(SNAP.status.show), S.status.show);
  function asks(ride, fields) { return !!ride && fields.some(function (k) { return ride[k] != null; }); }
  // fn(place, output | -1, group | -1) for the places of `on`; none named = everywhere.
  function eachPlace(on, fn) {
    var all = !on.outputs && !on.groups;
    for (var o = 0; o < 8; ++o) if (all || (on.outputs >> o) & 1) fn('o' + o, o, -1);
    (S.config.groups || []).forEach(function (_, g) { if (all || (on.groups >> g) & 1) fn('g' + g, -1, g); });
  }
  function board() {
    var sh = S.status.show, b = { scenes: sh.scenes.slice(), plays: clone(sh.plays), rides: {}, base: clone(sh.base || {}) };
    sh.live.forEach(function (r) { eachPlace(r, function (at) { b.rides[at] = clone(r.set); }); });
    return b;
  }
  function setBoard(b) {
    var sh = S.status.show, live = {};
    // A live look nobody asks a look of any more is over.
    b.scenes = b.scenes.map(function (s, o) { return s === -2 && !asks(b.rides['o' + o], SHOWS) ? -1 : s; });
    b.plays = b.plays.filter(function (pl) { return pl[0] !== -2 || asks(b.rides['g' + pl[1]], SHOWS); });
    eachPlace({}, function (at, o, g) {
      var set = b.rides[at] || {}, key = JSON.stringify(set);
      if (key === '{}') return;
      live[key] = live[key] || { outputs: 0, groups: 0, set: set };
      if (o >= 0) live[key].outputs |= 1 << o; else live[key].groups |= 1 << g;
    });
    sh.scenes = b.scenes; sh.plays = b.plays; sh.base = b.base; sh.live = Object.keys(live).map(function (k) { return live[k]; });
    S.status.active_scene = b.scenes.filter(function (n) { return n >= 0; }).concat([-1])[0];
  }
  // The outputs of `mask` show something of their own: over for the groups
  // that have no fixture elsewhere.
  function takeBack(b, mask) {
    b.plays = b.plays.filter(function (pl) { return S.config.groups[pl[1]].members.some(function (m) { return !((mask >> m[0]) & 1); }); });
  }
  function onGroup(b, n, g) { b.plays = b.plays.filter(function (pl) { return pl[1] !== g; }).concat([[n, g]]); }
  function keepRide(b, at) { Object.keys(b.rides[at] || {}).forEach(function (k) { if (STAYS.indexOf(k) < 0) delete b.rides[at][k]; }); }
  function startScene(b, n, on) {
    var sc = S.config.scenes[n];
    takeBack(b, on.outputs || on.groups ? sc.mask & on.outputs : sc.mask);
    eachPlace(on, function (at, o, g) {
      if (o >= 0 ? !((sc.mask >> o) & 1) : !on.groups && !sc.parts.some(function (p) { return p.group === g; })) return;
      if (o >= 0) b.scenes[o] = n; else onGroup(b, n, g);
      keepRide(b, at);
    });
  }
  function stopThere(b, on) {
    takeBack(b, on.outputs || on.groups ? on.outputs : 255);
    eachPlace(on, function (at, o, g) {
      if (o >= 0) b.scenes[o] = -1; else b.plays = b.plays.filter(function (pl) { return pl[1] !== g; });
      keepRide(b, at);
    });
  }
  function stopScene(b, n, on) {  // that one alone, where it plays there
    eachPlace(on, function (at, o, g) {
      if (o >= 0) { if (b.scenes[o] === n) b.scenes[o] = -1; }
      else b.plays = b.plays.filter(function (pl) { return pl[0] !== n || pl[1] !== g; });
    });
  }
  function rideThere(b, on, set) {
    var all = !on.outputs && !on.groups, lights = asks(set, SHOWS);
    var wake = lights && all && !b.plays.length && b.scenes.every(function (n) { return n === -1; });
    if (lights && !all) takeBack(b, on.outputs);
    eachPlace(on, function (at, o, g) {
      var r = b.rides[at] = b.rides[at] || {}, played = b.plays.some(function (pl) { return pl[1] === g; });
      if (o >= 0) {
        if (b.scenes[o] === -1 && (wake || (lights && !all))) { b.scenes[o] = -2; b.base[at] = STEADY; }
      } else if (lights && !all && !played) {  // from what its first fixture shows
        var first = S.config.groups[g].members[0][0];
        b.base[at] = partAt(b, first, -1) || STEADY;
        Object.assign(r, Object.assign({}, b.rides['o' + first], r));
        onGroup(b, -2, g);
      }
      if ('effect' in set) SHAPE.forEach(function (k) { delete r[k]; });
      if ('palette' in set || 'colors' in set) { delete r.palette; delete r.colors; }
      if (set.mode != null && set.across == null && !r.phaser_only) delete r.across;
      Object.keys(set).forEach(function (k) { if (set[k] == null) delete r[k]; else r[k] = set[k]; });
    });
  }
  // The part a scene has on an output or a group, or the start of a live look.
  function partAt(b, o, g) {
    var n = o >= 0 ? b.scenes[o] : b.plays.filter(function (pl) { return pl[1] === g; }).map(function (pl) { return pl[0]; })[0];
    if (n === -2) return b.base[o >= 0 ? 'o' + o : 'g' + g] || STEADY;
    var parts = (S.config.scenes[n] || { parts: [] }).parts;
    return parts.filter(function (p) { return o >= 0 ? (p.mask >> o) & 1 : p.group === g; })[0] || (g >= 0 && n >= 0 ? parts[0] : null);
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
    var bank = S.config.effects[r.effect != null ? r.effect : part.effect], cols = pal || ['#ffffff'];
    var fx = rideOver(bank || { generator: r.generator == null && cols.length > 1 ? 4 : FX_SOLID, colors: cols, speed: 0, param: 0 }, r);
    if (bank && pal) fx.colors = pal.slice(0, bank.colors.length);
    var way = {};
    ['across', 'turn', 'x', 'y', 'phaser_only'].forEach(function (k) { way[k] = r[k] != null ? r[k] : part[k]; });
    if (r.across == null && r.mode != null && !way.phaser_only) way.across = 'off';
    return Object.assign({ fx: fx, mode: r.mode || part.fixture_mode, reverse: r.reverse != null ? !!r.reverse : !!part.reverse }, crossing(way));
  }
  // POST /api/show (web_config/src/api_live.cpp).
  function showCommand(c) {
    var sh = S.status.show, on = { outputs: c.outputs | 0, groups: c.groups | 0 }, all = !on.outputs && !on.groups, b = board();
    if (all && ('outputs' in c || 'groups' in c)) return bad(400, 'outputs, groups: one at least, or neither for everywhere');
    if (c.scene != null && !S.config.scenes[c.scene]) return bad(400, 'scene: an index in the scene list, or null');
    if ('fade_ms' in c) sh.fade_ms = c.fade_ms == null ? S.config.global.scene_fade_ms : c.fade_ms;
    if (c.release) holds = holds.filter(function (h) { return h.hold !== c.release; });
    if (c.clear) eachPlace(on, function (at) { delete b.rides[at]; });
    if (c.hold) {
      holds = holds.filter(function (h) { return h.hold !== c.hold; }).concat([Object.assign({ said: Date.now(), on: on }, c)]);
    } else {
      if (c.stop != null) stopScene(b, c.stop, on);
      if (c.scene != null) startScene(b, c.scene, on);
      else if ('scene' in c) stopThere(b, on);
      if (c.set) rideThere(b, on, c.set);
      if ('master' in c && all) sh.grand = c.master;
      else if ('master' in c) eachPlace(on, function (at, o, g) { if (o >= 0) sh.master_local[o] = c.master; else sh.group_master[g] = c.master; });
      if ('blackout' in c) {
        var outs = all ? 255 : on.outputs, dark = c.blackout;
        if (dark === 'toggle') dark = (sh.blackout_local & outs) !== outs || (sh.group_blackout & on.groups) !== on.groups;
        sh.blackout = sh.blackout_local = dark ? sh.blackout_local | outs : sh.blackout_local & ~outs;
        sh.group_blackout = dark ? sh.group_blackout | on.groups : sh.group_blackout & ~on.groups;
      }
      if ('strobe_hz' in c) eachPlace(on, function (at, o, g) { if (o >= 0) sh.strobe_hz[o] = c.strobe_hz; else if (!all) sh.group_strobe_hz[g] = c.strobe_hz; });
    }
    if ('bpm' in c) sh.bpm = c.bpm;
    if (c.beat) clock.at = Math.round(clock.at / 500) * 500;
    if ('freeze' in c) sh.freeze = c.freeze === 'toggle' ? !sh.freeze : !!c.freeze;
    setBoard(b);
    sh.master = sh.master_local.map(function (m) { return m * sh.grand / 100; });
    return clone(sh);
  }
  function edit(fn) { var b = board(); fn(b); setBoard(b); return ok(); }
  // What plays as a scene: a look tuned by hand joins the banks with it
  // (dmx_manager/src/store_logic.h).
  function storeLive(name) {
    var b = board(), parts = [], C = S.config;
    function place(list, item, same) {
      for (var i = 0; i < list.length; ++i) if (same(list[i])) return i;
      return list.push(item) - 1;
    }
    eachPlace({}, function (at, o, g) {
      var part = partAt(b, o, g), r = b.rides[at] || {};
      if (!part || (g >= 0 && !b.plays.some(function (pl) { return pl[1] === g; }))) return;
      var l = lookOf(part, r), p = { mask: o >= 0 ? 1 << o : 0, group: g, effect: r.effect != null ? r.effect : part.effect, palette: r.palette != null ? r.palette : part.palette };
      Object.assign(p, { fixture_mode: l.mode, reverse: l.reverse }, crossing(l));
      if ((l.fx.phaser.wave || 'none') === 'none') ['rate', 'spread', 'width', 'attack', 'decay'].forEach(function (k) { delete r[k]; });
      if (r.colors) p.palette = place(C.palettes, { name: name, colors: r.colors }, function (x) { return x.colors.join() === r.colors.join(); });
      if (asks(r, SHAPE.concat('speed'))) {
        var fx = rideOver(C.effects[p.effect] || l.fx, r);
        fx.name = name;
        p.effect = place(C.effects, fx, function (x) { return JSON.stringify(Object.assign({}, x, { name: name })) === JSON.stringify(fx); });
      }
      function look(q) { return JSON.stringify(Object.assign({}, q, { mask: 0 })); }
      var alike = parts.filter(function (q) { return g < 0 && look(q) === look(p); })[0];
      if (alike) alike.mask |= p.mask; else parts.push(p);
    });
    if (!parts.length) return bad(409, 'nothing plays');
    if (parts.length > 8) return bad(409, 'more than 8 looks at once: a scene holds 8 parts');
    C.scenes.push(tidyScene({ name: name, parts: parts }));
    return ok({ index: C.scenes.length - 1, wider: false });
  }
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
    if ((m = p.match(/^\/api\/palettes?\/(.+)$/))) return bankRoute(m[1], body, S.config.palettes, 'palette', { name: 'New palette', colors: ['#ffffff'] }, 31);
    if ((m = p.match(/^\/api\/scene\/(\d+)(\/(play|stop|delete))?$/))) {
      var n = +m[1];
      if (!S.config.scenes[n]) return bad(400, 'scene index');
      if (m[3] === 'play') return edit(function (b) { startScene(b, n, { outputs: body.outputs, groups: body.group == null ? 0 : 1 << body.group }); });
      if (m[3] === 'stop' || m[3] === 'delete') edit(function (b) { stopScene(b, n, {}); });
      if (m[3] === 'stop') return ok();
      if (m[3] === 'delete') {
        S.config.scenes.splice(n, 1);
        return renumberScenes(without(n));
      }
      Object.keys(body).forEach(function (k) { S.config.scenes[n][k] = body[k]; });
      tidyScene(S.config.scenes[n]);
      return ok();
    }
    if (p === '/api/scenes/add') {
      if (S.config.scenes.length >= 30) return bad(409, 'scene list full');
      if (body.from === 'live') return storeLive(body.name);
      // Optional body: the new scene's fields (a duplicate sends a whole scene).
      S.config.scenes.push(tidyScene(Object.assign(
        { name: 'New scene', parts: [{ mask: 255, effect: 0 }] }, body)));
      return ok({ index: S.config.scenes.length - 1 });
    }
    if (p === '/api/scenes/move') {
      var a = body.from, b = body.to, list = S.config.scenes;
      if (!(a in list) || !(b in list)) return bad(400, 'scene index');
      list.splice(b, 0, list.splice(a, 1)[0]);
      return renumberScenes(moved(a, b));
    }
    if (p === '/api/scenes/stop') return edit(function (b) { stopThere(b, {}); });
    if (p === '/api/groups') {
      S.config.groups = clone(body.groups || []);
      var lv = S.status.show;
      lv.group_master = S.config.groups.map(function (_, g) { return lv.group_master[g] == null ? 100 : lv.group_master[g]; });
      lv.group_strobe_hz = S.config.groups.map(function (_, g) { return lv.group_strobe_hz[g] || 0; });
      lv.plays = lv.plays.filter(function (pl) { return S.config.groups[pl[1]]; });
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
      ['global', 'channels', 'effects', 'palettes', 'scenes', 'control', 'groups', 'profiles', 'stage', 'midi'].forEach(function (k) {
        if (body[k]) S.config[k] = clone(body[k]);
      });
      upgradeLooks(S.config);
      S.status.show = clone(SNAP.status.show);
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
  var E = null, rigAt = -1;
  function engine() {
    if (!E && window.pfEngine) {
      E = window.pfEngine();
      E.load().catch(function () { E = null; });
    }
    if (!E || !E.on()) return null;
    if (rigAt !== writes) { E.rig(S.config.channels, S.config.groups); E.stage(S.config.stage); rigAt = writes; }
    return E;
  }
  // As if a desk were sending, on an output no scene plays on.
  var DESK = { generator: 2, colors: ['#ffffff'], speed: 60, param: 0 };
  // The 'L' frame of the firmware's /api/ws, at most `max` samples an output:
  // what plays on the outputs, on the groups over them, the levels, then the
  // identify blinks.
  function ledFrame(max) {
    var e = engine(), now = Date.now(), sh = S.status.show, b = board(), dark = 0, o;
    if (!e) return new Uint8Array(2 + 8 * 4).fill(0).map(function (_, i) { return i === 0 ? 76 : i === 1 ? 8 : 0; });
    if (!sh.freeze) clock.at += Math.min(1000, now - clock.last) * sh.bpm / 120;
    clock.last = now;
    // What is held down, over the rest, as long as somebody says so (dmx::kHoldMs).
    holds = holds.filter(function (h) { return now - h.said < 10000; });
    holds.forEach(function (h) {
      if (h.scene != null) startScene(b, h.scene, h.on);
      if (h.set) rideThere(b, h.on, h.set);
      if (h.blackout) dark |= h.on.outputs || 255;
    });
    var strobe = sh.strobe_hz.map(function (hz, i) { return holds.reduce(function (m, h) { return h.strobe_hz && (!h.on.outputs || (h.on.outputs >> i) & 1) ? Math.max(m, h.strobe_hz) : m; }, hz); });
    function play(place, part, r, key) {
      var l = lookOf(part, r || {});
      e.effect(l.fx);
      e.play(place, l.mode, l.reverse, key, l);
    }
    e.stop();
    for (o = 0; o < 8; ++o) {
      var at0 = partAt(b, o, -1);
      if (at0) play(o, at0, b.rides['o' + o], b.scenes[o] * 8 + 16 + at0.effect);
      else { e.effect(DESK); e.play(o, 'chain', false, 1000 + o); }
    }
    b.plays.forEach(function (pl) { var pg = partAt(b, -1, pl[1]); if (pg) play(8 + pl[1], pg, b.rides['g' + pl[1]], pl[0]); });
    var out = e.frame(clock.at, max).slice(), at = 2, seq = identifyChannel();
    var lit = function (since) { return (now - since) % 500 < 250 ? 255 : 0; };
    for (o = 0; o < 8; ++o) {
      var leds = out[at] | out[at + 1] << 8, n = out[at + 2] | out[at + 3] << 8, px = at + 4;
      var dim = ((sh.blackout | dark) >> o) & 1 || (strobe[o] && now * strobe[o] / 1000 % 1 >= .5) ? 0 : sh.master[o] / 100;
      if (dim < 1) for (var k = px; k < px + n * 3; ++k) out[k] *= dim;
      (S.config.groups || []).forEach(function (grp, g) {  // the groups' own levels, on their fixtures
        var lvl = (sh.group_blackout >> g) & 1 ? 0 : sh.group_master[g] / 100;
        if (lvl < 1) grp.members.forEach(function (m) {
          var f = m[0] === o && S.config.channels[o].fixtures[m[1]];
          for (var k = f ? px + Math.floor((f.first - 1) * n / leds) * 3 : 0, to = f ? px + Math.floor((f.first - 1 + f.count) * n / leds) * 3 : 0; k < to; ++k) out[k] *= lvl;
        });
      });
      if (seq === o) out.fill(lit(identify.t0), px, px + n * 3);
      if (now - flash.t0 < 1500) flash.on.forEach(function (f) {  // whole fixtures
        if (f[0] !== o) return;
        var fx = S.config.channels[o].fixtures[f[1]];
        if (fx) out.fill(lit(flash.t0), px + Math.floor((fx.first - 1) * n / leds) * 3, px + Math.floor((fx.first - 1 + fx.count) * n / leds) * 3);
      });
      at = px + n * 3;
    }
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
