# pixfrog shield

The board between the dev-kit and the strips. It plugs on the 40-pin header, brings the 16
lines of the LED bus from 3.3 V to 5 V, and keeps what happens on the cables away from the
processor.

![The shield](../../docs/img/pixfrog-shield.png)

`PixFrog_Shield.kicad_pro` opens in KiCad 10. `production/` has what JLCPCB asks for:
gerbers, parts and positions, made by the Fabrication Toolkit.

| Block | Parts | Does |
|---|---|---|
| 5 V drive | U1, U2: 74HCT245 | 8 DATA lines on one, 8 CLOCK lines on the other |
| Series resistor, DATA | R1–R16, SW1 | 249 Ω; the switch of the line closed, about 34 Ω for a long cable |
| Series resistor, CLOCK | R17–R32, SW2 | 33 Ω; closed, about 18 Ω |
| Clamps | D1–D16 | a 5 V clamp per line, which dies before the processor does |
| Outputs | J2–J9, JST-XH | 1 DATA, 2 CLOCK, 3 GND |
| Screen and spare pins | J13, 2 mm | 3V3, GPIO 0, 6, 20, 21, 27, 36, 45, GND |

The pins are those of
[`boards/esp32_p4_devkit.h`](../../boards/esp32_p4_devkit.h). The strips take their power
elsewhere, but their ground has to come back with the signal.

**To add by hand: 1 kΩ to 4.7 kΩ between GPIO36 and 3V3**, on J13. Without it the board
cannot be flashed over USB once a screen is connected
([why](../../docs/HARDWARE.md#backlight)).

GPIO45 is on J13 too, but it switches the microSD card: leave it alone.
