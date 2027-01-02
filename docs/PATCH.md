# Outputs, fixtures and patch

How the LEDs of an output are described, and which DMX channels drive them.

```text
output ── fixtures, in the order of the wire ── LEDs
             │
             ├── groups: fixtures picked on any output, in the order you want
             └── patch: which DMX channels drive the pixels, the fixtures, or both
```

## Fixtures

**An output is its fixtures.** A fixture is a run of LEDs that behaves as one
luminaire: a bar, a tube, a ring. An output has 1 to 32 of them and ends with the last
one. Its LED count is not a setting, it is what the fixtures add up to, and the LEDs of
no fixture stay dark. A plain strip
is one fixture. A new output starts with one of 144 LEDs.

![The Outputs screen of the web UI: the fixtures of an output, in the order of the wire](img/web-channels.png)

**Each has its settings.** They act on everything it shows, effects and pixel data alike:

| Setting | |
|---|---|
| Direction | *reversed* for one mounted the other way round |
| White LED | what an RGBW fixture does with [its white](PROTOCOLS.md#supported-strips) |
| Brightness | the most it gives, 0–255 |
| White balance | the share of R, G and B, as a colour |
| Grouping | 1 to 8 LEDs that show the same pixel. The DMX channels and the effects count in pixels: 60 LEDs by 3 are 20 |
| DMX profile | under [fixture control](#what-drives-an-output) |

The protocol, the colour order, the gamma and the clock are those of the output.

- **On the web**, *Outputs* lists the fixtures and the dead LEDs in the order of the
  wire, a row each. Give sizes, drag to reorder; positions follow. *5 × 60 + 1 dead*
  fills the list in one go. The *Selection* row sets every ticked fixture at once: all
  of them to begin with, or none, or every other one. It changes the field you touch and
  no other, and says *Different* where they differ.
- **On the box**, *Rig → output → Fixtures*: one row per fixture, `[All]` above to set
  them together, `[Add]` for one more after the last, like it, and *Split in* for equal
  parts.
- **On the console**, `ch 0 fixtures 1:60,61:60` — first LED : count — then
  `fix 0 2 reversed 1`, or `fix 0 all brightness 200`. The keys are `reversed`,
  `brightness`, `wb`, `grouping`, `white` and `profile`. Fixtures count from 1, and keep
  their settings when the list changes.
- **In the API**, one object each. What is not said is as on a new fixture:

  ```json
  "fixtures": [{"first": 1, "count": 60},
               {"first": 61, "count": 60, "reversed": true, "brightness": 200,
                "wb": "#ffd0a0", "grouping": 1, "white": "add", "profile": 2}]
  ```

  `leds` and `pixel_count`, what they come to, are read-only.

LEDs are counted from 1, from the controller, dead ones included. Two fixtures never
share one: the box refuses an overlap.

## Dead LEDs

Up to 8 runs of LEDs that must stay dark: a sacrificial LED that shifts the level at
the head of the line, the chip of a repeater in the middle of it.

The box sends them black and moves the data past them, so neither the DMX channels nor
the effects see them. They still take time on the wire and count in the
[LEDs that fit in a frame](PROTOCOLS.md#how-many-leds). Console: `ch 0 gaps 1:1,301:2`,
`-` for none. API: `"gaps": [[1,1],[301,2]]`.

## Groups

A group is a list of up to 64 fixtures taken on any outputs, in the order you choose:
"Top", from the left edge to the right one, whatever the wiring. There are 16. Live, the
scenes, the triggers, a desk and OSC all aim at groups, or at everything. An output is wiring:
nothing plays on one by itself.

**The order is the way an effect takes.** A chase goes from the first fixture to the last,
whatever the output or the place of each.

![The Groups screen: the fixtures of a group, numbered on the stage](img/web-groups.png)

- **Web**: *Groups*. A tap on the stage takes a fixture or leaves it. *Number by touch*, then
  touch the fixtures one after the other, or slide over them. *Left to right*, *Top to bottom*,
  *Center to edges* and the others sort them by where they hang. *Preview* plays an effect on
  the group, for the order to be seen.
- ***One group per output*** makes a group of each output that is on.
- **API**: `POST /api/groups {"groups": [{"name": "Top", "members": [[0,0],[1,0]]}]}`,
  the whole list at once. A member is `[output, fixture]`, both from 0.

A member is a place in the list of an output: reorder the fixtures there and it points
at another one. The editor flags members that are gone.

## How an effect spreads

Each part of a [scene](SHOW_CONTROL.md#effects-palettes-and-scenes) says how its effect
uses the fixtures it plays on:

| Mode | The effect runs |
|---|---|
| `each` (default on everything) | on every fixture, by itself |
| `step` | a fixture is one point: the effect goes from one to the next |
| `chain` (default on a group) | over the fixtures end to end, as one strip |
| `mirror` | over the first half, mirrored on the second |
| [across the stage](SHOW_CONTROL.md#effects-across-the-stage) | over the plan of the rig, wherever each LED hangs |

`reverse` starts from the far end (in `mirror`, from the centre out).

On a [layer](SHOW_CONTROL.md#layers), a fixture shows one thing at a time: the group played
last among those it is in, or else everything. One that nothing took shows what its output
receives.

## What drives an output

Two switches, each with its own address:

| Switch | Does | Address |
|---|---|---|
| **Pixel mapping** (on by default) | gives every LED its own DMX channels | `universe_start`, `dmx_start` |
| **Fixtures** | gives every fixture the channels of its [DMX profile](SHOW_CONTROL.md#fixture-dmx-profiles), as a conventional luminaire | `fix_universe`, `fix_dmx_start` |

| Pixels | Fixtures | The output is |
|:---:|:---:|---|
| ✓ | | a pixel node |
| | ✓ | a set of fixtures: a handful of channels each. Eight outputs of 300 RGBW LEDs take 24 universes as pixels, one with a 16-channel fixture each |
| ✓ | ✓ | both: a media server sends the pixels, the desk dims, shutters or replaces them, fixture by fixture |
| | | on no universe: it plays scenes only |

With **both**, the *Effect* channel of each fixture picks what it shows: its pixels at
0, the plain colour of the desk from 1 to 7, an effect of the bank from 8. Dimmer and
shutter apply in every case. If the desk goes silent, the pixels carry on.

![An output driven both ways: the address of its pixels, then each fixture with its profile and its address](img/web-channel-control.png)

Fixtures follow each other from their address, each on the channels of its profile. One
that would straddle two universes starts the next. Switched on where another range
already sits, they move to the first free universe.

**The layout of the pixels** (`packing`):

| `packing` | Layout | 1024 RGB LEDs |
|---|---|---|
| `continuous` (default) | byte after byte; an LED may straddle two universes | 6 universes |
| `whole` | whole LEDs only: 170 RGB or 128 RGBW per universe, as xLights and Falcon do | 7 universes |
| `fixture` | each fixture opens a universe | one or more per fixture |
| `colour` | one colour per fixture: 3 channels, 4 in RGBW | a few channels |

## A DMX512 port

On a [V2 shield](HARDWARE.md#which-shield), an output set to the protocol `DMX512` sends a
universe of the network to ordinary fixtures, on the same XLR. The box is then a DMX node
whose ports get a new address on stage, without the desk.

| Setting | |
|---|---|
| Universe | the Art-Net or sACN universe it copies. Several ports may copy the same one |
| First channel | the channel sent as channel 1 of the port. At 101, channels 101 to 512 leave as 1 to 412, and the rest is at 0 |

- **On the web**, *Outputs*. **On the box**, *Rig → output → Uni, First ch*, or the list of
  *DMX*.
- It has no part in the show: no scene, effect, master, blackout, identify nor signal loss. When
  the network goes silent it holds its last values.
- Auto-patch leaves it its address, and what it shares with another output is no overlap.
- It sends nothing during the Autodetect of a RibBit line.

## Auto-patch

Auto-patch gives everything an address, in three blocks, from the one that never moves
to the one that grows most:

1. the **control universe**, when it is on;
2. the **fixtures**, which the desk patches;
3. the **pixels**, which the media server sends.

So more LEDs never move what the desk has patched. The fixtures can also have a base of
their own.

- **Aligned** (default): every output opens a universe.
- **Compact**: an output starts right after the previous one, in the same universe.

| From | How |
|---|---|
| Web | *Auto-patch*, which also gives [the document](#the-document) and the patch as CSV |
| Box | *DMX → Auto-patch* (aligned) |
| Console | `autopatch <base> [compact] [continuous\|whole\|fixture\|colour] [fix <universe>]` |
| API | `POST /api/autopatch {"base", "compact", "packing", "fix_base"}` |

The box listens to 72 universes at most, and says when a patch needs more.

**Overlaps.** Whoever set the addresses, the box looks for ranges that share DMX
channels. The web page marks them (⚠), the console lists them (`overlaps`), and
`GET /api/config` carries them in `patch_clashes`.

## The document

*Print, PDF* in *Auto-patch*, or *Print the configuration* in *Maintenance*, opens the whole
configuration in a window, to print or to save as a PDF from the browser:

- the DMX addresses: control universe, fixtures, pixels;
- the groups and their order, the numbers of the scenes, effects and palettes;
- the triggers, the MIDI map;
- the OSC addresses, when OSC is on;
- the commands of the API, with the names of this show;
- the DMX charts.

Each part can be left out.

## In the code

| | |
|---|---|
| The record of an output, fixtures, groups | `config_store.h` (`ChannelConfig`, `Fixture`, `GroupsConfig`) |
| An output kept to the rules above | `config::sanitize_fixtures()`, on every write and at load |
| Fixtures to runs of the pixel buffer | `logic::fixture_spans()` in `dmx_logic.h` |
| DMX channels to pixels, and to fixtures | `logic::for_each_dmx_run()`, `logic::for_each_fixture_patch()` |

A box, or a backup, that still has a LED count is converted when it is read: LEDs past
its last fixture become one more fixture, or the only one when it had none.
