# LED protocols

What leaves the box on the DATA and CLOCK lines: the strips it drives, their
timings, how a frame is encoded, and how many LEDs fit in one.

How LEDs are arranged on an output is in [PATCH](PATCH.md); what comes in from the
network is in [NETWORK](NETWORK.md).

## Supported strips

| Protocol | Family | Rate | Default order | Bits per LED |
|---|---|---|---|---:|
| WS2815 | NRZ | 800 kbit/s | GRB | 24 |
| WS2812B | NRZ | 800 kbit/s | GRB | 24 |
| WS2811 | NRZ | 800 kbit/s | RGB | 24 |
| SK6812 | NRZ | 800 kbit/s | GRB, GRBW | 24 or 32 |
| WS2814 | NRZ | 800 kbit/s | RGBW | 32 |
| APA102, SK9822 | clocked | 0.5–8 MHz | BGR | 32, of which 5 bits of brightness |
| LPD8806 | clocked | 0.5–8 MHz | GRB | 24, the top bit of each byte at 1 |
| [RibBit](RIBBIT.md) | framed, [V2 shield](HARDWARE.md#which-shield) only | 4 or 8 Mbit/s | RGB, the bars know theirs | 24 |
| [DMX512](PATCH.md#a-dmx512-port) | serial, [V2 shield](HARDWARE.md#which-shield) only | 250 kbit/s | no LED: 512 channels | |

NRZ strips have one wire: the length of the pulse says 0 or 1. Clocked strips have
two, DATA and CLOCK.

**Colour order.** Any of the six orders of RGB. An RGBW strip takes twelve, with W
last or first (`led::kColorOrderNames`, the same list in every interface).

**The white LED.** What the box draws itself (effects, scenes, fixtures, signal loss,
identify) is RGB. Each [fixture](PATCH.md#fixtures) says what its W does with it:

| `white` | W shows | R, G, B |
|---|---|---|
| `substitute` (default) | the part the three share, min(R, G, B) | without that part: the same colour, in a true white |
| `add` | the same part | unchanged: brighter, pastels whiten |
| `off` | nothing | unchanged |

The White channel of a fixture adds to it. Pixel data from the network is never
converted: a desk that maps the pixels of an RGBW strip sends W itself. On a RibBit line the
same setting is [kept by each bar](RIBBIT.md#on-a-pixfrog).

## Timings

![NRZ encoding: a 0 and a 1 differ by the high time inside a fixed bit period, and TRESET latches the frame](img/nrz-encoding.png)

The bus is sampled at **16 MHz**, one sample every 62.5 ns, the same for every output
and every protocol. A bit is a whole number of samples:

| Protocol | T0H | T1H | Bit | Samples 0 / 1 / bit | Worst error | Reset |
|---|---:|---:|---:|---|---:|---:|
| WS2815, WS2814 | 300 ns | 950 ns | 1250 ns | 5 / 15 / 20 | 13 ns | 280 µs |
| WS2812B, WS2811 | 350 ns | 700 ns | 1250 ns | 6 / 11 / 20 | 25 ns | 50 µs |
| SK6812 | 300 ns | 600 ns | 1200 ns | 5 / 10 / 19 | 13 ns | 80 µs |

Datasheets allow about ±150 ns. The values aim at the middle of that window, so that
strips of different batches agree. Check any change on a scope.

A clocked strip gets one clock cycle every *n* samples, *n* even: 8 MHz for 2, 4 MHz
for 4 (the default), 1 MHz for 16.

![Bus clock tree and the formulas for the sample, bit and clock periods](img/clock-tree.svg)

```text
T_sample = 1 / 16 MHz
T_bit    = samples_per_bit × T_sample
f_clock  = 16 MHz / samples_per_clock
```

16 MHz is a compromise: fine enough for the 300 ns of a WS2815, fast enough for a
useful APA102, and light on the PSRAM. It is fixed at boot, so a change of protocol
never disturbs the other outputs.

## Encoding

A frame is a stream of 16-bit samples. Each bit of a sample is the state of one GPIO:

```text
sample = CH8_CLOCK<<15 | CH8_DATA<<14 | … | CH1_CLOCK<<1 | CH1_DATA
```

**NRZ.** For a WS2815, a `1` is 15 samples high then 5 low, a `0` is 5 high then 15
low. CLOCK stays at 0. After the last LED, DATA stays low for the reset time (4480
samples for 280 µs), and the strip latches.

**Clocked.**

![Clocked encoding: DATA is read on the rising edge of CLOCK, MSB first](img/clocked-encoding.png)

At 4 MHz, a bit is two samples with CLOCK low and DATA set, then two with CLOCK high.
An APA102 frame:

```text
start   00 00 00 00
LED     E0|brightness  B  G  R
end     FF … one clock cycle for every two LEDs
```

**RibBit.** One pair, no clock: bytes of 8N1, two samples per bit at 8 Mbit/s, four at
4. The image holds a slice for each card of the line, in order. [RIBBIT](RIBBIT.md) has the
frame; what fits below counts twelve cards.

**DMX512.** A packet is 23 ms long, more than a frame: these outputs leave the bus of the
LEDs for one of their own, the LCD peripheral at 250 kHz, one sample per bit. BREAK of 176 µs,
mark of 44 µs, start code 0, 512 channels in 8N2: 41 packets a second, whatever the frame rate.

On a V2 shield the eight outputs share one CLOCK: all the clocked strips run at the rate of the
slowest.

**From the buffer to the wire.** The whole frame is written to PSRAM, then the DMA
streams it without the CPU. The default backend, PARLIO TX, loops on the mounted
buffer and takes the next one at a frame boundary: the strips are refreshed without a
gap even while the next frame is being encoded. How the buffers turn is in
[ARCHITECTURE](ARCHITECTURE.md#the-life-of-a-frame).

## How many LEDs

The eight outputs leave in parallel: a frame lasts as long as its longest output, not
as their sum.

```text
NRZ      LEDs × bits × samples_per_bit / 16 MHz + reset
clocked  (start + LEDs × bytes + end) × 8 × samples_per_clock / 16 MHz
```

That duration has to fit in the frame, less 1 ms kept for the encoder. The most LEDs
an output drives, as the firmware computes it (`dmx::logic::max_pixels_for`):

| Protocol | 20 Hz | 30 Hz | 40 Hz | 50 Hz | 60 Hz | 120 Hz |
|---|---:|---:|---:|---:|---:|---:|
| WS2815 | 1024 | 1024 | 790 | 624 | **512** | 235 |
| WS2812B, WS2811 | 1024 | 1024 | 798 | 631 | **520** | 242 |
| WS2814 (RGBW) | 1024 | 801 | 593 | 468 | **384** | 176 |
| SK6812 (RGBW) | 1024 | 848 | 629 | 497 | **410** | 190 |
| APA102, SK9822 at 4 MHz | 1024 | 1024 | 1024 | 1024 | 1024 | 901 |
| LPD8806 at 4 MHz | 1024 | 1024 | 1024 | 1024 | 1024 | 1024 |
| RibBit at 8 Mbit/s | 1024 | 1024 | 1024 | 1024 | 1024 | 1024 |
| RibBit at 4 Mbit/s | 1024 | 1024 | 1024 | 1024 | 1024 | 951 |

1024 is the ceiling of the buffers. The frame rate is any whole number from 20 to
120 Hz, one for the whole box. The count is of physical LEDs, dead ones included.

For example, eight outputs of 600 WS2815 take 18.3 ms. They run at 30 Hz. At 60 Hz the
box drives the first 512 of each and says so.

**Too many LEDs is not an error.** The fixtures of an output stay as they were set;
the box drives what fits and flags the output (`!` on HOME, a warning on the web page,
a line in the log). Lower the frame rate and the rest lights up. In the code,
`dmx::effective_channel()` is the output as driven, and everything that draws or
encodes goes through it.

## Checking

| What | Where |
|---|---|
| Samples of every protocol, frame structure, sizes at 1 and 1024 LEDs, encoding speed | `firmware/components/led_protocols/test` |
| What reaches the wire, decoded back to bytes | `firmware/tests/harness`, on simulated output drivers |
| The real wire, with a logic analyser | `firmware/tools/hw_validate/nrz_decode.py` |
| The 16 GPIOs, one by one | console `cal 0` (1 kHz on all), `cal 1` (one at a time) |
