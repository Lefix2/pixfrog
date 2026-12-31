# pixfrog shield

The board between the dev-kit and the strips. It plugs on the 40-pin header, brings the 16
lines of the LED bus from 3.3 V to 5 V, and keeps what happens on the cables away from the
processor. It goes into [the rack](../../../meca/pixfrog_rack/README.md).

![The shield, V1.0](../../../../docs/img/pixfrog-shield.png)

`PixFrog_Shield.kicad_pro` opens in KiCad 10. It is **V1.1, not built nor measured yet**: the
boards in service, and the picture, are V1.0.

| Block | Parts | Does |
|---|---|---|
| 5 V drive | U1, U2: 74HCT245 | U2 drives outputs 1 to 4, U1 outputs 5 to 8, DATA and CLOCK |
| At rest | RN1–RN4, 4 × 10 kΩ | keep every input low until the firmware drives it: dark strips at power-up |
| Series resistors | R9–R16, R25–R32 | 33 Ω in each output |
| Clamps | D1–D16: SD05 | 5 V to ground on each output, about 350 pF |
| Outputs | J2–J9, JST-XH 3 | 1 DATA, 2 CLOCK, 3 GND |
| Screen | J13, JST-XH 8 | 1 GND, 2 3V3, 3 SCL, 4 SDA, 5 RES, 6 DC, 7 CS, 8 BL, with R33, the 4.7 kΩ that GPIO36 needs |
| 5 V in | J10, JST-XH 2 | 1 +5V, 2 GND, on the 5 V pins of the header |
| Mounting | H1–H4 | bare 3.2 mm holes, no copper under the screws: they are at the potential of the case, which is earth |

The pins are those of
[`esp32_p4_devkit.h`](../../../../firmware/boards/esp32_p4_devkit.h). J1 is numbered like the
header seen from above: pin 1 is 3V3 at the top left, pin 2 is 5V at the top right. The
strips take their power elsewhere, but their ground has to come back with the signal.

> Do not feed the dev-kit by USB and by J10 from two supplies at once, unless you know how
> its 5 V is protected.

## With a V1.0 board

- **Add 1 kΩ to 4.7 kΩ between GPIO36 and 3V3 by hand**, on J13. Without it the board cannot
  be flashed over USB once a screen is connected
  ([why](../../../../docs/HARDWARE.md#backlight)).
- J13 is a 2 mm header, with GPIO45 on it too: it switches the microSD card, leave it alone.
- SW1 and SW2 choose the series resistor of each line: 249 Ω or about 34 Ω for DATA, 33 Ω or
  about 18 Ω for CLOCK. Close them for a long cable.
- The screws tie the ground of the board to the case.

## Copper

Two layers. The outputs run on top, in lanes that never cross, over an unbroken ground plane.
Every ground pad has its own way to that plane, since the tracks around J1 cut it there. The
5 V runs in 1 mm.

`../gen/layout_shield.py` places and routes the board from its schematic, and
`../gen/fab.py` writes the JLCPCB files: see [the generators](../gen/README.md). KiCad finds
no error, nothing unconnected, and the board true to its schematic. The parts fall on the pads
of the JLCPCB library, pin for pin. Look at the placement preview before ordering all the same.
