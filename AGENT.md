# AGENT.md

Quick orientation for any agent (or human) working in this repo.

**Operational how-tos live in `.claude/skills/<name>/SKILL.md`** (plain
markdown, auto-loaded by Claude Code at the repo root, readable by anyone).
This file keeps the rules, invariants and design facts.

## What this is

Firmware for an 8-channel ArtNet → LED driver on ESP32-P4. Each channel drives an LED strip (WS/SK NRZ or APA/SK/LPD clocked SPI); DMX512 output was removed and lives in the DMX node firmware (a separate project forked from this one). Detailed design in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md); hardware in [docs/HARDWARE.md](docs/HARDWARE.md); per-protocol timings in [docs/PROTOCOLS.md](docs/PROTOCOLS.md); target board ([Waveshare ESP32-P4 Module DEV-KIT](https://docs.waveshare.com/ESP32-P4-Module-DEV-KIT/Resources-And-Documents)).

## Conventions

- **C++17**, no exceptions, no RTTI. Don't add `try`/`catch` or `dynamic_cast`.
- **No designated initializers** (`{.field = …}`) outside of `main.cpp` and IDF struct fills — they're a GCC extension under `-std=c++17` and break `-Wpedantic` host builds.
- **Comments**: don't restate what the code does. Only write a comment when WHY is non-obvious (hidden invariant, datasheet quirk, workaround). PR descriptions are not stored in code.
- **No allocation on the hot path**. Everything `compose_task` / `render_task` / ISR touches is allocated at boot.
- **ISRs are `IRAM_ATTR`** and only `xSemaphoreGiveFromISR` / increment a counter.
- **Atomic pointer swaps** for cross-thread data, not mutexes. See `dmx_manager` for the pattern.
- **Read-modify-write atomics are 32-bit** (`exchange`, `fetch_*`, `compare_exchange_*`): on
  the ESP32-P4 a sub-word RMW clobbered a neighbouring variable written by the other core.
  8/16-bit atomics are fine for plain load/store. `tools/lint_atomics.py` (CI) enforces it.
- **Config writes take the config lock** (every `config::set_*` does); a read-modify-write
  wraps `get → change → set` in `config::ScopedLock`. Never hold it around a service
  start/stop (`web::stop` waits for httpd handlers that may want the lock). The frame pipeline
  (`compose_task`, `render_task`) never takes it: what an output plays is read with `config::copy_scene_part()` (seqlock
  over the effect, palette and scene banks). See ARCHITECTURE §6.

## Module map

| Path                           | Responsibility                                          |
|--------------------------------|---------------------------------------------------------|
| `boards/esp32_p4_devkit.h`     | Single source of truth for pinout / I2C addrs           |
| `components/led_protocols`     | Pure C++ NRZ + SPI encoders (host-testable)             |
| `components/led_output`    | 16-bit LED bus output: PARLIO TX loop (default, triple-buffered PSRAM FBs) or legacy LCD_CAM RGB backend (Kconfig choice, NOT CI-built, double-buffered), calibration |
| `components/net`               | IP addressing (static / DHCP / fallback), applied at boot and live  |
| `components/artnet`            | UDP receiver + parser; ArtDmx/Poll/Sync/Address/IpProg/Trigger/TimeCode/Command |
| `components/sacn`              | sACN (E1.31) receiver: multicast joins, priority gate (opt-in) |
| `components/dmx_manager`       | Universe pool, channel mapping, capacity check, sync, scene zones + crossfade, show control (master/blackout/strobe, live controls, DMX control universe — docs/SHOW_CONTROL.md) |
| `components/config_store`      | NVS-backed `GlobalConfig` + `ChannelConfig`             |
| `components/fseq_player`       | `.fseq` playback from microSD (SDMMC + FATFS, zstd)     |
| `components/fpp_sync`          | FPP MultiSync receiver: slaves FSEQ playback to a master |
| `components/web_config`        | Opt-in HTTP server: config SPA, REST API, OTA (see below) |
| `components/ui`                | Display drivers (NV3007 default; ST7789 / SSD1306 alternates), canvas, seesaw encoder, menu FSM, backlight PWM |
| `components/control_console`   | UART0 command server: full config get/set, telemetry, DMX injection |
| `components/audio`             | ES8311 codec + speaker (boards with the R52 mod, docs/HARDWARE.md §2.7): synthesized UI sounds, volume |
| `main/main.cpp`                | Boot orchestration + the frame pipeline (`compose_task` core 0, `render_task` core 1) |
| `tools/fontgen`                | Host tool: TTF → `font_data.cpp` (anti-aliased TFT font) |
| `tools/oledfont`               | Host tool: hand-drawn 5×7 → `font_oled.cpp` (crisp 1bpp OLED font) |
| `tools/splashgen`              | Host tool: `frog-anim.svg` → `splash_anim.cpp` (TFT frog anim)|
| `tools/oledsplash`             | Host tool: TFT splash frame → `splash_oled.cpp` (static OLED frog logo) |
| `tools/emulator`               | SDL2 host emulator of the TFT UI (no IDF)               |
| `tools/uartctl.sh`             | One-shot client for the control console                 |
| `hardware/pixfrog_shield/`     | pixfrog_rack *board*: KiCad shield, 74HCT245 5V buffers, TVS, JST outputs (see its README) |
| `hardware/pixfrog_rack/`       | pixfrog_rack *meca*: Fusion 360 1U enclosure (chassis, UI holder, PSU, XLR) |
| `hardware/pixfrog_satellite/`  | pixfrog_satellite *board*: KiCad repeater for the far end of a long run, Schmitt buffer + power injection (*meca*: WIP) |
| `docs/img/frog-anim.svg`       | Animated logo: source for web + baked splash            |

## Workflows → skills

| Skill | Operation |
|---|---|
| [build](.claude/skills/build/SKILL.md) | IDF build (docker or devcontainer), nv3007 default + st7789/oled overlays, sdkconfig traps |
| [flash](.claude/skills/flash/SKILL.md) | Flash over `/dev/ttyACM0`, boot-log capture, WSL2 replug |
| [host-tests](.claude/skills/host-tests/SKILL.md) | Every host suite via ctest (`tests/`), ASan/UBSan, whole-firmware coverage (`tools/coverage.py`, Codecov) |
| [ci-local](.claude/skills/ci-local/SKILL.md) | Replay all CI jobs locally |
| [format](.claude/skills/format/SKILL.md) | clang-format (style: `.clang-format`, don't bypass) |
| [emulator](.claude/skills/emulator/SKILL.md) | SDL2 UI emulator, headless stdin protocol |
| [regen-fonts](.claude/skills/regen-fonts/SKILL.md) | Regenerate `font_data.cpp` / `font_oled.cpp` |
| [regen-splash](.claude/skills/regen-splash/SKILL.md) | Regenerate `splash_anim.cpp` / `splash_oled.cpp` |
| [uartctl](.claude/skills/uartctl/SKILL.md) | Drive the device over UART (config, telemetry, DMX injection) |

## Web configuration UI

`components/web_config`: optional HTTP server (port 80) with an embedded SPA + REST API,
one source per API area (`api_config/show/live/midi/stage/status/fseq/system.cpp`, `web_push.cpp`,
`web_mdns.cpp`; the map is at the top of `web_internal.h`).
Controlled by `GlobalConfig::web_enabled` (NVS-backed, default **off**). No TCP socket is
opened while the flag is off — opt-in only. Toggle from the Network submenu, via
`global web_enabled 0|1` in the UART console, or via POST `/api/global`.

REST endpoints (all JSON; every POST/DELETE, plus `GET /api/logs` and `GET /api/coredump`,
behind the optional password). Names are UTF-8: one longer than its field (15 bytes, 17 and 63
for the two of the box) is cut between two characters, by `config::close_name()`:
- config: `GET /api/config`, `POST /api/global`, `POST /api/channel/{0..7}[/identify]`
  (3 blinks), `POST /api/identify` (`{outputs:mask}`, default every configured
  output, blinked one after the other; `{fixtures:[[output, fixture],…]}` blinks those
  together, over what plays, fixture -1 = the whole output),
  `POST /api/autopatch`, `GET /api/backup`, `POST /api/restore`; `GET /api/config`
  carries `patch_clashes`, the saved ranges that share DMX channels (PROTOCOLS
  §Auto-patch, overlap check)
- effect bank: `POST /api/effect/{n}[/delete]` (`{name, generator, colors, speed, param}`;
  delete answers 409 while a scene plays the effect; `colors` are its own, played when
  neither the scene nor the desk gives a palette), `POST /api/effects/add|move`
- palettes: `POST /api/palette/{n}[/delete]` (`{name, colors}`, 1–4 colours; delete answers
  409 while a scene uses it), `POST /api/palettes/add|move`
- scenes: `POST /api/scene/{n}[/play|/stop|/delete]` (`{name, parts:[{mask | group, effect,
  palette, fixture_mode, reverse, across, turn, x, y, phaser_only}]}`; `group` and `palette`
  are indices, -1 = none; `across` = `"off"|"sweep"|"circles"|"radar"` over the stage plan; play takes
  `{}` = everywhere its parts are, `{"outputs":mask}` or `{"group":g}`),
  `POST /api/scenes/add|move|stop`
- groups: `POST /api/groups`; stage plan: `POST /api/stage` (`{stage:[[output, fixture,
  "path"|"ring"|"grid", arg, x1, y1, …],…]}`, whole or not at all; `StageItem` in
  `config_store.h`: fixture -1 = the LEDs of no fixture, lengths in LED pitches, y down)
- fixture DMX profiles: `POST /api/profiles`, `GET /api/profile/{n}/fixture` (OFL profile)
- show control: `POST /api/show`, the one command of the live controls (what it takes: docs/SHOW_CONTROL.md
  "The command"; answers the `show` of the status), `POST /api/control`,
  `GET /api/control/fixture` (OFL profile);
  what a MIDI controller and the keyboard do on the Live screen: `POST /api/midi`
  (`{midi:["note:0:36 scene:3", "cc:0:7 level:all held", …]}`, the whole map, at most 128;
  the grammar is at the top of `api_midi.cpp`)
- FSEQ: `GET /api/fseq/files`, `POST /api/fseq/play` (`{filename, loop?}` or
  `{playlist:true}`), `POST /api/fseq/stop|upload`, `GET|POST /api/fseq/playlist`
  (`{loop, autostart, items:[{name, repeat}]}`, 16 items, own NVS blob, in the backup)
- system: `GET /api/status`, `GET /api/ws` (WebSocket: the status JSON at 1 Hz
  as `{"type":"status",…}` text frames + a 5 Hz binary output preview — `'P'`,
  output count, per output n + n RGB triplets, n ≤ 64; a client that sends the text
  `leds 1` gets every LED at 25 Hz instead, until `leds 0` — `'L'`, output count, per
  output its LED count and n, 16-bit little-endian, + n RGB triplets, n ≤ 512),
  `GET /api/diag`, `GET /api/logs`, `POST /api/loglevel`,
  `GET|DELETE /api/coredump`, `POST /api/rollback/ack`, `POST /api/ota` (raw .bin body),
  `POST /api/reboot`, `POST /api/factory-reset`, `GET /api/peers`,
  `POST /api/audio/test` (the speaker chime; 409 without a speaker or at volume 0),
  `GET /` (SPA), `GET /engine.wasm` (what the SPA draws its previews with)

**The page draws with the firmware's code**: `components/web_config/engine/engine.cpp`
compiles `dmx_logic.h`, `stage_logic.h` and `across_logic.h` to `engine.wasm`, committed like
the other generated sources. The effect preview, a scene tried on the stage plan and the online
demo all come out of it, never out of a JavaScript copy. After a change in one of these headers,
rebuild it (`docker run --rm -v "$PWD":/src -w /src -u "$(id -u):$(id -g)" emscripten/emsdk
components/web_config/engine/build.sh`); `tests/web` compares it with the host firmware.

**MIDI stays in the browser**: the box keeps the map (`config::MidiMap`), never hears a
note. A browser gives MIDI to secure pages only, which a box's is not, so `web_ui.html`
is also deployed as `https://lefix2.github.io/pixfrog/midi.html` (`pages.yml`; or saved as
a file, for want of Internet): there it runs `linkPage()`, a small window that hands the
controllers to the box's page by `postMessage`. What an APC mini does out of the box is
`midiUsual()`.

Multi-node: every box is `pixfrog-<last 4 hex of MAC>.local`; the alias
`pixfrog.local` is published (delegated hostname) by one box at a time —
`web_hub` browses `_http._tcp` every 15 s and the election in `hub_election.h`
picks a box marked `hub_preferred` (Network screen, `global hub_preferred`),
else the lowest MAC; a sibling unseen for 45 s is forgotten, so a dead holder
is replaced. The TXT record carries `product=pixfrog`, `node`, `fw`, `mac`,
`hub`; a box without `mac` (older firmware) takes no part. `GET /api/peers`
browses mDNS for sibling pixfrogs (filtered on the `product=pixfrog` TXT
record, self listed first, each with `host`/`mac`/`hub`, `alias:true` on the
holder). With several boxes the SPA puts a tab bar at the very top of the page,
`[All pixfrogs] [box A] [box B] …` in name order. No box is shown as the master:
the alias only decides which box serves the page. "All" is the overview, one
card per box (its outputs live on its stage plan, status, playback, alerts) from
cross-origin `GET /api/status`, `GET /api/config` and its WebSocket. A
box tab shows that box's UI full page: the native one for the box that served
the page, a sibling in a full-page `iframe` (`/?embed=1`: no tab bar of its
own, so menus never nest). Opened as `pixfrog.local` the page starts on "All";
by a unique name or IP, on that box. No
cross-origin writes: what the Live screen does on other boxes goes to the one that
served the page (`boxes` of `POST /api/show`), which passes it on as an `ArtCommand`
to those with `follow_live` on (off by default: the web password does not stop it;
PROTOCOLS §8). All JSON GET responses carry `Access-Control-Allow-Origin: *`
(simple read-only requests, no preflight); writes stay behind Basic auth.

SPA styling (`web_ui.html`, one embedded file): colours are `var(--…)` from the
`:root` palette (never a raw theme hex — a theme change is that one line);
repeated looks are classes (`.field`, `.f-label`, `.eyebrow`, `.card`, …) and
buttons carry their role (`.btn-pri` / `.btn-sec` / `.btn-dng`, which own the
hover); one-off layout and JS state (`display:none`) stay inline. Canvas
colours (`data-color`, sparklines) stay hex. Lucide swaps `<i>` for `<svg>`
keeping `class` but not `style`: colour an icon through a class or its parent.

Auth: HTTP Basic on every POST/DELETE and on the two GETs that may leak a
secret (`/api/logs`, `/api/coredump` — raw RAM); other GETs stay open. Enabled by setting an admin
password (`web_password` via the SPA, `/api/global`, or UART
`global web_password <pwd|->` — `-` clears). No password set (the default) =
no auth — optional by design (private show networks). Stored as a salted
PBKDF2-HMAC-SHA256 (4096 rounds) in GlobalConfig — a hash from an older firmware
(single SHA-256) still checks and is upgraded on the next login. The KDF costs
~220 ms on the P4, so the last accepted password is remembered in RAM (fast
salted hash, tied to the stored hash) and repeat requests skip it; UART is the physical
recovery channel. There is no TLS: Basic auth sends the password in clear on
every request, readable by anyone on the show network.

This is the only TCP surface beyond ArtNet UDP — the strict "no extra network surface" rule
applies to *always-on* listeners; this one is opt-in and user-controlled.

## Hard rules

- **Never commit to `main`** — it is protected on GitHub (PR-only, CI checks
  required, no force-push). Every change, however small (fix, docs, tooling),
  goes on a feature branch (`feat/…`, `fix/…`, `docs/…`, `chore/…`) and lands
  through a pull request once CI is green.
- **CI must pass locally before any push**: `./tools/ci-local.sh` replays every
  `ci.yml` job (format check, host suites plain + ASan/UBSan + coverage, emulator build + smoke test + menu crawl/goldens,
  SPA browser tests, fuzzing (15 s per target locally),
  nv3007 + st7789 + oled IDF builds). Never push and "let CI find out".
- **Coverage never goes down**: a PR that lowers the project coverage by more
  than 0.1 point against its merge-base fails CI (`tools/coverage_gate.py`,
  Codecov figures; ci-local runs the same check on the local lcov). Add tests
  with the code; a deliberate, explained drop takes the `coverage-drop-ok` label.
- A change in `led_protocols`, `dmx_manager`, or `artnet` requires the matching
  host suite green.
- The canonical proof for IDF-bound refactors is `idf.py build` — natively in
  the devcontainer (`.devcontainer/`, built on the CI image `espressif/idf:v5.5`)
  or through that same docker image. ESP32-P4 requires IDF **v5.5+** (P4
  LCD_CAM RGB panel driver).

## Control console (UART)

`components/control_console`: line-oriented command server on the UART0
console — every config field get/set, telemetry, calibration, DMX injection
without ArtNet, universe/pixel buffer readback. Protocol: `key=value` lines
then `OK`, or one `ERR <reason>` line. Use `tools/uartctl.sh` (see the
[uartctl](.claude/skills/uartctl/SKILL.md) skill) rather than raw pyserial.

Hardware facts: `/dev/ttyACM0` is a **USB-UART bridge into UART0** (CDC-ACM,
but *not* the P4's native USB-Serial-JTAG), and **opening the port can
auto-reset the board** — sync on the `pixfrog>` prompt first (uartctl does).
Console config writes share `ui_task`'s NVS path and are not locked against
it — don't turn the encoder while a script is configuring the device.

## Generated sources — never hand-edit

Fonts and splash are **generated**; regenerate instead of editing the tables
(commands in the [regen-fonts](.claude/skills/regen-fonts/SKILL.md) /
[regen-splash](.claude/skills/regen-splash/SKILL.md) skills):

- `font_data.cpp` (TFT, anti-aliased 6×8 from TTF) and `font_oled.cpp` (OLED,
  crisp 1bpp 5×7). Cell geometry (6×8) is fixed in both `fontgen.cpp` and
  `font.h` and must stay in sync — `menu.cpp` layout maths depends on it.
- `splash_anim.cpp` / `splash_oled.cpp`, baked from `docs/img/frog-anim.svg` —
  the **single source of truth**, also embedded by the web page.
- Generated/vendored files are listed in `.clang-format-ignore`.

## Don'ts

- Don't add features that aren't on the user's TODO list ([TODO.md](TODO.md)).
- Don't add WiFi, mDNS, or any extra *always-on* network surface — design
  rule. ArtNet UDP is the only default listener; sACN (UDP 5568) and the web
  UI (TCP 80) exist but are strictly opt-in (`sacn_enabled` / `web_enabled`,
  both default off — no socket while disabled).
- Don't write to NVS from the frame pipeline tasks or ISRs — only from `ui_task`.
- Don't put a frame-buffer-sized allocation in SRAM — that lives in PSRAM.
- Don't sleep in ISRs, don't `printf` in ISRs, don't grab mutexes in ISRs.
- Don't add a comment block to "summarize" what a function does when the name + types already say it.
