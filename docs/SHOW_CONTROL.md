# Show control

Building looks, playing them by hand, and driving them from a desk, a MIDI controller or
another program.

| You want to | Read |
|---|---|
| build looks | [Effects, palettes and scenes](#effects-palettes-and-scenes), [The stage plan](#the-stage-plan) |
| play them by hand | [The Live screen](#the-live-screen), [MIDI](#midi-and-the-keyboard), [Several boxes](#several-boxes) |
| play them from a desk | [DMX control universe](#dmx-control-universe), [Fixture DMX profiles](#fixture-dmx-profiles) |
| play them from a program | [The command](#the-command), [OSC](NETWORK.md#osc) |
| keep a desk, a media server and the box together | [One rhythm, one set of colours](#one-rhythm-one-set-of-colours), [Who wins first](#who-wins-first) |

## Effects, palettes and scenes

| | Says | Up to |
|---|---|---:|
| **Effect** | how it moves: a generator, a speed, a phaser, and how many colours it takes | 31 |
| **Palette** | in which colours: one to four, with a name | 31 |
| **Scene** | where: which effect, in which palette, on which outputs or group | 30 |

A scene has one to eight **parts**. A part sends one effect to a set of outputs, or to a
[group](PATCH.md#groups), and says [how it spreads](PATCH.md#how-an-effect-spreads). Parts
on groups play over parts on outputs, so a scene can wash the whole rig and draw something
else on a few bars. What no part names is left alone.

Effects and palettes are shared: change one, and every scene that uses it follows. One in
use cannot be deleted.

### Generators

Each one over six seconds on 144 LEDs, time going right, first LED at the top:

![The eleven generators as space-time strips](img/effects/effects-gallery.png)

- **Speed** goes from 0 to 255. For Solid it is a strobe, from 0 to 60 Hz, where 255 is
  "steady in colour 2".
- **Sizes and speeds are relative to the fixture.** Chase, blobs, scanner and stripes are
  defined on a bar of 60 LEDs and scaled to what they play on: a chase crosses 30 or 120
  LEDs in the same time.
- **A change of speed bends the motion**, it never makes it jump. Looks that play the same
  effect at an untouched speed stay in step.

![The effect editor: preview, generator, colours, phaser, Block / Groups / Wings](img/web-effects.png)

The preview is drawn by the code of the firmware. It needs neither output nor scene, so a
look can be built away from the rig.

### Colours

An effect takes its colours from the first of these that gives any:

1. the desk, or OSC, colour by colour;
2. what was put on by hand, on the [Live screen](#the-live-screen);
3. the palette of the part;
4. its own colours.

A chase takes the first colour of a palette of four. A Rainbow makes its own and takes none.

### Dimmer phaser

A wave that dims what the generator draws, travelling along the LEDs.

| Setting | |
|---|---|
| Wave | sine, cosine, ramp up, ramp down, triangle, PWM, bump |
| Rate | 0–255, by steps of 0.05 Hz (3 BPM) |
| Spread | phase along the run, by sixteenths of a cycle: 0 = all together, 16 = one wave along it |
| Width | the share of the cycle the wave takes; for PWM, the lit share |
| Floor | the lowest the light goes |
| Attack, Decay | PWM only: how much of the lit part fades in and out |
| Reverse | the wave travels the other way |

On a grandMA2 these are Form, Speed, Phase (16 = "0 thru 360"), Width, Low, Attack, Decay
and Dir.

**Dimmer invert** is the negative of the whole effect: a chase becomes a lit strip with a
dark gap running through it.

### Block, Groups, Wings

What a desk calls MAtricks, applied to the LEDs of the run:

| Setting | On 24 LEDs |
|---|---|
| Block 3 | 3 neighbours share a value: 8 values |
| Groups 6 | the same 6 LEDs, four times |
| Wings 2 | from both ends to the middle |

0 or 1 turns it off, and the three combine. Sizes then count in blocks: with block 8, a
chase head of 1 is 8 LEDs wide.

![Phaser waves, invert and Block / Groups / Wings as space-time strips](img/effects/layers-gallery.png)

### Files

| File | Holds | From |
|---|---|---|
| `.effect.json` | one effect | Effects → Export |
| `.effects.json` | the whole bank | Effects → Export the whole bank |
| `.show.json` | effects, palettes, scenes, groups, DMX profiles, control universe | Maintenance → Export show |
| backup | everything, the rig and the network included | Maintenance |

A show replaces the looks and leaves the outputs as they are: it is for a box whose rig is
set up as the show expects. Between two boxes of one network no file is needed:
*Maintenance → From another pixfrog* copies effects, palettes and scenes.

A show can also be prepared at home in the
[online demo](https://lefix2.github.io/pixfrog/demo/), exported, and imported on the box.

## The stage plan

Where the fixtures hang, seen from the front. The rest of the interface uses it: outputs
are shown on it, scenes are tried on it, groups are picked on it.

![The stage plan: fixtures where they hang, lit as the outputs are](img/web-stage.png)

It starts with one row per output. From there:

- **Drag** a fixture; Shift or a frame takes several. The round handle turns them, the
  arrow keys move them by one LED, ten with Shift.
- **Upright, Stacked, In line, Rays, Around** arrange the selection in one click.
- **Line, Bend, Ring, Matrix** give a strip its shape.
- **The square handle** is the first LED. *Swap* puts it at the other end.
- **Flash** makes the selection blink on the real rig.

Lengths are in LED pitches: a bar of 60 is 60 long. The plan is saved with the rig and
holds about 150 bars. *Full window* shows it alone, for a second screen.

### Effects across the stage

Instead of running along each fixture, an effect can run over the plan. Every LED then takes
the colour of the place where it hangs, whatever its output or its wiring.

![A scene that crosses the stage: a rainbow over bars, a ring, a matrix and a truss](img/web-scenes.png)

| | The effect runs | On the plan |
|---|---|---|
| **Sweep** | from one side to the other | pull the arrow |
| **Circles** | in rings, out from a point | pull the point |
| **Radar** | around a point | pull both |

Arrow and point snap to eighths of a turn and to the middle, unless Alt is held. *Reverse*
runs it the other way.

- **On outputs** it crosses the whole stage; **on a group**, the group alone.
- **Phaser only** leaves the pattern on the fixtures and sends just the
  [phaser](#dimmer-phaser) across: a wave over bars that each play their own chase.
- **Wings 2** makes a sweep come in from both sides.
- **Fire** burns from where the sweep starts, **blobs** drift both ways, **twinkle** stays
  with each LED.

A scene keeps a direction and shares of the stage, not places. In another venue, hang the
plan as the rig is there, and the scenes are right again.

## Playing scenes

A scene takes the outputs and the groups its parts name, and leaves the others. So two
scenes on outputs 1–4 and 5–8 play side by side, and one started over another takes only
its own places. It can also be started on some outputs only, or on one group.

Every change crossfades over the **scene fade**, 0 to 25.5 s, eased: live to scene, scene to
scene, scene to live.

| From | |
|---|---|
| Web | [Live](#the-live-screen), or ▶ in the list of scenes |
| Box | *Show → Scenes* |
| Console | `scene play <n> [<outputs-hex> \| group <g>]`, `scene stop [<n>]` |
| API | [`POST /api/show`](#the-command) |
| Desk | a Scene slot of the [control universe](#dmx-control-universe), or an Art-Net trigger |

**Levels** come after everything else, the network included:

| | |
|---|---|
| Master | 0–100 %. One for the box (the grand master), one per output, one per group |
| Blackout | the box, an output, a group |
| Strobe | up to 25 Hz, flashes of 30 ms at most |

Masters multiply, one blackout is enough, and the fastest strobe wins. All are back to
neutral after a restart. Identify ignores them, so a strip can be found in a blackout.

## The Live screen

Plays the box by hand: the stage, and under it a pad, a fader or a button for everything. On
a phone the same comes in tabs.

![The Live screen: the stage, the places, the pads, the faders](img/web-live.png)

| | |
|---|---|
| **Where** | *Everything*, or the outputs and groups picked, on the chips or on the stage |
| **Scenes** | a pad starts a scene, a lit one stops it. *Store* makes a scene of what plays |
| **Colors** | a palette over the scene's, or its colours one by one. *Save as a palette* keeps them |
| **Effects** | an effect in place of the scene's. *Steady* leaves the colours alone |
| **Shape** | speed, size, phaser, Block / Groups / Wings. ↺ gives a slider back to the scene |
| **Spread over** | each fixture, the strip, in a row, mirrored, or [across the stage](#effects-across-the-stage) |
| **Levels** | a fader and a blackout per output and per group. The mark beside it is what comes out |
| **Time** | tempo, strobe, fade; White, Strobe and Black while they are held |

- **With *Everything***, a change goes to what plays, and leaves alone the outputs that show
  the network. If nothing plays, it lights them all.
- **Toggle or Flash.** A flash plays while the pad is held, then what was under it comes
  back. Shift does the other one. If the page goes away, the flash ends within 10 s.
- **From one scene to the next**, palette, colours and speed put on by hand stay. *Release*
  gives everything back to the scenes, *Stop* stops them too.
- **Tempo.** At 120 BPM every effect runs at its own speed, at 240 twice as fast, at 0 it
  stands still. A tap lines the effects up on the beat, and from the third the tempo
  follows. Strobe and fades keep to the clock.

What is done by hand lives in the box, not in the page: two browsers, the menu of the box
and the console move the same values. It is gone after a restart, and scenes play as stored.

### MIDI and the keyboard

A controller plugged into the computer plays the Live screen. The **MIDI** button shows what
does what.

An **Akai APC mini**, first or mk2, works at once:

| | |
|---|---|
| Pads | three rows of scenes, two of palettes, two of effects; the last: White, Strobe, Black (held), tempo ÷ 2, beat, tempo × 2, freeze, blackout |
| Faders 1–8 | the levels of outputs, then groups; those left over shape the look |
| Fader 9 | the grand master |
| Buttons under the faders | pick the place of that fader |
| Buttons at the right | Toggle / Flash, Everything, Release, the scene's colours, reverse, the scene's effect, Steady, Stop |
| Shift | flash instead of toggle; faders 1–8 become decay, attack, wave width, spread, fade, rate, size, speed |

A pad is dim when it is there, bright when it plays, and pulses when it plays elsewhere than
on the places picked. A fader waits until it passes the value it takes over, so the light
never jumps.

**Keyboard:** 1 to 9 and 0 are the first ten scenes, B the blackout, space the beat.

**Another controller:** open *MIDI*, touch a pad, a fader or a key, then click what it should
do. Notes, control changes and pitch bends all work. The box keeps up to 128 links.

**The browser.** Chrome, Edge, Opera and Firefox give MIDI to a page; Safari does not, nor
does any browser on an iPhone. They give it to secure pages only, which the page of a box
cannot be. So *Connect a controller* opens a small window of the project's site that passes
the notes on. Nothing is sent to the site, and it works offline once opened. For a network
that never has Internet, *save the link page* makes a file of it.

### Several boxes

One Live screen can play several boxes. Tap **+ Rack B** above the stage: the stage of that
box comes beside this one, and what is done here is done there.

![The Live screen with the stage of a second box that goes along](img/web-live-boxes.png)

Each box has to allow it once, with *Follow another pixfrog* on its Network screen, *Box →
Network → Follow*, or `global follow_live 1`. A box that follows can be played by any machine
of the network, password or not.

- **By name.** Scenes, effects and groups are looked up by their name, palettes travel as
  colours: "Sunset" starts the Sunset of each box. A pad has a mark in its corner when a box
  lacks it, and *Copy…* sends it the show.
- **On joining**, or after a restart, a box takes the look, the tempo and the levels.
- **In time.** They share one clock, to a few milliseconds. If a speed was ridden before, a
  tap on the beat lines them up.
- **Each on its own** for what its menu, console, desk or SD card do. A desk reaches every
  box by itself, and [FPP MultiSync](NETWORK.md#fpp-multisync) starts a sequence on several.

**One stage** hangs the rig of the other box on the plan of this one. A look that crosses the
stage then crosses both.

![Two boxes on one stage: the wave of the first goes on over the second](img/web-one-stage.png)

- Pull it by its name to where it hangs. Both plans have to be drawn at the same scale.
- Looks on outputs cross. A look on a group stays on that group.
- It holds for looks started from this page. A scene started from the menu or the desk of a
  box plays on its own rig.

## The command

`POST /api/show` is everything above in one request, for a script, a stream deck or home
automation. Every field is optional. A command goes through whole or not at all, and a
refusal says why.

```json
{"scene": "Sunset"}
{"outputs": 3, "set": {"palette": 5}}
{"groups": ["Top"], "set": {"effect": "Chase", "speed": 160, "colors": ["#ff2000"]}}
{"set": {"across": "sweep", "turn": 90}}
{"master": 80, "blackout": "toggle"}
```

| Field | Does |
|---|---|
| `outputs`, `groups` | where: a bit mask (1 = output 1, 3 = outputs 1 and 2), or for groups a list, `["Top", 2]`. Neither = everywhere |
| `scene` | plays it there; `null` stops what plays there |
| `stop` | stops that scene only |
| `set` | changes the look there, see below |
| `clear` | `true` = nothing changed by hand any more |
| `now` | `true` = without the fade |
| `master`, `blackout`, `strobe_hz` | the levels there: 0–100, `true` / `false` / `"toggle"`, 0–25 |
| `bpm`, `beat`, `freeze`, `fade_ms` | the whole box: 0–480, `true` = now, `true` / `false` / `"toggle"`, 0–25500 or `null` = as set |
| `hold`, `release` | a flash: with `"hold": 7`, it lasts until `{"release": 7}`, or 10 s after it was last said |
| `within` | the outline of a larger stage: `[x, y, …]`, 1 to 16 points in LED pitches on this plan. `null` = this rig alone |
| `boxes` | what other boxes do with it: `[{"ip": "10.0.0.5", "show": {…}}]` |

The fields of `set`; `null` gives one back to the scene:

| Field | Value |
|---|---|
| `effect` | −1 = steady |
| `palette`, `colors` | a palette, or 1 to 4 `"#rrggbb"` in place of all the colours |
| `slots` | the same list, with `null` for those that stay: `[null, "#00ff80"]` changes the second |
| `speed` | 128 = as stored, 1 = ÷ 10, 255 = × 10 |
| `generator`, `param` | the generator, and its own second setting |
| `wave` | `none` `sin` `cos` `ramp_up` `ramp_down` `triangle` `pwm` `bump` |
| `rate`, `spread`, `width`, `attack`, `decay` | the [phaser](#dimmer-phaser) |
| `block`, `groups`, `wings`, `reverse` | |
| `mode` | `each` `strip` `chain` `mirror`; alone, it brings a look back on its fixtures |
| `across` | `off` `sweep` `circles` `radar` |
| `turn`, `x`, `y`, `phaser_only` | 0–359° clockwise from the right; 0–255, 128 = the middle |

Scenes, effects and groups go by their name or their place, from 0; a palette by its place.
`show` in `GET /api/status` says what plays, what was changed by hand, and the levels.

On the console: `show look <field> <value|off> [<outputs-hex>|g<group>]`, `show look clear`,
`show master <0..100>`, `show tempo <bpm>`, `show freeze 0|1`. `show` alone lists it all.

## DMX control universe

A fixture mode you compose yourself, to play the box from a lighting desk: a list of slots,
each on one DMX channel, each acting on outputs or on a group.

![The control universe: preset, slots and what they act on](img/web-control.png)

| Function | Value |
|---|---|
| Master | intensity, 16-bit with the fine channel next |
| Blackout | ≥ 128 = dark |
| Strobe | 0–9 = off, 10–255 = 1–25 Hz |
| Scene | bands of 8: 0–7 = none, 8–15 = scene 1, 16–23 = scene 2… |
| Effect | bands of 8: 0–7 = the scene's, 8–15 = effect 1… |
| Generator | 0 = the effect's, 1–255 over the 11 generators |
| Palette | bands of 8: 0–7 = the scene's colours, 8–15 = palette 1… |
| Red, Green, Blue *n* | colour *n*, over the palette; all three at 0 = none |
| Speed | 0 = as stored, 1–127 slower, 128 = × 1, 129–255 faster, from ÷ 10 to × 10 |
| Adjust | the generator's own second setting; 0 = the effect's |
| Phaser wave | bands of 8: 0–7 = the effect's, 8–15 = none, then sine, cosine, ramp up, ramp down, triangle, PWM, bump |
| Phaser rate, spread, width | 0 = the effect's, 1–255 |
| Phaser attack, decay | 0 = the effect's, 1 = a hard edge, 2–255 |
| Block, Groups, Wings | 0 = the effect's, 1 = off, 2–255 = N |
| Direction | 0 = the scene's, 1–127 forward, 128–255 reverse |
| Fixture mode | 0 = the scene's, 1–63 each, 64–127 in a row, 128–191 mirrored, 192–255 whole strip |
| Across the stage | 0 = the scene's, 1–31 along the fixtures, 32–63 sweep, 64–95 circles, 96–127 radar; 128–159, 160–191, 192–255 the same for the phaser alone |
| Way across | 0 = the scene's, 1–255 clockwise: 1 right, 65 down, 129 left, 193 up |
| Centre X, Centre Y | 0 = the scene's, 1–255 from left to right, from top to bottom |
| Fade | the scene fade, × 0.1 s |
| FSEQ | bands of 8: 0–7 = stop, 8–15 = file 1… |
| Spare | nothing |

Strobe, Fade and FSEQ do not aim at a group. The **DMX chart** lists what Speed and Adjust do
for each effect.

- **Levels follow the desk** all the time. A channel back at 0 gives way to the hand, then to
  the scene.
- **Scene and FSEQ act when their band changes.** A scene started on the web keeps playing
  while the fader does not move, and a desk that starts at 0 stops nothing.
- **Effect, Generator and Palette crossfade** over the scene fade.
- **Two zones** take two Scene slots, on different outputs or groups.
- **When the desk goes silent for 3 s**, master, blackout, strobe and fade return to neutral,
  and scenes stay. The rig is never left dark.

| Preset | |
|---|---|
| Simple, 6 channels | master 16-bit, blackout, strobe, scene, fade |
| Full, 16 channels | master 16-bit, blackout, strobe, scene, speed, adjust, generator, colours 1 and 2, fade, FSEQ |

It is edited in *DMX control* on the web, in *DMX → Control uni* on the box, with `ctrl` on
the console, or with `POST /api/control`. It can share a universe with an output.

### On the desk

*Fixture profile* downloads the mode as an
[Open Fixture Library](https://open-fixture-library.org) file, with the names of the scenes
and palettes on their bands. QLC+ reads it, and the library's site converts it for other
desks. The DMX chart is there to build the fixture by hand.

## Fixture DMX profiles

The channels a fixture answers to, like the mode of any luminaire, for outputs whose
[*Fixtures* switch](PATCH.md#what-drives-an-output) is on. The box keeps eight profiles, and
each fixture points at one.

![The channels of a profile, in order](img/web-profiles.png)

| Function | Value |
|---|---|
| Dimmer | intensity, 16-bit with the fine channel next. Without one, full |
| Red, Green, Blue *n* | colour *n* of the effect; colour 1 is that of the fixture when no effect plays |
| White | the white LED of an RGBW strip, when no effect plays |
| Shutter | 0–31 closed, 32–63 open, 64–95 strobe 1–25 Hz, 96–127 open, 128–159 pulse 0.5–10 Hz, 160–191 open, 192–223 random strobe, 224–255 open |
| Strobe | 0–9 = none, 10–255 = 1–25 Hz |
| Effect | 0 = its pixels under pixel mapping, or else colour 1; 1–7 = colour 1; 8–15 = effect 1, 16–23 = effect 2… |
| Effect fade | 0 = a change of effect cuts, 1–255 = it crossfades over 0.1–25.5 s |
| Speed, Adjust, Phaser…, Block, Groups, Wings | as in the [control universe](#dmx-control-universe) |
| Spare | nothing |

| Preset | |
|---|---|
| RGB, 3 channels | red, green, blue |
| Dim RGB, 4 | dimmer, red, green, blue |
| RGB FX, 6 | red, green, blue, effect, speed, strobe |
| Full, 16 | dimmer 16-bit, shutter, colours 1 and 2, effect, speed, adjust, phaser wave, rate, spread, width |

- **Strobe or Shutter.** Strobe is that of an LED PAR: at 0 the light is on. Shutter is that
  of a moving head: at 0 it is closed. A profile can have both.
- **An effect picked with a fader** has to hold for 3 frames before its fade starts, so the
  bands it crosses on the way do not each start one.
- On the console: `profile preset <n> rgb|dim_rgb|rgb_fx|full`, or `profile slots <n>
  dimmer+fine,red,green,blue,red:1,bank`. In the API, `POST /api/profiles`.

## One rhythm, one set of colours

A desk, a media server and the box can share the tempo and the colours of a show while it
runs. Two ways in, which can be used together:

| | Over DMX | Over [OSC](NETWORK.md#osc) |
|---|---|---|
| The four colours | Red, Green, Blue slots of the [control universe](#dmx-control-universe), 12 channels. Black cannot be asked for: 0, 0, 0 gives the scene's back | `/pixfrog/color/1` to `/4`, or `/pixfrog/colors`. Black is a colour like any other |
| The rhythm | the Speed slot: slower or faster than stored | `/pixfrog/bpm`, and `/pixfrog/beat` on the beat to line the effects up |

An effect shows the colours it takes. A third colour given to a two-colour effect is added to
it.

- **grandMA3** sends OSC from a macro or a cue: `SendOSC 1 "/pixfrog/scene,i,2"`,
  `SendOSC 1 "/pixfrog/color/1,s,ff2000"`, `SendOSC 1 "/pixfrog/beat"`, where 1 is the line of
  the box in *In & Out → OSC*. For colours that follow faders, patch the control universe.
- **grandMA2** sends no OSC by itself: patch the control universe.
- **Resolume** sends any of its parameters to the address you give it (*Shortcuts → Edit
  OSC*). Give a colour `/pixfrog/color/1`. Its tempo may go out as a share of its range
  instead of BPM: `/pixfrog/bpm/20/500` reads 0 as 20 BPM and 1 as 500. Compare the two
  displays, and set the ends.
- **Several boxes** each need the messages: send to the broadcast address, or to each.

## Who wins first

Three sources can ask for the same output:

| Source | Is |
|---|---|
| **DMX control** | the [control universe](#dmx-control-universe) |
| **OSC, Live** | OSC, the Live screen, MIDI, the API, the menu of the box, the console |
| **Pixels** | what the output receives on its own universes: Art-Net, sACN, FSEQ |

Their order is a setting: *Priorities* on the Network screen, *Box → Network → First* on the
box, or `global priority dmx,osc,pixels`, which is the default.

- **Between the desk and OSC**, value by value. If both ask for colour 1, the first of the
  order has it; what only one asks for comes from that one. A scene asked by OSC does not
  replace one that a desk before it plays. Whoever is at the box still can.
- **Pixels last** (default): a scene hides the pixels until it is stopped.
- **Pixels before a look**: the scene is what shows when nothing comes. Pixels cover it as
  long as they arrive. It fades back 3 s after the last ones, or at the end of the
  signal-loss delay if that is sooner.
- **Levels have no order**: see [Playing scenes](#playing-scenes).
