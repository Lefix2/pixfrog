# pixfrog

**An eight-output LED controller for shows, on an ESP32-P4.** It takes pixels from a media
server and orders from a lighting desk, plays looks of its own, and drives addressable strips
without a missed frame.

![The pixfrog rack: eight XLR outputs, a screen and a knob](docs/img/rack-full.jpg)

[**Try the interface online**](https://lefix2.github.io/pixfrog/demo/) ·
[Flash a board from the browser](https://lefix2.github.io/pixfrog/) ·
[Read the docs](#documentation)

## What it does

| | |
|---|---|
| **Outputs** | 8, each with DATA and CLOCK. WS2815, WS2812B, WS2811, SK6812, WS2814, APA102, SK9822, LPD8806. 512 LEDs each at 60 Hz, up to 1024 at 30 Hz |
| **Fixtures** | an output is a list of fixtures: bars, tubes, rings. Effects play on each, on a group, or across the whole stage |
| **Inputs** | Art-Net 4, sACN, OSC, `.fseq` sequences on microSD, FPP MultiSync, MIDI through the web page |
| **Pixels, fixtures, or both** | a media server maps the pixels while a desk dims, colours or replaces them, fixture by fixture, like conventional luminaires |
| **Looks** | 31 effects, 63 colours and palettes, 30 scenes on four layers, with crossfades. They play alone, without a computer |
| **Live** | colours and effects by group, strobes and flashes on triggers, from a phone, a computer or an APC mini, with other pixfrogs in step |
| **Settings** | on the box with a screen and a knob, on a web page, or on a USB console |
| **Safety** | what happens when the signal stops is yours to choose, and a failed update goes back by itself |

Only Art-Net listens by default. sACN, OSC, FPP and the web page are off until you turn them on,
and there is no WiFi.

## Quick start

1. **Flash** a [Waveshare ESP32-P4 Module DEV-KIT](https://docs.waveshare.com/ESP32-P4-Module-DEV-KIT/Resources-And-Documents)
   from the [browser](https://lefix2.github.io/pixfrog/) (Chrome or Edge), or
   [build it](firmware/README.md#build).
2. **Plug** Ethernet. The box takes an address from DHCP, or 169.254.x.x on a direct cable, and
   shows it.
3. **Turn on the web page**: *Box → Network → Web UI*, or `global web_enabled 1` on the
   console. Open `http://pixfrog.local`.
4. **Describe the rig** in *Outputs*: the protocol, and the fixtures along the wire. *Identify*
   shows which strip is which.
5. **Patch** with *Auto-patch*, and send Art-Net. Or make a scene and press ▶.

Strips expect 5 V signals: see [the shield, or two 74HCT245](docs/HARDWARE.md#from-33-v-to-5-v).

## Documentation

| | |
|---|---|
| [Outputs, fixtures and patch](docs/PATCH.md) | describe the rig, give it DMX addresses |
| [Show control](docs/SHOW_CONTROL.md) | effects, scenes, stage plan, Live, desk, priorities |
| [Network inputs](docs/NETWORK.md) | Art-Net, sACN, OSC, FPP |
| [Web UI, API and console](docs/API.md) | drive the box from a program |
| [Hardware](docs/HARDWARE.md) | pins, wiring, rack, satellite |
| [LED protocols](docs/PROTOCOLS.md) | timings, encoding, how many LEDs fit |
| [Architecture](docs/ARCHITECTURE.md) | how the firmware works |
| [Long runs](docs/LONG_RUNS.md) | study: 48 V and differential links |
| [RibBit](docs/RIBBIT.md) | the protocol between an output and the cards of its LED bars |

Also [online](https://lefix2.github.io/pixfrog/docs-en.html).

## The hardware

| | |
|---|---|
| ![The rack, open](docs/img/rack-open.jpg) | **Rack.** The controller, in 1U: the dev-kit under [its shield](hardware/pcb/V1/pixfrog_shield/README.md), which brings the bus to 5 V, in [a case](hardware/meca/pixfrog_rack/README.md) with eight XLR, a screen and a knob |
| ![The satellite](docs/img/satellite-box.jpg) | **Satellite.** The far end of a long cable: [a box](hardware/meca/pixfrog_satellite/README.md) that makes the signal clean again and feeds the strip on the spot, 12 V and 200 W |

**In development: the V2 LED bars**, fed with 48 V, driven over [RibBit](docs/RIBBIT.md). The
boards are drawn, none is built: [the card of a bar](hardware/pcb/V2/lilypad/led/README.md),
[its LED strips](hardware/pcb/V2/led_strip/README.md),
[the card of the supply](hardware/pcb/V2/lilypad/pwr/README.md) and
[the shield](hardware/pcb/V2/pixfrog_shield/README.md) that drives them, and whose outputs can
also be [DMX512 ports](docs/PATCH.md#a-dmx512-port). The reasons are in
[Long runs](docs/LONG_RUNS.md).

Outputs leave on XLR, in the order of DMX512: 1 ground, 2 DATA, 3 CLOCK, and 4 the supply on
XLR4.

## The repository

| Folder | |
|---|---|
| [`firmware/`](firmware/README.md) | the program of the box: sources, tests, tools. Build it from there |
| [`hardware/`](hardware/README.md) | the boards (KiCad) and the cases (Fusion 360) |
| [`docs/`](docs) | the pages above, which the site shows too |

What remains to be done is in [TODO.md](TODO.md). To contribute, start with
[AGENT.md](AGENT.md).

## License

[MIT](LICENSE), © 2026 Lefix2.
