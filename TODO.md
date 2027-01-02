# TODO — product roadmap

The open backlog, by theme. Features land only from this list
([AGENT.md](AGENT.md)). ★ marks a good first pick, *(owner)* what needs the
hardware or the CAD. A finished item is removed.

## Bugs & small fixes

- [ ] **Network silent after a USB-flash reset** (seen once) — link up and static
      IP, but no ping nor HTTP for about a minute; a UART reset fixed it. If it
      comes back, capture EMAC/PHY state and ARP from the PC before resetting.

## Show control & scenes

- [ ] **Per-scene fade time** — the fade is global (`scene_fade_ms`, desk
      overridable); a per-scene value takes the bytes reserved for it in
      `config::Scene`.
- [ ] **Shared scene clock without a page** — the boxes that go along with a
      Live screen have its clock (`ArtCommand`, [NETWORK](docs/NETWORK.md)) as long as the
      page is open. Alone, or driven by a desk, each animates from its own
      `esp_timer` phase and neighbours drift: let one box give the time to
      those that follow it.
- [ ] **GPIO trigger inputs** — debounced dry-contact inputs mapped to scene /
      sequence / stop / blackout; museum and escape-room staple. The header has
      one free pin, GPIO1 (the optional status LED).
- [ ] **Time-of-day scheduling** — start/stop scenes or playlists on a
      schedule; needs opt-in SNTP and/or an RTC on the shield.

## Pro lighting control

Drive the box like a conventional fixture, not only as a pixel-mapped node.

- [ ] ★ **GDTF export of a profile** — a native fixture file for GrandMA3, next
      to the OFL one.
- [ ] **Editing effects and palettes on the device** — the SHOW menu plays any
      effect in any palette, and fixtures and scenes are edited on the TFT /
      OLED; what an effect is made of (generator, phaser, Block / Groups /
      Wings) and the colours of a palette are still web / console only.

## FSEQ / standalone playback

- [ ] **Pacing tied to the render clock** — the player paces on FreeRTOS
      ticks, independent of `render_task`: a 40 fps file on a 60 Hz render
      judders. Pick the FSEQ frame by elapsed time in the render loop.
- [ ] **Block handling** — O(n) block lookup + offset recompute per frame, and
      a whole ≤ 2 MB zstd block decompressed at once (can exceed a frame
      period). Precompute offsets, decompress the next block ahead of time.
- [ ] **FPP MultiSync tolerance** — `kToleranceMs = 100` is 4 frames at
      40 fps; slew the pacing clock for small drifts instead of seeking.
- [ ] **Audio with FSEQ** — play the sequence's media file in sync through the
      on-board ES8311 codec (I2C 0x18): a standalone mini-FPP.

## Network & protocols

- [ ] **Inter-controller frame sync (PTP)** — genlock several boxes (±µs) where
      no ArtSync master exists. The P4 EMAC does IEEE 1588v2 hardware
      timestamping and IDF ships the API + a master/slave example; feed the
      disciplined time into `render_task`'s `next_frame_us` deadline. Opt-in
      (`ptp_enabled`), free-run fallback, defined precedence vs ArtSync.
      Retire first on ≥ 2 boards: the known RMII_CLK ⇄ PSRAM issue at 200 MHz,
      and the IP101 clock prerequisites.
- [ ] **Art-Net opcodes** — `ArtDiagData` (diagnostics to subscribed
      controllers); `ArtFirmwareMaster` only for completeness (web OTA is
      better).

## Output & performance

- [ ] **Adaptive PCLK / sample density** — NRZ is encoded at 16 MHz with 20
      samples per bit where 3-4 at ~3.2 MHz suffice: frame buffers and
      PSRAM/DMA bandwidth are 5-6× larger than needed. Choose the density per
      frame from the protocol mix (clocked protocols keep 16 MHz).
- [ ] **Buffer sizes for longer lines** — at low refresh the wire allows more
      than the 1024 px cap (WS2815 @20 Hz ≈ 1600 px), but every buffer is
      sized from `kMaxPixelsPerChannel`: SRAM pixel buffers, the three PSRAM
      frame buffers (3 × 2.6 MB), the universe pool (`kNumUniverses` = 72),
      sACN joins, the UI editors. Pick a target (e.g. 2048 px) first; shrinks a
      lot with adaptive density.

## LED bars, V2

The link and the rules are in [RIBBIT](docs/RIBBIT.md). On a V2 shield, pixfrog
sends the images and finds the cards; no board has been built.

- [ ] **The firmware of the cards** — RP2040: bar, strip and supply.
- [ ] **The answers during the show** — on PARLIO RX, eight lines at a time:
      faults, temperatures, volts and amps on the page, a card that is missing or
      replaced.
- [ ] **Service of the cards** — set a bar up and update its firmware down the line.
- [ ] *(owner)* **First V2 shield on the bench** — the pins, the polarity of
      DATA in both modes, the release of DATA before an answer, then a line of
      real cards, and a DMX512 fixture on an output.
- [ ] **Measure the line before the show** — a button: in the dark, then with
      light step by step; the resistance of each cable, the bad contacts, and the
      ceiling the output keeps during the show. A bar that asks for less lowers
      the whole line.
- [ ] *(owner)* **RGBNW LEDs on the LED cards** — `WS2815B-RGBW-V1-4000-4500K`
      (C56593654) has the footprint of the RGB LED but other pins: the symbol, the
      nets and the routing of `pcb_led_120` and `pcb_led_60` have to follow. JLCPCB has
      200 of them, one bar takes 240.

## Hardware & bench

- [ ] **Shield: pull-up on GPIO 36** — 1 kΩ … 4.7 kΩ to 3V3 at J13. GPIO 36
      carries the backlight and must read high at reset for a serial flash;
      today the resistor is fitted by hand
      ([HARDWARE](docs/HARDWARE.md#backlight)).
- [ ] **Physical DMX input** — RS-485 receive on the shield to drive the box
      without a network (hardware work).
- [ ] *(owner)* **Live, on real hardware** — written and tested on simulated
      boxes only. To see on the bench: `hw_validate` `show` and `multiboard`,
      then two rigs on one stage, for the step between them under a wave that
      goes from one to the other; an APC mini mk1 and mk2 (pads, lights, faders,
      a strobe held on a pad);
      the link page saved as a file, for the prompt the browser gives it; the
      free stack of `artnet_rx` (console `tasks`) after a session.
- [ ] *(owner)* **Effects across the stage, on real hardware** — `hw_validate`
      `scenes` and `output`: the second gives the frame time of fire, blobs and
      twinkle over eight outputs of 512 pixels, worked out LED by LED, and the
      stack they leave to `compose`. Then by eye, on a rig hung as its plan: the
      width of a head, the size of the flames and of the blobs.

## Tests & tooling

- [ ] **Spike: IDF `linux` target for integration tests** — FreeRTOS POSIX,
      real NVS on emulated flash, lwIP on host sockets; the portable components
      could run on the real IDF implementations. Unknown: `esp_http_server` has
      no linux support; cost: slower builds, no fake clock.

## Documentation & website

- [ ] *(owner)* **Renders and photos** — `pixfrog-shield.png` and
      `pixfrog-sat.png` from the current KiCad files, the satellite open, photos of
      a rig in use, `og-cover.png`.
