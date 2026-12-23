# pixfrog shield — LED bus signal conditioning

The **board** half of pixfrog_rack; the *meca* half is the
[1U enclosure](../../../meca/pixfrog_rack/README.md) it stacks into.

KiCad 10 project for the signal-adaptation shield that plugs onto the
ESP32-P4 Module DEV-KIT's 2×20 header (J1). It closes the gap identified in
the TODO ("output buffers"): the devkit drives the LED bus straight from
3.3 V GPIOs, which is marginal for 12 V strips (WS2815) over real cable runs
and leaves the SoC exposed to field wiring.

![pixfrog shield](../../../../docs/img/pixfrog-shield.png)

*(the render above is the V1.0 board; this folder holds V1.1)*

## What it does

| Block | Parts | Role |
|---|---|---|
| Level shift | U1, U2 — 2× 74HCT245 (TSSOP-20) | TTL-threshold inputs driven cleanly by 3.3 V; outputs re-drive all 16 bus lines at 5 V. **U1 serves CH5 to CH8, U2 serves CH1 to CH4**, clock and data, in the order of the connectors |
| Input pull-downs | RN1–RN4 — 4× 10 kΩ ×4 (0603 arrays) | Every input is held low until the firmware drives it: no random level on the strips while the processor boots |
| Series termination | R9–R16, R25–R32 — 16× 33 Ω | One resistor in series with each output |
| Transient clamp | D1–D16 — 16× SD05 (SOD-323) | One unidirectional 5 V TVS to GND per output, about 350 pF |
| Outputs | J2–J9 — 8× JST-XH 3 pins | Per channel: 1 = DATA, 2 = CLOCK, 3 = GND (strip power stays on the strip PSU; signal ground must travel with the data pair) |
| Display | J13 — JST-XH 8 pins | 1 GND, 2 3V3, 3 SCL (GPIO0), 4 SDA (GPIO6), 5 RES (GPIO27), 6 DC (GPIO21), 7 CS (GPIO20), 8 BL (GPIO36, with R33 = 4.7 kΩ to 3V3) |
| 5 V input | J10 — JST-XH 2 pins | 1 = +5V, 2 = GND, straight onto the 5 V pins of the devkit header. Do not feed the devkit by USB and by J10 from two supplies at once unless you know how its 5 V rail is protected |
| Decoupling | C1, C2 (100 nF) · C4, C5 (10 µF) on +5V · C3 (10 µF) on +3V3 | One 100 nF and one 10 µF beside each buffer |
| Mounting | H1–H4 — bare 3.2 mm holes | Not connected to anything, and no copper on either side under the screw heads: the screws are at the potential of the chassis, which is earth |

The channel→GPIO mapping mirrors `boards/esp32_p4_devkit.h` exactly
(CH1 DATA=GPIO2/CLK=GPIO3 … CH8 DATA=GPIO53/CLK=GPIO54): which buffer carries
which line changed in V1.1, not the GPIO of any output.

J2–J9 are internal: the loom takes each one to a panel XLR, whose pin order is
**not** the JST's ([`docs/HARDWARE.md`](../../../../docs/HARDWARE.md) §8) —
JST 1 (DATA) → XLR 2, JST 2 (CLOCK) → XLR 3, JST 3 (GND) → XLR 1. Pin 4 of an
XLR4 panel carries strip VCC and comes from the injection point, never from the
shield.

The SPI TFT display plugs on J13. GPIO36 carries the panel backlight
([`docs/HARDWARE.md`](../../../../docs/HARDWARE.md) §5.1) and is a boot strapping
pin: it must read HIGH at reset or the board cannot be flashed over serial. R33
is that pull-up; V1.0 needed it added by hand. GPIO45 is no longer brought out:
it switches the microSD supply and must carry nothing else.

J1 is numbered like the devkit header seen from above, the way a Raspberry Pi
header is: pin 1 = 3V3 top left, pin 2 = 5V top right, grounds on 6, 9, 14, 20,
25, 30, 34 and 39.

## Copper

Two layers. The 16 outputs go from the buffers to the connectors on the top
copper, in lanes that never cross; the bottom copper under them, from the
connectors down to the top pins of the buffers, is one unbroken ground plane.
Every ground pad has its way to that plane: a via at each TVS, and the ground
of each buffer (capacitors, CE, GND, pull-downs) tied together on the top
copper and taken up to a via on the plane. A ground pour on the top copper is
stitched to it. +5V runs in a 1 mm track from the devkit pins down the edge of
J1 and along the bottom edge to both buffers and to J10.

The inputs, the display lines and +3V3 are laid by the grid router of
`../gen/gridroute.py`, on both layers, along J1 and under the buffers. Those
tracks cut both pours around J1, so its ground pins do not rely on them: each
has its own track to the plane (pin 25, in the middle of the signals, goes to a
neighbouring ground pin first).

## V1.1 (2026-11) — what changed from V1.0

- DIP switches SW1, SW2 and the 249 Ω resistors removed: 33 Ω on every output.
- 16 SMAJ5.0CA (bidirectional, about 1 nF each) replaced by SD05 diodes.
- Buffers reassigned by channel instead of data / clock, so that the outputs
  need no crossing and no track on the bottom copper.
- A single ground via on the whole board in V1.0; now one at every ground pad,
  a top pour, and stitching vias.
- Mounting holes isolated. In V1.0 their pads were on the ground of the board
  and the screws tied it to the chassis, which is earth.
- +5V: 1 mm instead of 0.2 mm, 10 µF beside each buffer, input connector J10.
- J13 replaced by a JST-XH 8 for the display, with the GPIO36 pull-up.
- CH5 has its name on the silkscreen (it had none: the mounting hole is in the way).
- 10 kΩ pull-downs on the 16 inputs.
- ERC: power flags added, library symbols refreshed, the 74HCT245 drawn with the
  74HC245 symbol of the KiCad library (value and part unchanged).

Checks (kicad-cli 10.0.7, zones refilled): ERC 0 error, 6 warnings — the labels
of header pins that go nowhere on the shield (SDA, SCL, TXD, RXD, status LED,
GPIO45); DRC 0 violation, 0 unconnected, schematic parity 0. Nothing of V1.1 has
been built or measured.

## Production

The JLCPCB files are not kept in the repository. `../gen/fab.py` (kicad-cli)
writes them in `production/`, with the names the KiCad Fabrication Toolkit
gives them:

- `PixFrog_Shield.zip` — gerbers + drill
- `bom.csv` / `positions.csv` — SMT assembly with LCSC part numbers
- `netlist.ipc`, `designators.csv`

The tables come from the code of the plugin itself (`../gen/ftk.py`), so the
angles are the ones JLCPCB expects: its rotation table, plus the field
`FT Rotation Offset` of J1 (270), J10 and J13 (180), which the
table does not cover.
Checked on 2026-12-22 against the footprints of the JLCPCB library: every
polarised part and every connector falls on its pads, pin for pin (J1: same
holes, JLCPCB numbers the two rows the other way round). The placement
preview is still worth a look before ordering.

The board itself is placed and routed by `../gen/layout_shield.py` from the
netlist of the schematic (outputs, power and grounds by coordinates; a grid
router for the rest). See [`../gen/README.md`](../gen/README.md).

## Not committed

Working artifacts stay out of the repo: `.history/`, KiCad backups, the
`3d/` model sources and the STEP export (regenerate from the PCB via
File → Export → STEP), and the render source images (the render itself
lives in `docs/img/pixfrog-shield.png`).
