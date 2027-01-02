# Architecture

How the firmware is built, and the rules that keep it steady. Read it before you change
the frame pipeline, the memory or the locks; a change of design changes this page first.

## The idea

The network is bursty, LEDs are not. Everything here serves one rule: **what comes in
never disturbs what goes out.**

![System overview: inputs, universe pool, frame pipeline, output bus, strips](img/architecture-overview.svg)

- Inputs write in a pool of universes, in their own time.
- Once per frame, one core draws the next frame while the other encodes the current one.
- The DMA sends a whole frame from PSRAM without the CPU, and repeats it until the next
  is ready. A late frame is a repeated one, never a broken one.
- Stages hand over whole buffers by swapping pointers. Nothing on that path allocates.

## The life of a frame

A frame lasts from 8.3 ms (120 Hz) to 50 ms (20 Hz), 16.7 ms by default.

![A frame through the two cores and the DMA](img/frame-pipeline.svg)

**`compose_task`, core 0, draws frame N+1:**

1. swaps the universe banks, if something came in;
2. reads the control universe of the desk, and takes a copy of what plays (the *board*);
3. fills the pixels of each output from the first source that applies:

   | | Source | |
   |---|---|---|
   | 1 | Identify | white blinking, to find a strip |
   | 2 | Ruler | the strip while its layout is edited on the box |
   | 3 | Scene, look or pixels | in the order of the [priorities](SHOW_CONTROL.md#who-wins-first) |
   | 4 | Signal loss | hold, dark, a colour or a scene, when nothing has come for a while |

   then crossfades if the source changed, and applies blackout, strobe and masters;
4. publishes every output at once when the encoder has released the previous buffers.

**`render_task`, core 1, sends frame N:** encodes the published pixels (order, gamma, and the
settings of each fixture: direction, grouping, brightness, white balance), then mounts the
buffer on the DMA loop. The frame is made in blocks of 1920 samples in the internal RAM, all
the outputs together; a DMA carries each to the PSRAM while the next is being made.

The two overlap, so a frame costs the longer of the two, not their sum. From the wire to
the light: two frames as a rule, 33 ms at 60 Hz. A packet that arrives during a frame goes
in the next one, never half in this one.

**What it costs**, with 32 fixtures per output and a phaser on each, in ms of drawing
(core 0) and encoding (core 1):

| | Plain | Fire | 256 fixtures crossfading |
|---|---:|---:|---:|
| 8 × 512 LEDs at 60 Hz | 4.1 / 6 | 8.4 / 6 | 14.0 / 6 |
| 8 × 1024 LEDs at 30 Hz | 6.5 / 12 | 14.6 / 12 | 23.9 / 12 |

Each [layer](SHOW_CONTROL.md#layers) in use is drawn too. Four layers of fire, blobs, waves and
twinkle across the stage, with a trigger over them, take 13 ms for 3000 LEDs, at 60 Hz, and
20 ms for 4096, which brings the rate down to 50.

Eight RibBit lines, 4000 LEDs in all, take 9 ms to encode at 4 Mbit/s.

When drawing takes longer than the frame, the rate drops, and the interfaces still get
their share of core 0. `stats` on the console and *Maintenance* on the page show the
times of a real rig.

## Tasks

![The tasks on the two cores, with their priorities](img/task-topology.svg)

| Task | Core | Priority | Stack | Wakes on | Does |
|---|:---:|:---:|---:|---|---|
| `render` | 1 | 20 | 4.5 kB | a composed frame | encodes, hands over to the DMA |
| lwIP, Ethernet | 0 | 18–19 | IDF | the network | |
| `artnet_rx` | 0 | 10 | 5 kB | a packet | Art-Net |
| `sacn_rx`, `osc_rx` | 0 | 10 | 4, 5 kB | a packet | opt-in |
| `compose` | 0 | 9 | 5 kB | the frame clock, or a sync | draws the next frame |
| `fpp_sync` | 0 | 9 | 4 kB | a packet | opt-in |
| `fseq_play` | 0 | 5 | 8 kB | the clock of the file | reads a sequence, fills the pool |
| `httpd` | any | 5 | 8 kB | a request | opt-in: page, API, updates |
| `ui` | 0 | 4 | 4 kB | 33 ms | knob, screen, settings to flash |
| `web_push`, `web_hub` | any | 3, 2 | 4 kB | 40 ms, 1 s | opt-in: WebSocket, other boxes |
| `sd_mon` | any | 2 | 4 kB | 1 s | card in, card out |
| `audio` | any | 6 | 3 kB | a sound | boards with a speaker |

`compose` runs just under the receivers, so that drawing never holds up a burst of
universes.

`tasks` on the console gives the least each stack has ever had free. Under every input at once
none goes below 1 kB, but for those of IDF. `compose` is the deepest: a record of an output is
0.4 kB, and what needs the whole stage is worked out before anything is drawn
(`lay_stage()`).

## Handing over

**No lock between the network and the light, but one.** Universes live in two banks. The
receivers write in the back one, `compose` swaps them once per frame. `g_uni_swap_mux`
keeps a swap from falling in the middle of a write: a holder keeps it for one universe,
a few microseconds, and priority inheritance keeps it moving.

- A universe that did not change keeps its value: a slot written before the last swap is
  copied to the other bank first (`level_back_bank`), or two senders of different rates
  would flicker between their last two frames.
- Once a sync has been seen, the swap waits for the next one.

**Pixels** have two buffers per output: `compose` publishes all the outputs in one go, and
the encoder reads buffers that no longer move.

**The frame buffers** are three: two mounted on the DMA loop, one being encoded. The loop
gives no end-of-frame interrupt, so a buffer is known free one frame after its swap.

**The settings** are written by several tasks (page, box, console, Art-Net). Every
`config::set_*` takes the config lock; read, change and write under one
`config::ScopedLock`. The frame pipeline never takes it: it reads scenes, effects and
palettes through a sequence counter, `config::copy_scene_look()`, and tries again if a
write went by.

**The board** (`board_logic.h`) holds what each group is asked on each layer, by a scene and
by hand, and the triggers that are down. Any task changes it under `g_play_mux`. `compose` copies it once per
frame, so a frame shows a change whole or not at all. From that copy `picture_logic.h` works
out the looks and which fixture shows which; each is drawn once, then laid over those of the
layers below.

Lock order: config, then `g_play_mux`.

**The stage** (`across_logic.h`) says where each LED hangs. `compose` lays it out again
after a change of the plan or of an output. Boxes that share a stage exchange nothing
while they draw: each works out the whole look from the same clock and the same outline,
and lights its own part.

## Memory

**PSRAM (32 MB)** holds what is large:

| | |
|---|---:|
| Frame buffers, 3, at the largest frame (1024 RGBW LEDs) | 7.9 MB |
| Pixels, 8 outputs × 2 buffers | 64 kB |
| Universes, 72 × 2 banks | 72 kB |
| The stage, and the lines drawn across it | 180 kB |
| The table of the universes, the log, what the page reads once in a while (`EXT_RAM_BSS_ATTR`) | 80 kB |

The frame buffers are allocated at boot and never resized. What changes with the length
of a frame is the DMA unit, which is made again: IDF closes its loop on the last
descriptor *allocated*, so a list longer than the frame would end in silence, with every
counter still green.

**Internal RAM** is short, and the DMA descriptors and the Ethernet ring must live there.
`heap_free`, `dma_free` and `dma_largest` in `status` tell how much is left: 150 kB, of which
110 for the DMA, when a box runs. The ring has 30 buffers
of 640 bytes, one packet each, to swallow the burst of a desk.

**Flash (NVS, 24 kB)** holds the settings, one record per subject, about 14.5 kB when
every list is full:

| | |
|---|---:|
| Outputs, with their fixtures and dead LEDs | 8 × 184 B |
| Box | 172 B |
| Effects, palettes | 1.5 kB, 1.0 kB |
| Scenes, and how they cross the stage | 1.6 kB, 1.1 kB |
| Groups, stage plan | 2.4 kB, 2.0 kB |
| Playlist | 1.1 kB |
| Control universe, DMX profiles, MIDI map | 1.3 kB |

A record carries the version of its layout. An older one is converted when it is read; one
written by a newer firmware is left alone.

## Components

| Component | Does |
|---|---|
| `led_protocols` | encoders, timings, gamma. Pure C++ |
| `led_output` | the 16-bit bus: PARLIO TX, or LCD_CAM for debugging; the DMX512 ports of a V2, on the LCD peripheral |
| `shield` | which shield is there; on a V2, the mode of each output and the jobs on a RibBit line: the search for its cards, the setting of a bar |
| `dmx_manager` | universes, merge, patch, scenes, effects, live controls, levels |
| `config_store` | the settings: RAM copy, flash, conversion, password |
| `artnet`, `sacn`, `osc`, `fpp_sync` | the receivers: a parser in pure C++, and a task |
| `net` | the address of the box |
| `fseq_player` | sequences of the microSD card |
| `web_config` | the page, the API, updates, the other boxes |
| `control_console` | the console on the USB port |
| `ui` | screen, knob, menu, splash |
| `audio` | the speaker, where there is one |
| `boards` | the pins |
| `main` | the boot, and the two tasks of the pipeline |

**They meet in `main`.** `led_output` knows nothing of the network, `artnet` nothing of the
bus, `net` nothing of the screen. `main.cpp` registers what one needs of the other, so
there is no cycle. Logic that can be tested without a board lives in headers without IDF
(`*_logic.h`).

## Safety nets

- **Updates** go to the other of two slots. A new firmware confirms itself after 30 s of
  rendering; if it crashes or hangs before, the next start goes back to the previous one,
  and the page says so.
- **The watchdog** covers `compose` and `render`: a box that stops drawing restarts.
- **A frame that is late** counts in `dma_underruns` and the next one goes on.
- **A closed box by default:** Art-Net is the only thing that listens until you say
  otherwise ([NETWORK](NETWORK.md)). There is no WiFi.

## Why this way

| Choice | Because |
|---|---|
| ESP-IDF 5.5, no framework above it | the ESP32-P4 and the PARLIO loop need its drivers |
| One sample clock for every output | mixed strips on one bus, and a change of protocol that disturbs nothing |
| Whole frames in PSRAM | no interrupt to refill in time, so no deadline inside a frame |
| Drawing and encoding on two cores | heavy looks at 60 Hz on 4096 LEDs |
| No exceptions, no RTTI, nothing allocated after boot on the frame path | a frame never waits for memory |
| Bits set and cleared across cores in 32-bit words only | on the ESP32-P4, a read-modify-write of 8 or 16 bits can clobber its neighbour (`firmware/tools/lint_atomics.py` checks) |
