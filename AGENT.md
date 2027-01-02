# AGENT.md

For whoever works in this repository, human or not: the rules, the map, and the traps.

- How the firmware is built: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md). Read it before
  you touch the frame pipeline, the memory or a lock.
- How to do something (build, flash, test…): `.claude/skills/<name>/SKILL.md`, plain
  markdown, [listed below](#how-to).
- What to work on: [TODO.md](TODO.md), and nothing else.

## Rules

**Process**

- **Never commit to `main`.** Every change goes on a branch (`feat/…`, `fix/…`, `docs/…`,
  `chore/…`) and lands by pull request, with CI green.
- **`firmware/tools/ci-local.sh` is green before any push.** It replays every job of `ci.yml`.
  Never push to let CI find out.
- **Coverage never drops** by more than 0.1 point (`firmware/tools/coverage_gate.py`). Tests come with
  the code. A deliberate drop is explained and takes the `coverage-drop-ok` label.
- **No feature that is not in TODO.md.**
- An IDF-bound refactor is proved by `idf.py build`, with IDF 5.5 or later.

**Design**

- **Art-Net is the only listener by default.** No WiFi, and no other network surface that is
  always on. sACN, OSC, FPP and the web page are opt-in and open no socket while off.
- **Nothing is allocated on the hot path.** What `compose_task`, `render_task` and the ISRs
  touch is allocated at boot. Frame-sized buffers live in PSRAM.
- **The frame pipeline never takes the config lock and never writes to flash.** It reads what
  plays with `config::copy_scene_look()`. Only `ui_task` writes to NVS.
- **An output is its fixtures.** `ChannelConfig::pixel_count` is derived from them on every
  write and at load. Nothing sets it. The pixel buffer holds their pixels one after the other,
  each from its start: direction, grouping and dead LEDs exist only in the encoder (`led::Walk`).
- **What needs the V2 shield is not there without it.** `config::shield_v2()` decides, and
  `led::offered()` for a protocol: page, menu, console, API, a restored backup. What touches
  its pins asks `config::shield_v2_wired()`: a bench build simulates the shield on a V1.
- **Buffers cross threads by atomic pointer swap**, as in `dmx_manager`, not under a mutex.
- **Read-modify-write atomics are 32-bit** (`exchange`, `fetch_*`, `compare_exchange_*`). On
  the ESP32-P4 a narrower one can clobber its neighbour. `firmware/tools/lint_atomics.py` checks.
- **Config writes take the config lock**, as every `config::set_*` does. A read-change-write
  goes under one `config::ScopedLock`. Never hold it while a service starts or stops:
  `web::stop` waits for handlers that may want it.
- **ISRs are `IRAM_ATTR`**, give a semaphore or count, and do nothing else: no sleep, no
  `printf`, no mutex.

**Code**

- C++17, no exceptions, no RTTI. `.clang-format` decides the style.
- No designated initializers outside `main.cpp` and the IDF structs: they break the
  `-Wpedantic` host builds.
- A comment says why, when it is not obvious: an invariant, a quirk of a datasheet. Not what
  the code does.
- Logic that can run without a board goes in a header without IDF (`*_logic.h`), with its
  host suite.

**Documentation**

- It describes what is, not how it came to be: git keeps the history.
- A change of behaviour changes its page in the same pull request.

## Map

The firmware, the hardware and the documentation each have their folder.

| In `firmware/` | |
|---|---|
| `sdkconfig.defaults`, `partitions.csv` | the settings of ESP-IDF, the flash |
| `cmake/` | the correction of the I2C driver of ESP-IDF 5.5, gone by itself from 5.5.2 on |
| `boards/esp32_p4_devkit.h` | the pins and I2C addresses, their only source |
| `main/main.cpp` | the boot, `compose_task` on core 0, `render_task` on core 1 |
| `components/led_protocols` | encoders and timings, pure C++ |
| `components/led_output` | the 16-bit bus: PARLIO TX (default), or LCD_CAM, which CI does not build; the DMX512 ports of a V2 |
| `components/shield` | which shield is there; on a V2, the mode of each output and the jobs on a RibBit line: the search for its cards, the setting of a bar |
| `components/dmx_manager` | universes, patch, sync, scenes, layers, effects, live controls, triggers, levels |
| `components/config_store` | the settings, in RAM and NVS, and their conversion |
| `components/artnet`, `sacn`, `osc`, `fpp_sync` | the receivers |
| `components/net` | IP addressing, at boot and live |
| `components/fseq_player` | `.fseq` from the microSD |
| `components/web_config` | the page, the API, updates. Map at the top of `web_internal.h` |
| `components/control_console` | the console on UART0 |
| `components/ui` | screens, encoder, menu, backlight |
| `components/audio` | the speaker, on boards [modified for it](docs/HARDWARE.md#speaker) |
| `tests/` | the host tests: [tests/README.md](firmware/tests/README.md) |
| `tools/emulator` | the UI of the box on a PC |
| `tools/hw_validate` | the regression suite on a real board |
| `tools/uartctl.sh` | a console command from a shell |
| `tools/demo` | the online demo |

| Elsewhere | |
|---|---|
| `hardware/meca/` | the cases, Fusion 360: the rack, the satellite |
| `hardware/pcb/V1/` | the boards of the rack (`pixfrog_shield`) and of the satellite, KiCad 10 |
| `hardware/pcb/V2/` | in development: LED bars on 48 V and RS-485. `lilypad/led`, the card of a bar, `lilypad/pwr`, the card of the supply, `led_strip`, the strips, `pixfrog_shield`, the shield that drives them |
| `.github/pages` | the site |

| Document | |
|---|---|
| [ARCHITECTURE](docs/ARCHITECTURE.md) | pipeline, tasks, memory, locks |
| [PATCH](docs/PATCH.md) | outputs, fixtures, groups, DMX addresses |
| [SHOW_CONTROL](docs/SHOW_CONTROL.md) | scenes, layers, triggers, Live, the desk, priorities |
| [NETWORK](docs/NETWORK.md) | Art-Net, sACN, OSC, FPP |
| [API](docs/API.md) | web page, REST, WebSocket, console |
| [PROTOCOLS](docs/PROTOCOLS.md) | LED timings and encoding |
| [HARDWARE](docs/HARDWARE.md) | pins, wiring, rack, satellite |
| [LONG_RUNS](docs/LONG_RUNS.md) | study: 48 V and differential links |
| [RIBBIT](docs/RIBBIT.md) | the protocol between an output and the cards of its LED bars |

## How to

| Skill | |
|---|---|
| [build](.claude/skills/build/SKILL.md) | the firmware, for each display, and the traps of `sdkconfig` |
| [flash](.claude/skills/flash/SKILL.md) | over USB, with the boot log |
| [host-tests](.claude/skills/host-tests/SKILL.md) | every host suite, sanitizers, coverage, fuzzing |
| [ci-local](.claude/skills/ci-local/SKILL.md) | all of CI, before a push |
| [format](.claude/skills/format/SKILL.md) | clang-format |
| [emulator](.claude/skills/emulator/SKILL.md) | drive the UI of the box without a box |
| [uartctl](.claude/skills/uartctl/SKILL.md) | drive a real box over USB |
| [hw-validate](.claude/skills/hw-validate/SKILL.md) | check every feature on a real box |
| [regen-fonts](.claude/skills/regen-fonts/SKILL.md), [regen-splash](.claude/skills/regen-splash/SKILL.md) | the generated sources |

**Generated, never edited by hand:** `font_data.cpp`, `font_oled.cpp`, `splash_anim.cpp`,
`splash_oled.cpp` (from `docs/img/frog-anim.svg`), `engine.wasm`, and the captures of
`docs/img` (`firmware/tools/screenshots`, `firmware/tools/effects_gallery`). The 6×8 cell of the fonts is fixed
in `fontgen.cpp` and in `font.h`: the menu counts on it.

## Traps

**Console.** `/dev/ttyACM0` is a USB-UART bridge to UART0, not the USB of the chip. Opening it
can restart the board: wait for the `pixfrog>` prompt, as `uartctl.sh` does. Do not turn the
knob while a script sets the box up.

**Texts of the page.** A field has a short technical name; what it does goes in the bubble of its
`i` (`data-tip`, or `tip()` in a script), not in a paragraph. States and warnings stay in sight.
Every text has its French in `FR`.

**Page and engine.** The previews and the demo draw with `engine.wasm`, compiled from
`dmx_logic.h`, `stage_logic.h` and `across_logic.h`, and the *Line calculator* computes with
`line_logic.h` through it. After a change in one of them, rebuild it and commit it;
`firmware/tests/web` compares it with the firmware:

```bash
docker run --rm -v "$PWD":/src -w /src -u "$(id -u):$(id -g)" emscripten/emsdk \
    firmware/components/web_config/engine/build.sh
```

**Style of the page.** Colours are `var(--…)` of the `:root` palette, except in canvas and
`data-color`. Repeated looks are classes. Lucide replaces `<i>` by `<svg>` and keeps `class`,
not `style`: colour an icon by a class.

**Names** are UTF-8. One too long for its field is cut between two characters by
`config::close_name()`.

**Password.** Every `POST` and `DELETE` asks for it, and so do `GET /api/logs` and
`GET /api/coredump`: a new route that can leak a secret has to as well. Checking a hash takes
220 ms, so the last good password is remembered in RAM.

**Several boxes.** `web_hub` elects who answers to `pixfrog.local` (`hub_election.h`). A page
reads the other boxes across origins and never writes to them: that goes through its own box,
as an `ArtCommand`.

**MIDI.** The grammar of the map is at the top of `api_midi.cpp`. The page is also deployed as
`midi.html` on the site, where it runs `linkPage()`.

**`sdkconfig`** is only seeded from the defaults when it does not exist. Delete it after a
change of defaults or of display.
