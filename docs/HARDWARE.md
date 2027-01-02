# Hardware

The boards, the pins, the wiring, and the two products built around them.

```text
pixfrog rack                                    pixfrog satellite
 dev-kit ─ shield ─ XLR ─────── long cable ───── repeats, adds power ───── LED strip
 3.3 V     5 V                                   12 V
```

Cables that get long are a subject of their own: [LONG_RUNS](LONG_RUNS.md) studies 48 V
distribution and a differential link, [RIBBIT](RIBBIT.md) specifies that link.

## What you need

![The Waveshare ESP32-P4 Module DEV-KIT](img/board-hero.jpg)

| Part | Used for |
|---|---|
| [Waveshare ESP32-P4 Module DEV-KIT](https://docs.waveshare.com/ESP32-P4-Module-DEV-KIT/Resources-And-Documents) | processor at 360 MHz, 32 MB PSRAM, 16 MB flash, Ethernet, microSD, speaker amplifier |
| [pixfrog shield](https://github.com/Lefix2/pixfrog/tree/main/hardware/pcb/V1/pixfrog_shield), or two 74HCT245 | the 5 V the strips expect |
| NV3007 bar display, 428×142, 2.79" (ER-TFT2.79-1) | the screen |
| Adafruit seesaw rotary encoder, #4991 | the knob |
| 8 XLR connectors | the outputs |

Screen and knob are optional: everything can be set from the web page or the console.
Another ESP32-P4 board works if it has octal PSRAM and an Ethernet PHY: copy
`firmware/boards/esp32_p4_devkit.h` and change the pins.

## Pinout

![The header of the dev-kit, with its labels](img/hardware-pinout.jpg)

The 40-pin header, seen from above, numbered as on a Raspberry Pi (the Waveshare
schematic swaps the two pins of each row):

| Use | Signal | Pin | | Pin | Signal | Use |
|---|---|---:|---|---:|---|---|
| | 3V3 | 1 | | 2 | 5V | |
| knob SDA | GPIO7 | 3 | | 4 | 5V | |
| knob SCL | GPIO8 | 5 | | 6 | GND | |
| output 3 CLOCK | GPIO23 | 7 | | 8 | GPIO37 | console TX |
| | GND | 9 | | 10 | GPIO38 | console RX |
| screen DC | GPIO21 | 11 | | 12 | GPIO22 | output 3 DATA |
| screen CS | GPIO20 | 13 | | 14 | GND | |
| screen SDA | GPIO6 | 15 | | 16 | GPIO5 | output 2 CLOCK |
| | 3V3 | 17 | | 18 | GPIO4 | output 2 DATA |
| output 1 CLOCK | GPIO3 | 19 | | 20 | GND | |
| output 1 DATA | GPIO2 | 21 | | 22 | GPIO1 | status LED (optional) |
| screen SCL | GPIO0 | 23 | | 24 | GPIO36 | screen BL |
| | GND | 25 | | 26 | GPIO32 | output 6 DATA |
| output 4 DATA | GPIO24 | 27 | | 28 | GPIO25 | output 4 CLOCK |
| output 6 CLOCK | GPIO33 | 29 | | 30 | GND | |
| output 5 DATA | GPIO26 | 31 | | 32 | GPIO54 | output 8 CLOCK |
| output 7 CLOCK | GPIO48 | 33 | | 34 | GND | |
| output 8 DATA | GPIO53 | 35 | | 36 | GPIO46 | output 5 CLOCK |
| output 7 DATA | GPIO47 | 37 | | 38 | GPIO27 | screen RES |
| | GND | 39 | | 40 | GPIO45 | card supply, leave it alone |

`firmware/boards/esp32_p4_devkit.h` is where the firmware takes them from. Any free GPIO can carry
any of these signals, with these exceptions:

- **GPIO36** must be high at reset, or the board cannot be flashed over USB
  ([backlight](#backlight)).
- **GPIO45** switches the supply of the microSD card: low = powered.
- **GPIO34 and 35** select the boot mode and belong to Ethernet.
- **GPIO39 to 48** only reach 3.3 V once the firmware has set an internal regulator
  (LDO VO4) at boot. Outputs 5 and 7 and the card depend on it.

Used on the board itself:

| | GPIO |
|---|---|
| Ethernet (IP101GRI, address 1) | TXD 34, 35 · RXD 29, 30 · TX_EN 49 · CRS 28 · CLK 50 · MDC 31 · MDIO 52 · reset 51 |
| microSD, 4 bits | CLK 43 · CMD 44 · D0–D3 39, 40, 41, 42 · supply 45 |
| Audio codec (ES8311) | MCLK 13 · BCLK 12 · WS 10 · data 9, 11 · I2C 0x18 |

### Which shield

The box reads it when it starts, before it drives a pin: the two versions do not use the same
ones. The V2 has two expanders on the I2C bus, at 0x20 and 0x21, and its version strapped on the
second. Nobody there is a V1, or no shield at all. If the bus does not work, the box takes
the shield of its last start.

| | V1 | V2, drawn and not built yet |
|---|---|---|
| DATA 1 to 8 | the table above | GPIO 2, 4, 22, 23, 26, 27, 5, 3 |
| CLOCK | one per output | GPIO46 for all, on the outputs of a clocked strip |
| Screen CS, RST | GPIO20, 27 | GPIO48, 47 |
| [RibBit](RIBBIT.md) | not offered | on any output |
| [DMX512 port](PATCH.md#a-dmx512-port) | not offered | on any output |
| Speaker | once [modified](#speaker) | as delivered |

The pins are in `firmware/boards/esp32_p4_devkit.h`, the board in
[`hardware/pcb/V2/pixfrog_shield`](https://github.com/Lefix2/pixfrog/tree/main/hardware/pcb/V2/pixfrog_shield).

## Screen

| Panel | Header pin |
|---|---:|
| VCC | 17 (3V3) |
| GND | 9 |
| SCL | 23 |
| SDA | 15 |
| RES | 38 |
| DC | 11 |
| CS | 13 |
| BL | 24, with [its resistor](#backlight) |

SCL and SDA are the names the panel gives to the clock and data of SPI. They do not go to
the I2C pins of the same name, which are the knob's. On the shield, all of them are on J13.

SPI runs at 20 MHz. The panel hangs upside down in the rack, so the picture is turned
round by default; `PIXFROG_NV3007_ROT180` undoes it.

**Other panels.** An ST7789V or ILI9341 of 320×240 takes the same wires, an SSD1306 OLED
of 128×64 (0x3C or 0x3D) shares the two wires of the knob. Each is
[a build of its own](https://github.com/Lefix2/pixfrog/tree/main/firmware#build). The wrong build still
lights the panel but draws nothing sensible: look for `TFT: NV3007 428x142 ready` in the
boot log.

### Backlight

**Put 1 kΩ to 4.7 kΩ between GPIO36 and 3V3.** The panel and the dev-kit pull this pin low,
and the chip reads it at reset: without the resistor, the firmware runs but USB flashing
fails with `No serial data received`. The boot line tells: `boot:0x30f` is right,
`boot:0x30b` or `0x31b` means that the pin is low. Until it is fitted, update over the
network. The shield has it from V1.1 on.

BL is an order, not a supply: the panel switches its LEDs itself and feeds them from VCC,
about 75 mA. Full brightness is the pin held high; dimming is a 20 kHz PWM, out of reach of
ears and cameras.

| Setting | Range | |
|---|---|---|
| `tft_brightness` | 10–100 % | brightness in use |
| `tft_idle_dim` | 0–100 % | how much dimmer at rest: 0 never dims, 100 turns it off |
| `tft_dim_delay_s` | 0–3600 s | how long before that |

The first turn or click on a dimmed screen only wakes it.

## Knob

Four wires: 3V3, GND, SDA to pin 3, SCL to pin 5. The interrupt pin of the seesaw stays
free, since the box reads the knob 30 times a second. Its address is 0x36.

![The knob, and an OLED, on the I2C bus](img/peripherals-wiring.svg)

## From 3.3 V to 5 V

A strip at 5 V wants more than 3.5 V to read a 1, and the processor gives 3.3 V. A
**74HCT245** powered at 5 V bridges the gap: it reads a 1 from 2 V up. The HCT matters, an
HC does not do it. One chip carries eight lines, so two carry the box.

![A 74HCT245 with a series resistor and a clamp on each output](img/level-shifter.svg)

A strip wired directly may light up on a bench, over a short wire. Do not take it to a
show. **The ground of the strips and of the box must be the same.**

## Output connectors

Every output leaves on an XLR, with the same order everywhere:

| Pin | | NRZ strip | Clocked strip | RS-485, on the V2 boards |
|---:|---|---|---|---|
| 1 | GND | ✓ | ✓ | ✓ |
| 2 | DATA | ✓ | ✓ | D− |
| 3 | CLOCK | | ✓ | D+ |
| 4 | VCC, on XLR4 only | 12 or 24 V | 12 or 24 V | 48 V |

- **XLR3** carries the signal. The order is that of DMX512, so a DMX cable does the job.
- **XLR4** adds the supply of the strip. The two do not mate, which keeps the supply out of
  a signal line.

Pin 1 brings back the current of the strip: size the wire for it. Over a long cable that
current also lifts the ground of the strip under the signal, and that is what
[LONG_RUNS](LONG_RUNS.md) is about.

## microSD

For the sequences (`.fseq`). FAT, UTF-8 names of 63 bytes at most. The card can come and go
while the box runs.

## Speaker

The dev-kit can beep: knob, clicks, a croak at the end of the splash. As delivered, the
amplifier is enabled by the DATA line of output 8 and would follow the LEDs, so the
firmware leaves it silent. To use it:

1. remove **R52**;
2. add **10 kΩ** between the `PA_CTRL` side and 3V3.

The box finds out at boot and shows *Volume* in its settings. A pull-down on output 8 DATA,
or a shield without power, hides the change.

The I2C bus of the codec drops a bit now and then. The firmware reads back what it writes
and tries again; the boot log counts these, and `audio regs` on the console lists the
registers.

## Rack

![The rack open: supply, dev-kit under its shield, front panel](img/rack-open.jpg)

A 1U case, 200 mm deep, with the eight XLR, the screen and the knob in front.

| | |
|---|---|
| Case and assembly | [`hardware/meca/pixfrog_rack`](https://github.com/Lefix2/pixfrog/tree/main/hardware/meca/pixfrog_rack), Fusion 360 |
| Shield | [`hardware/pcb/V1/pixfrog_shield`](https://github.com/Lefix2/pixfrog/tree/main/hardware/pcb/V1/pixfrog_shield), KiCad 10 |

The shield plugs on the header of the dev-kit. It brings the 16 lines to 5 V and clamps each
one. The boards in service are V1.0, with a switch per line to choose the series resistor:
249 Ω for a short NRZ run, about 34 Ω for a long one, 33 or 18 Ω for a clock. V1.1 is drawn
and not built yet: 33 Ω everywhere, the resistor of the backlight on the board, and a
connector for the screen.

![The shield, V1.0](img/pixfrog-shield.png)

## Satellite

![The satellite in its case: signal and mains on one end, strip and mains out on the other](img/satellite-box.jpg)

The box for the far end of a cable: it takes a tired signal, makes it clean again, and
feeds the strip on the spot. **12 V, 200 W**, from the mains. The cables set that limit, not
the supply inside, which can give 300 W.

![A satellite on the floor of a stage, feeding four V1 LED bars](img/stage-satellite.jpg)

| End | Connectors |
|---|---|
| In | the signal on XLR3 or XLR4, the mains on powerCON |
| Out | the strip on XLR3 or XLR4, the mains again for the next satellite |

| | |
|---|---|
| Case and assembly | [`hardware/meca/pixfrog_satellite`](https://github.com/Lefix2/pixfrog/tree/main/hardware/meca/pixfrog_satellite), Fusion 360 |
| Board | [`hardware/pcb/V1/pixfrog_satellite`](https://github.com/Lefix2/pixfrog/tree/main/hardware/pcb/V1/pixfrog_satellite), KiCad 10 |

The board repeats the two lines of one output through a Schmitt buffer. V1.0 takes 12 V only.
V1.1, drawn and not built yet, takes 12 V or 24 V.

![The board of the satellite, V1.0](img/pixfrog-sat.png)

## LED bars

![A bar held on a truss by its mount](img/stage-hook.jpg)

An aluminium profile, 1 m long and 23 × 25.2 mm, closed by a square diffuser. A printed mount
slides in its back, locks with a lever, and takes a standard truss hook. Two bars share this
outside:

| | V1, in service | V2, drawn and not built yet |
|---|---|---|
| LEDs | two tapes side by side, 60 LED/m each | four [LED cards](https://github.com/Lefix2/pixfrog/tree/main/hardware/pcb/V2/led_strip), two rows of 60 or 120 LED/m |
| Supply | 12 V, from a satellite | 48 V, one supply per line |
| Signal | that of the strip, from the satellite | [RibBit](RIBBIT.md), to the [lilypad card](https://github.com/Lefix2/pixfrog/tree/main/hardware/pcb/V2/lilypad/led) of each bar |
| From bar to bar | a 2 mm² cable along the back carries the current | one cable for the 48 V and the pair |

The mount, the sections and the mounting steps are in
[`hardware/meca/pixfrog_led_bar`](https://github.com/Lefix2/pixfrog/tree/main/hardware/meca/pixfrog_led_bar).

## The cable of a line

The *Line calculator* of the page, under *Tools*, gives the copper for a supply, a feed cable and
fixtures one after the other, at 5, 12, 24 or 48 V. Its map shows the smallest copper for each length
and number of fixtures, with every LED at full.

![The line calculator and its map](img/web-line.png)

- At 5, 12 and 24 V the LEDs are directly on the line. At 48 V each fixture has a converter, 95 %
  efficient.
- A line holds when the supply, the current of the copper and the voltage drop, 10 % unless set
  otherwise, are all within their limits.
- Resistance of the copper: IEC 60228 class 5 at 20 °C, 2 mm² from the maker of the cable. Current:
  a flexible cable in free air. Coiled on a drum it takes less.
