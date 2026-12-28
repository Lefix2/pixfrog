# Show control

Grand master, blackout and strobe, scene zones and crossfades, and the DMX
control universe that drives them from any lighting desk.

## Grand master, blackout, strobe

Three runtime controls sit after everything an output renders (network, scene,
FSEQ, failsafe). Each can target all outputs or a group:

| Control | Effect |
|---|---|
| Master | scales the output, 0–100 % (16-bit from the desk) |
| Blackout | output dark |
| Strobe | short flashes (≤ 30 ms) at 1–25 Hz |

They reset at reboot (full, lit, steady). Local values (web, TFT, UART,
ArtTrigger) and the desk's combine: the masters multiply, the blackouts add up,
and the faster strobe wins. Identify and the pixel-count ruler ignore all three,
so a strip can still be found during a blackout.

| From | How |
|---|---|
| Web UI | the SHOW card on the dashboard |
| TFT | SHOW → Master / Blackout / Strobe / Fade |
| UART | `show master <0..100> [outputs]`, `show blackout on\|off\|toggle [outputs]`, `show strobe <0..25> [outputs]`, `show fade <ms>` |
| REST | `POST /api/show {"outputs":15,"master":80,"blackout":true\|false\|"toggle","strobe_hz":5}` |
| ArtTrigger | Oem 0xFFFF, Key 1 (KeyMacro): SubKey 1 = toggle, 2 = on, 3 = off |

`outputs` is a bitmask: bit 0 = output 1, so `0f` = outputs 1–4.

## Effects, palettes and scenes

| | Says | Kept |
|---|---|---|
| **Effect** | how it moves: a generator, a speed, a parameter, a phaser — and **how many colours it takes** | a bank of up to 31 |
| **Palette** | in which colours: one to four, with a name | a pool of up to 31 |
| **Scene** | where: which effect, in which palette, on which outputs or fixture group | up to 30 |

An effect has no target. A **scene** is a memory of up to eight **parts**, each
sending one effect of the bank to a set of outputs ("effect 5 on outputs 1–4,
effect 1 on outputs 5–8") or to a **fixture group** (PROTOCOLS §5.5b: bars
picked on any outputs, in the group's order), with a fixture mode (PROTOCOLS
§5.5). An output or a group belongs to one part at most; a scene leaves the
outputs and groups of no part alone. Parts on groups play over the parts on
outputs, in the order of the parts, so a scene can wash the outputs and draw
something else on the bars of a group. Editing an effect changes every scene
that plays it.

### Colours

The colours an effect plays in come from the first of these that gives any:

1. the **desk** — a Red / Green / Blue channel for that colour, over a Palette
   channel for all of them (the control universe, or the live controls);
2. the **palette of the scene's part**;
3. the effect's **own colours**: what it plays when nobody says otherwise — in
   its preview, on a part without a palette, on a fixture profile without
   colour channels.

The effect's colour count stays the effect's: a chase takes the first colour of
a palette of four; an effect that takes four plays a palette of two in those
two. A Rainbow makes its own colours and takes no palette.

Palettes are **shared**: a part points at one, so a colour changed in the pool
changes in every scene that uses it — retint a whole show from one place. "New
colors" in a scene part makes a palette of its own instead, named after the
scene. A palette a scene uses cannot be deleted.

A box starts with sixteen: Red, Orange, Yellow, Green, Cyan, Blue, Violet,
Pink, Warm white, White, then Fire, Ice, Ocean, Sunset, Forest and Party.

![The effect editor in the web UI: preview, generator, colours, dimmer phaser, Block / Groups / Wings](img/web-effects.png)

The editor's **preview** strip is drawn with the renderer of the outputs — the
firmware's own code, which the page loads from the box as WebAssembly
(`GET /engine.wasm`) — on 30, 60 or 144 LEDs: what it shows is what a strip of
that length plays, unsaved changes included, in the effect's own colours or in a
palette of the pool. It needs no output and no scene, so a look can be built
without touching the rig.

The eleven generators, each over six seconds on a 144-pixel line (time going
right, pixel 0 at the top), rendered by the firmware's own `fill_effect_run`
(`tools/effects_gallery/gallery.py`):

![The eleven generators as space-time strips](img/effects/effects-gallery.png)

Speed runs 0–255, in steps of two generator units: 2 px/s per step for chase,
scanner and stripes (up to 510 px/s), 20 °/s for rainbow. Solid is apart: its
speed is a strobe frequency, 0–60 Hz, where 255 means "steady colour 2".

A look is the fixture's, not the centimetres': the generators that move or
size in pixels — chase, blobs, scanner, stripes — are defined for a **bar of
60 LEDs** and scaled to the run they draw on, so a chase crosses a 30- or a
120-LED fixture in the time it crosses the bar and its head takes the same
share of it (a head or a band is never under one pixel). Rainbow, gradient,
wave and the phaser's spread were already relative to the run; fire, twinkle
and fade run on time alone. The other side of it: fixtures chained into one
run (the *chain* mode, or Block / Groups / Wings) share one lap, as a phaser
on a desk is relative to its selection — ride the tempo for a longer run.

A speed change — a desk riding its Speed or phaser Rate channel, an edit of
the effect — bends the motion: the look carries on from where it is, at the
new pace, instead of jumping to where it would be had it always run that fast.
Each output, group play and fixture keeps its own position. Outputs playing the
same look at a speed nobody rides stay in step; a scene started, or restarted
after a stop, starts in step with them too.

### Dimmer phaser and invert

An effect can carry a **dimmer phaser**: a waveform that dims what the
generator draws, travelling along the pixels of the run (a fixture, or the
chained fixtures, as the part's fixture mode says).

| Setting | Meaning |
|---|---|
| Wave | none, sine, cosine, ramp up, ramp down, triangle, PWM, bump (a half-sine hump) |
| Rate | 0–255, 0.05 Hz (3 BPM) a step — 0 is a still wave, 255 is 12.75 Hz |
| Spread | phase shift along the run, 1/16 cycle a step: 0 = every pixel in phase (the run breathes as one), 16 = one whole wave along the run |
| Width | the share of the cycle the wave takes (n/255, 0 = all of it): it runs compressed, then holds its end level. For PWM, the lit share (0 = half) |
| Floor | the dimmer's low point (n/255): the wave runs between the floor and full |
| Attack, Decay | PWM only: the shares of the lit part spent fading in and out (n/255 each, 0 = a hard edge). A square becomes a trapezoid; when the two take the whole lit part, a triangle |
| Reverse | the wave travels towards the start of the run |

**Dimmer invert** is the intensity negative of the whole effect, with or
without a phaser: a pixel as bright as colour 1 goes dark, a dark pixel takes
colour 1, the hue is kept in between. A chase becomes a lit strip with a dark
gap running through it; a sine phaser shifts by half a cycle; a steady colour
alone goes dark.

In grandMA2 terms this is an effect line on the dimmer: Wave is the **Form**,
Spread the **Phase** range over the selection (16 = "0 thru 360"), Width the
**Width**, Attack and Decay the same, Reverse the **Dir**. A light wave
running along a strip — `000123456789000123456789` — is a ramp down, two
cycles of spread, 75 % of width, and a rate.

UART: `fx phaser <n> <wave> [<rate> <spread> [<width> <low> [reverse|forward]]]`,
`fx envelope <n> <attack> <decay>`, `fx invert <n> 0|1`. REST: `"phaser":
{"wave", "rate", "spread", "width", "low", "attack", "decay", "reverse"}` and
`"invert"` in the effect.

### Block, Groups, Wings

A desk's MAtricks, applied to the **pixels** of the run an effect is drawn on
(a fixture, the chained fixtures or the whole strip, as the part's fixture mode
says). The generator and the phaser are drawn on a shorter virtual run, which
is then spread over the pixels:

| Setting | Effect on a 24-pixel run |
|---|---|
| Block *N* | *N* neighbouring pixels share one value — block 3: 8 values, each 3 pixels wide |
| Groups *N* | the pattern repeats every *N* values — groups 6: the same 6 pixels four times |
| Wings *N* | the run splits in *N* parts, every other one mirrored — wings 2: the effect runs in from both ends |

0 or 1 turns a setting off; the three combine (wings first, then blocks, then
the repeat). The generator's widths and its pixel-per-second speeds count on
the virtual run: with block 8, a chase head of width 1 is 8 pixels wide and
moves 8 pixels a step.

The layers over a generator — the phaser's waveforms, the invert, Block /
Groups / Wings — as the same space-time strips:

![Phaser waveforms, invert and Block / Groups / Wings as space-time strips](img/effects/layers-gallery.png) UART: `fx matricks <n> <block> <groups> <wings>`. REST:
`"matricks": {"block", "groups", "wings"}` in the effect.

| Edit | Effects | Palettes | Scenes |
|---|---|---|---|
| Web UI | **Effects** screen | **Palettes** screen, or from a scene part's **Colors** | **Scenes** screen: the parts — outputs or group, effect, colours, fixture mode and direction |
| UART | `fx`, `fx add [name]`, `fx set <n> <generator> <rrggbb[,…]> <speed> <param>`, `fx name`, `fx move`, `fx del` (refused while a scene plays it) | `palette`, `palette add [name]`, `palette set <n> <rrggbb[,…]>`, `palette name`, `palette move`, `palette del` (refused while a scene uses it) | `scene`, `scene add [name]`, `scene part <n> <outputs-hex\|g<group>> <effect> [each\|strip\|chain\|mirror] [rev] [pal=<palette>]`, `scene clear <n>`, `scene name`, `scene move`, `scene del` |
| REST | `POST /api/effect/<n>`, `/api/effects/add\|move` | `POST /api/palette/<n>`, `/api/palettes/add\|move` | `POST /api/scene/<n>`, `/api/scenes/add\|move` |
| TFT / OLED | — (the bank is edited from the web or the console) | — | LOOKS → **Scenes**: name, its parts — outputs (one toggle each; an output taken by a part leaves the other) or a group, effect of the bank, palette, fixture mode, direction — `[Add part]`, `[New]`, `[Delete]`, and `[Play]` / `[Stop]` to see the result |

Scenes stored by an older firmware are converted at the first boot, and look
the same: one from before the effect bank becomes one effect and one
single-part scene, at the same position and the same pace; one that played as a
whole on a group becomes a scene of one part on that group (its other parts
never played there). Older backups and show files restore the same way.

### Files: an effect, a bank, a show

Looks travel between boxes — and from the online demo — as JSON files built
in the page, next to the whole-box backup (Maintenance):

| File | Holds | Where |
|---|---|---|
| `<name>.effect.json` — `{"pixfrog":"effect","effect":{…}}` | one effect, as `POST /api/effect/<n>` takes it | Effects → the card's **Export**; **Import** (↑) adds it to the bank |
| `<box>.effects.json` — `{"pixfrog":"effects","effects":[…]}` | the whole bank | Effects → **Export the whole bank** (↓); **Import** adds as many as fit |
| `<box>.show.json` — `{"pixfrog":"show", effects, palettes, scenes, groups, profiles, control}` | the looks only: nothing of the outputs, the network or the credentials | Maintenance → **Export show** / **Import show** |

A show file is the sections a backup has minus the rig, so `POST /api/restore`
takes it as it is: effects, palettes, scenes, groups, DMX profiles and the
control universe are replaced, the outputs and the network untouched. Its scenes
name outputs 1-8 and its groups the fixtures of those outputs: it is meant
for a box whose rig is already set up as the show expects. **Import** on the
Effects screen also takes a show or a backup, and adds their effects.

The online demo (`tools/demo`, the site's *Try the interface*) is a box in
the browser that keeps everything set in it and draws its outputs with the
firmware's own engine: a show prepared there exports as above and imports on
the box.

## The stage plan

**Stage plan** (web UI, under RIG) is where the strips and the fixtures hang,
seen from the front. It shows the outputs live, every LED at its place, and it is
the picture the rest of the interface uses: a scene is tried on it while it is
edited, the members of a group are picked on it, and every box of the network
shows its own on the *All pixfrogs* page.

There is nothing to draw first: the rig is laid out in rows, one per output, from
the LED counts and the fixtures. From there:

- Drag a fixture; click with Shift or draw a frame to take several. The round
  handle turns them, the arrow keys move them by one LED (ten with Shift).
- **Upright, Stacked, In line, Rays, Around** hang the selection — or the whole
  rig — the usual ways.
- **Line, Bend, Ring, Matrix** give a strip its shape. A bend goes through up to
  eight points; a matrix has its rows and whether it is wired back and forth.
- The square handle is the first LED, on the data side; **Swap** says that the
  data comes in from the other end. **Flash** makes the selection blink on the
  real rig, over what plays, to know which one it is.

Lengths are in LED pitches, so a bar of 60 is 60 long. The plan belongs to the
rig: it is saved with the outputs, goes with the backup, and stays out of show
files. The box keeps 2 KB of it, about 150 bars; past that, the last ones go back
to automatic rows.

*Full window* opens the outputs alone (`/?view=stage`), for a second screen.

On the Scenes screen the plan answers two questions: **Preview** draws the scene
as it is being edited, unsaved changes included, without touching the LEDs;
**Outputs** shows what they really play. Pointing at a part outlines where it
plays.

## Scene zones and crossfades

Each output plays its own scene or the live input. Starting a scene claims the
outputs and the groups its parts are on and leaves the others alone. Two scenes
on outputs 1–4 and 5–8 therefore run side by side, and a scene started over
another takes only its own places from it. It can also be started on a zone:
some outputs only (its parts on them; its groups stay out), or any one group —
the part on that group, or the scene's first part when none is.
`scene stop <n>` stops one scene; `scene stop` stops them all.

| From | Play scene *n* | On a zone |
|---|---|---|
| Web UI | scene editor → ▶ Play, or ▶ in the scene list; ■ Stop stops that scene only | — |
| UART | `scene play <n>`, `scene stop <n>` | `scene play <n> <outputs-hex>` (e.g. `scene play 0 01`, `scene play 1 02`), `scene play <n> group <g>` |
| REST | `POST /api/scene/<n>/play {}`, `POST /api/scene/<n>/stop` | `{"outputs":1}`, `{"group":0}` |
| Desk | a Scene slot on every output | two Scene slots with different outputs or groups in the control universe |
| TFT, ArtTrigger | SHOW → Scenes: one click a scene | — |

Every change of source crossfades over the scene fade time (`scene_fade_ms`,
0–25.5 s, eased). This covers live → scene, scene → scene and scene → live.
The fade is global, and the desk's Fade channel overrides it.

## DMX control universe

![The DMX control editor in the web UI: preset, slots and their outputs](img/web-control.png)

A fixture mode you compose yourself. It starts at an address in a universe
(Art-Net port-address, or the same sACN universe), and each slot below takes
one DMX channel (two for a 16-bit master) in list order. Every slot acts on
a set of outputs, or on a **fixture group** (docs/PROTOCOLS.md §5.5b): every
function but strobe, fade time and show file can aim at a group — "Top",
"Centre", one bar.

| Function | Value |
|---|---|
| Master | intensity; 16-bit with the fine channel next |
| Blackout | ≥ 128 = dark |
| Strobe | 0–9 = off (a fader resting near 0 does not flicker), 10–255 = 1–25 Hz |
| Scene | bands of 8: 0–7 = none, 8–15 = scene 1, 16–23 = scene 2 … |
| Effect (`bank`) | bands of 8: 0–7 = the effect the scene's part plays, 8–15 = effect 1 of the bank, 16–23 = effect 2 … — played on the slot's outputs in place of the scene's own, for as long as the fader stays there |
| Speed | the **tempo** of the look as a whole — the generator's motion and the dimmer phaser's rate, whatever the effect is made of: 0 = as stored, 1–127 slower (down to ÷10), 128 = ×1, 129–255 faster (up to ×10), log scale. The chart lists what it drives effect by effect (a Solid's strobe, a Chase's run, a Fire's flicker…) |
| Adjust (`param`) | the generator's own second setting — a Chase's width, the Blobs' count, Twinkle's density, nothing on Solid / Fade / Fire: 0 = the effect's own, 1–255 = override. The chart lists it effect by effect |
| Generator (`effect`) | 0 = the effect's own generator, 1–255 spread over the 11 generators |
| Palette | bands of 8: 0–7 = the colours of the scene, 8–15 = palette 1 of the pool, 16–23 = palette 2 … — crossfaded over the scene fade time, the motion carrying on |
| Red / Green / Blue (colour n) | overrides colour n of the effect an output plays, over the palette; all three at 0 = no override |
| Phaser wave | bands of 8: 0–7 = the effect's own, 8–15 = no phaser, 16–23 = sine, then cosine, ramp up, ramp down, triangle, PWM, bump |
| Phaser rate / spread / width | 0 = the effect's own, 1–255 = override |
| Phaser attack / decay | 0 = the effect's own, 1 = none (hard edge), 2–255 = the share of the lit part |
| Block / Groups / Wings | 0 = the effect's own, 1 = off, 2–255 = N |
| Fade | scene fade time, value × 0.1 s |
| FSEQ | bands of 8: 0–7 = stop, 8–15 = file 1 … (the order of the file list) |
| Direction | 0 = the scene's own, 1–127 forward, 128–255 from the far end (in mirror: centre out) |
| Fixture mode | 0 = the scene's own, 1–63 each fixture, 64–127 in a row, 128–191 mirrored, 192–255 whole strip |
| Spare | nothing; it keeps a channel free |

A change of the Effect, Generator or Palette channel crossfades the outputs or
the group to the new look over the scene fade time — the Fade channel when the
mode has one, else the box's scene fade (Automations); 0 cuts. See
[Effect transitions](#effect-transitions).

**How the desk and local actions interact:**
- **Levels follow the desk continuously:** master, blackout, strobe, overrides
  and fade.
- **Triggers act when their band changes:** scene and FSEQ.
  - A scene started from the web keeps playing while the desk's Scene fader
    stays put.
  - When the universe first appears, only non-zero bands act, so a desk at 0
    does not stop a local scene. A desk already sitting on a scene starts it.
- **Zones from the desk:** use two Scene slots with different targets: outputs
  1–4 and 5–8, or groups — a Scene slot on "Top" and one on "Bottom" play two
  scenes at once; one on a single bar takes only that bar. A group's selector
  at 0 stops that group (its bars show their outputs again).
- **On a group**, a Master / Blackout dims only its bars, and the overrides
  (speed, colours, direction, fixture mode…) apply to the scenes playing on it.
- **When the desk goes silent (3 s):**
  - master, blackout and strobe return to neutral, so the rig is never left
    dark;
  - the fade time returns to the configured one;
  - scenes and overrides hold.
- **Switching the control universe off** also clears the overrides.

**Presets:**

| Preset | Channels |
|---|---|
| Simple (6 ch) | master 16-bit, blackout, strobe, scene, fade |
| Full (16 ch) | master 16-bit, blackout, strobe, scene, speed, param, generator, colour 1 RGB, colour 2 RGB, fade, FSEQ |

**Editors:**
- web: *DMX control*, with the channel map and overlap and overflow warnings;
- TFT: DMX → Control uni;
- UART: `ctrl`, `ctrl preset simple|full`, `ctrl add <fn> [mask|g<group>] [colour] [fine]`, `ctrl set|del`, `ctrl universe|address|enable`;
- REST: `POST /api/control`.

The control universe may share a universe with an output, for example at
address 400 of the universe that feeds output 1. Both then read the same data.

### Fixture profile

`GET /api/control/fixture` (the *Fixture profile* button) downloads the current
mode as an [Open Fixture Library](https://open-fixture-library.org) JSON
profile, with named channels, scene names on the Scene bands, palette names and
colours on the Palette ones, effect ranges and strobe speeds. Import it into QLC+, or convert it on open-fixture-library.org
for other desks, then patch one fixture at the configured address.

## Fixture DMX profiles

A **profile** is the ordered list of DMX channels a fixture answers to, like the
mode of a conventional luminaire. Its OFL export is the fixture *type* (for a
desk's library: QLC+ reads it, the OFL site converts it for GrandMA2); where
each fixture sits is the patch sheet (PROTOCOLS §5.6, Auto-patch →
**Sheet**), and the **DMX chart** next to the export is the type as a manual
prints it, for a desk whose fixture is built by hand. The box keeps up to eight; each fixture of an
output points at one (the first by default). They drive the fixtures of an
output whose **Fixtures** switch is on (PROTOCOLS §5.6) — alone, or over the
output's pixel mapping: the Effect channel at 0 then shows the fixture's
pixels, under its dimmer and shutter, and at 1–7 the desk's plain colour
instead of them.

| Function | Value |
|---|---|
| Dimmer | intensity; 16-bit with the fine channel next. A profile without a dimmer is at full |
| Red / Green / Blue (colour n) | colour n of the effect the fixture plays; all three at 0 = the effect's own. With no effect, colour 1 is the fixture's colour |
| White | the white LED of an RGBW strip, when no effect plays |
| Shutter (pro) | 0–31 closed · 32–63 open · 64–95 strobe 1–25 Hz · 96–127 open · 128–159 pulse 0.5–10 Hz · 160–191 open · 192–223 random strobe 1–20 flashes/s · 224–255 open (see below) |
| Strobe | 0–9 = none, 10–255 = strobe 1–25 Hz — the LED fixtures' simple strobe |
| Effect (`bank`) | bands of 8: 0 = the fixture's own light — colour 1, steady, or its pixels under pixel mapping; 1–7 = colour 1, steady, in both cases (the plain RGB fixture); 8–15 = effect 1 of the bank, 16–23 = effect 2 … |
| Speed | the tempo of the look (generator and phaser together): 0 = as stored, 128 = ×1, log scale to ÷10 / ×10 |
| Adjust (`param`) | the generator's own second setting: 0 = the effect's own, 1–255 = override |
| Phaser wave | bands of 8: 0–7 = the effect's own, 8–15 = no phaser, 16–23 = sine … |
| Phaser rate / spread / width | 0 = the effect's own, 1–255 = override |
| Phaser attack / decay | 0 = the effect's own, 1 = none (hard edge), 2–255 = the share of the lit part |
| Block / Groups / Wings | 0 = the effect's own, 1 = off, 2–255 = N |
| Effect fade (`fx_fade`) | 0 = an Effect change cuts, 1–255 = it crossfades over 0.1–25.5 s |
| Spare | nothing; it keeps a channel free |

### Shutter and strobe

A profile can take either, or both (they multiply):

- **Strobe** — the simple strobe channel of the LED PARs and pixel bars
  (Chauvet COLORband PiX, most of the Open Fixture Library's colour
  changers): 0–9 none, then slow to fast. A desk at 0 shows the light.
- **Shutter** — the pro shutter of the moving heads and the pro pixel bars,
  on the ladder of the Elation SixBar and the Ayrton MagicBlade: bands of 32,
  every effect between two open bands (a fader crossing from one to the next
  shows light), rates rising within each band, **closed at 0**. The OFL
  export declares 32 (open) as the channel's default, so a desk's "home"
  opens it.
  - *Pulse*: a smooth swell and fall, the whole fixture at once.
  - *Random strobe*: one flash at a random moment of each period, each
    fixture on its own draw (told apart by its address) — a "paparazzi"
    crackle over whatever look it plays.

A flash lasts 30 ms (half the period above 16 Hz), the stage strobe's short
burst. A closed shutter, a dark dimmer or a strobe between flashes skips the
fixture's drawing altogether.

Why this split: of the 634 shutter/strobe channels of the Open Fixture
Library (505 fixtures, 2026-10), the LED colour changers and pixel bars put
"no strobe / open" at 0 (69 % and 56 %) while 64 % of the moving heads put
"closed" there; random strobe (30 %) and pulse (16 %) are the next effects
after strobe itself. Profiles saved before this split meant the simple
strobe by "Shutter": they load (and their backups restore) as **Strobe**.

### Effect transitions

The Effect channel picks a look, an index: a desk "snaps" such a channel —
it jumps to the new value instead of fading through the effects in
between — and a fixture smooths the change itself when it has a transition
channel. pixfrog does the same:

- a profile with an **Effect fade** channel crossfades each fixture from the
  look it shows to the new one over that time, both drawn and mixed for the
  length of the fade (their animations keep running); 0, or no such channel,
  cuts as before;
- on the control universe, the Effect and Generator channels crossfade the
  outputs or the group over the scene fade time;
- while a fade time is set, a new pick must hold for 3 frames (50 ms at
  60 Hz) before the fade starts: a fader ridden by hand through the bands
  does not start one fade per band it crosses. A pick that comes back to
  the look shown is no change;
- a dip through black is the dimmer's job, as on a desk: fade it out, change
  the effect, fade it in.

The cost is a second effect drawn for each fixture while it fades; the
Diagnostics page and `stats` show what drawing the effects takes per frame
and each core's load (see below).

![The DMX profiles editor in the web UI: the channels of a profile, in order](img/web-profiles.png)

Presets, as starting points:

| Preset | Channels |
|---|---|
| RGB (3 ch) | red, green, blue |
| Dim RGB (4 ch) | dimmer, red, green, blue |
| RGB FX (6 ch) | red, green, blue, effect, effect speed, strobe |
| Full (16 ch) | dimmer 16-bit, shutter, colour 1 RGB, colour 2 RGB, effect, speed, parameter, phaser wave, rate, spread, width |

Edit them:

- Web UI: the **DMX profiles** screen. *Fixture profile (OFL)* downloads the
  saved profile as an Open Fixture Library fixture, the effect bands named
  after the bank's effects.
- UART: `profile`, `profile add [name]`, `profile preset <n> rgb|dim_rgb|rgb_fx|full`,
  `profile slots <n> <fn[:colour][+fine],...>` (for example
  `dimmer+fine,red,green,blue,red:1,bank`), `profile name <n> <text>`,
  `profile del <n>`.
- REST: `POST /api/profiles` (`{"profiles":[{name, slots:[{fn, index, fine}]}]}`
  or `{"preset": …}` entries; the whole list, taken whole or not at all),
  `GET /api/profile/<n>/fixture`.

A fixture's profile is the optional fourth element of its entry in a channel's
`fixtures`: `[first, count, reversed, profile]`.
