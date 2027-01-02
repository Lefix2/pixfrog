# Web UI, API and console

The three ways to drive a box from a computer. All of them read and write the same
settings: a change made in one shows in the others.

## Web UI

Off by default. Turn it on in *Box → Network → Web UI*, or with
`global web_enabled 1` on the console, then open `http://pixfrog.local`.

The page is laid out in the order a rig is built, so each screen only needs what comes
before it:

| Section | Screens |
|---|---|
| | Dashboard, Live |
| **Rig** | outputs and their fixtures, stage plan, groups |
| **Looks** | effects, palettes and solid colours, scenes |
| **DMX** | control universe, DMX profiles, fixture patch, pixel patch, auto-patch |
| **Playback** | sequences, automations |
| **Tools** | [Line calculator](HARDWARE.md#the-cable-of-a-line) |
| **Settings** | network, system, maintenance |

It is one file, embedded in the firmware. It needs neither Internet nor an app.

### Several boxes

Each box is `pixfrog-<last 4 digits of its MAC>.local`. One of them also answers to
`pixfrog.local`: the one marked *preferred*, or else the lowest MAC. If it goes away,
another takes over within a minute.

With several boxes, tabs at the top go from one to the other. *All pixfrogs* shows them
together, live, each on its stage plan.

### Password

None by default. Once set (*Settings → System*, or `global web_password <password>` on
the console, `-` to clear), every change asks for it, and so do the logs and the crash
dump, which could hold secrets. The rest stays readable.

It is HTTP Basic, without TLS: the password travels in clear. It keeps honest mistakes
out of a private network, it does not stop someone who listens. It is stored as a salted
hash (PBKDF2). If it is lost, the console clears it.

## REST

Everything is JSON. A `GET` is open, from any origin; a `POST` or a `DELETE` takes the
password when there is one. A refused request says why, in clear, with a 400.

**Read**

| | |
|---|---|
| `GET /api/config` | all the settings, with the patch and its overlaps |
| `GET /api/status` | what plays, the levels, the traffic, the frame rate |
| `GET /api/diag`, `/api/logs`, `/api/coredump` | diagnostics |
| `GET /api/backup` | all the settings, as a file for `POST /api/restore` |
| `GET /api/fseq/files`, `/api/fseq/playlist` | the sequences of the card, the playlist |
| `GET /api/peers` | this box and the others of the network, as the last search found them (every 15 s, every 2 s while a page asks) |
| `GET /api/control/fixture`, `/api/profile/<n>/fixture` | the control universe and a DMX profile, as [Open Fixture Library](https://open-fixture-library.org) fixtures |

**Play**

| | |
|---|---|
| `POST /api/show` | [the live command](SHOW_CONTROL.md#the-command): scenes, colours, effects, layers, triggers, levels, tempo |
| `POST /api/scene/<n>/play`, `/stop` | `{}` where its parts go, or `{"group": 0}` |
| `POST /api/scenes/stop` | every scene |
| `POST /api/fseq/play`, `/stop` | `{"filename", "loop"}` or `{"playlist": true}` |
| `POST /api/identify` | blinks `{"outputs": mask}` one after the other, or `{"fixtures": [[output, fixture], …]}` together |

**Set up the rig**

| | |
|---|---|
| `POST /api/channel/<0..7>` | an output: `protocol`, [`fixtures`](PATCH.md#fixtures) with the settings of each, `gaps`, `color_order`, `gamma_x10`, `clock_hz`, and [its patch](PATCH.md#what-drives-an-output). A [DMX512 port](PATCH.md#a-dmx512-port) only reads `universe_start` and `dmx_start`. `fixtures` is the whole list: 400 if one is wrong. On a RibBit line whose bars are known, it only changes their settings: 400 if it moves or resizes one, or with `gaps`. The bars then write what their white LED does: `search.step` is `running` meanwhile, and a save in the meantime is a 409 that says what is left out |
| `GET /api/ribbit`, `POST /api/ribbit/detect` | [V2 shield](HARDWARE.md#which-shield) only, 404 without it. The cards of the RibBit lines and the last search; `{"output": 0}` starts [one](RIBBIT.md#on-a-pixfrog), on an output already set to RibBit. Read the first until `search.step` is no longer `running` |
| `POST /api/autopatch` | [an address for everything](PATCH.md#auto-patch) |
| `POST /api/groups` | the groups, whole list |
| `POST /api/stage` | the stage plan: `[[output, fixture, "path"\|"ring"\|"grid", arg, x1, y1, …], …]`, in LED pitches, y down |

**Set up the show**

| | |
|---|---|
| `POST /api/effect/<n>`, `/palette/<n>`, `/scene/<n>`, `/trigger/<n>` | changes one; `/delete` after it removes it (409 while something uses it) |
| `POST /api/effects/add`, `/palettes/add`, `/scenes/add`, `/triggers/add` | adds one; `/move` instead of `/add` reorders. A scene with `{"name", "from": "live"}` is what plays |
| `POST /api/profiles`, `/api/control` | the DMX profiles, whole list; the control universe |
| `POST /api/midi` | the MIDI map |
| `POST /api/live/layout` | the blocks of the Live screen, `{"live_layout": {…}}`; `null` = as on a new box |
| `POST /api/fseq/upload`, `/api/fseq/playlist` | sequences |

**Run the box**

| | |
|---|---|
| `POST /api/global` | network, inputs, screen, names, signal loss |
| `POST /api/ota` | a new firmware, the raw `.bin` |
| `POST /api/restore` | a backup, or a show file. Without a V2 shield, its RibBit and DMX512 outputs come back off. The white LED of the bars of a RibBit line stays as they have it |
| `POST /api/loglevel`, `/api/audio/test`, `/api/rollback/ack` | the level of the logs, a chime on the speaker, a rolled-back update seen |
| `POST /api/reboot`, `/api/factory-reset` | |

The bodies of the show:

```json
{"name": "Chase", "generator": 1, "colors": ["#ff2000"], "speed": 40, "param": 4,
 "phaser": {"wave": "sin", "rate": 20, "spread": 16}, "matricks": {"block": 2}, "invert": false}

{"name": "Sunset", "colors": ["#ff4000", "#ff0060"]}

{"name": "Opening", "layers": [{"blend": "cover", "level": 100}, {"blend": "add", "level": 60}],
 "parts": [
  {"group": -1, "layer": 0, "effect": 0, "palette": 2, "across": "sweep", "turn": 90},
  {"group": 1, "layer": 1, "effect": 4, "palette": -1, "fixture_mode": "chain", "reverse": false}]}

{"name": "White strobe", "mode": "held", "groups": 0, "effect": -1, "palette": -1, "scene": -1,
 "strobe_hz": 12, "blend": "cover", "level": 100, "fade_in": 0, "fade_out": 0}
```

An effect, a palette, a scene, a trigger.

- The generators, from 0: solid, chase, rainbow, blobs, gradient, fade, twinkle, fire, scanner,
  wave, stripes.
- `group`, `effect`, `palette` and `scene` are places in their lists. `group` −1 is everything,
  `palette` −1 the effect's own colours. `effect` −1 is steady, −2 the same as everything,
  −3 black.
- In a trigger, `mode` is `held`, `toggle` or `once`; `groups` a bit per group, 0 for
  everything; a `scene` plays in place of the effect; `length`, for `once`, and the fades are
  in ms.

Fields left out of a `POST` keep their value. Lists count from 0. Names are UTF-8, and
one too long for its field is cut between two characters.

```bash
curl http://pixfrog.local/api/status
curl -X POST http://pixfrog.local/api/channel/0 \
     -H 'Content-Type: application/json' \
     -d '{"protocol": "WS2815", "fixtures": [{"first": 1, "count": 60}, {"first": 61, "count": 60}]}'
```

### WebSocket

`GET /api/ws` pushes instead of being asked:

- **The status**, `{"type": "status", …}`, once a second and as soon as the show changes.
- **The outputs**, in binary, 5 times a second: `'P'`, the number of outputs, then for
  each a count *n* (64 at most) and *n* RGB triplets.
- **Every LED**, 25 times a second, once the client has sent `leds 1`: `'L'`, the number
  of outputs, then for each its LED count and *n* (16 bits, little-endian, 512 at most)
  and *n* RGB triplets. `leds 0` goes back.

A client that reads too slowly misses frames, always whole ones. One that reads nothing
for 10 seconds is disconnected.

## Console

On the USB port, at 115200 baud. A line is a command. The answer is `key=value` lines
then `OK`, or `ERR` and a reason.

| Command | |
|---|---|
| `status`, `stats`, `tasks`, `version` | how the box is doing |
| `global [<key> <value>]` | the settings of the box |
| `ch <n> [<key> <value>]` | an output, from 0 |
| `fix <ch> <n\|all> [<key> <value>]` | the settings of [its fixtures](PATCH.md#fixtures), from 1 |
| `overlaps`, `autopatch <base> …` | the patch |
| `scene`, `fx`, `palette`, `profile`, `ctrl` | the show, and its DMX side |
| `ribbit`, `ribbit detect <n>` | the cards of the RibBit lines, [V2 shield](HARDWARE.md#which-shield) only |
| `show …`, `trigger [press\|release\|off <n>]` | the live controls, the triggers |
| `fseq …` | sequences |
| `dmxw <universe> <slot> <hex>`, `dmxr`, `pixr <ch>` | writes and reads a universe, reads the pixels of an output |
| `cal <n>` | test patterns on the 16 lines |
| `loglevel <level>`, `reboot`, `factory-reset` | |

`firmware/tools/uartctl.sh "status" "ch 0"` runs commands from a shell and exits with an error if
one is refused. Opening the port restarts the board, and the script waits for it.

## For who works on the page

- **One file**, `firmware/components/web_config/src/web_ui.html`. The server has one source per
  area; the map is at the top of `web_internal.h`.
- **It draws with the code of the firmware.** `engine/engine.cpp` compiles the effect and
  stage headers to `engine.wasm`, for the previews and for the online demo. There is no
  JavaScript copy of an effect. After a change in `dmx_logic.h`, `stage_logic.h` or
  `across_logic.h`, rebuild it with `engine/build.sh` and commit the result.
- **MIDI stays in the browser.** The box keeps the map and never hears a note. Browsers
  give MIDI to secure pages only, which the page of a box is not: a copy of the page on
  the project's site opens in a small window and passes the notes on.
- **A page only writes to the box that served it.** What the Live screen does on other
  boxes goes through that one, as
  [Art-Net commands](NETWORK.md#commands-of-another-pixfrog).
- **Styles**: colours come from the `:root` palette, repeated looks are classes, buttons
  carry their role (`.btn-pri`, `.btn-sec`, `.btn-dng`).
