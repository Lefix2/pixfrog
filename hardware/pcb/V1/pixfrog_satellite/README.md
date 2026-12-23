# pixfrog satellite — LED signal repeater + power injection

The **board** half of pixfrog_satellite; its mechanical design (enclosure) is
**WIP** — the board mounts bare for now, H1/H2 tying its GND to the chassis or
heatsink that carries it.

KiCad 10 project for the remote node that sits at the **far end of a long LED
cable run**. The controller (or `pixfrog_shield`) sends one channel's two signal
lines down the cable; over distance the edges degrade and the strip voltage
sags. The satellite **re-squares the signal** with a Schmitt-trigger buffer and
**injects local strip power**, so the LEDs see clean data and full voltage
regardless of run length.

![pixfrog satellite](../../../../docs/img/pixfrog-sat.png)

*(the render above is the V1.0 board; this folder holds V1.1)*

It repeats **one pixfrog channel** = its two bus lines (`Data1`, `Data2`). What
they carry follows the protocol set on the controller:

- **WS281x (NRZ)** — `Data1` = DATA (`Data2` unused),
- **clocked (APA102 / SK9822 / LPD8806)** — `Data1` = DATA, `Data2` = CLOCK,
- **DMX512** (DMX node firmware) — `Data1`/`Data2` = the differential pair.

One board for **12 V** (WS2815-class) and **24 V** strips: the 5 V of the logic
comes from a buck regulator that accepts 4 V to 60 V.

## What it does

| Block | Parts | Role |
|---|---|---|
| Signal repeater | U1 — 74LVC2G17 (SC-74-6) | Dual non-inverting **Schmitt-trigger** buffer, powered at +5 V. Re-squares both lines (`Data1`, `Data2`) so the strip is driven by fresh 5 V-logic edges, not the degraded cable signal |
| Input | R1, R2 (33 Ω) · R5, R6 (10 kΩ) · D1, D2 (SD05) | 33 Ω in series into each buffer input, 10 kΩ to ground so that an unplugged input reads low, one unidirectional 5 V TVS per line |
| Output | R3, R4 (33 Ω) · D3, D4 (SD05) | 33 Ω in series on each output, one unidirectional 5 V TVS per line |
| Local 5 V | U2 — LMR16006X (SOT-23-6, 60 V, 0.6 A) · L1 22 µH · D5 Schottky 60 V · C3 10 µF 50 V (in) · C2 22 µF (out) · R7/R8 56 k/10 k | Buck regulator from `VCC` (12 V or 24 V). Feeds the buffer and the fan output |
| Fan | J5 — JST-XH 2 | +5 V and GND for a 5 V fan. The regulator gives 0.6 A in all |
| Power pass-through | J1 in → J2 | The strip supply (`VCC`) enters on J1 and is passed straight to the strip output (J2), GND common throughout |
| Mounting | H1, H2 — GND pads | Tie the board GND to the chassis/heatsink |

The TVS diodes are SD05 (SOD-323, 350 W 8/20 µs, about 350 pF): low enough in
capacitance behind 33 Ω for clocked strips, and unidirectional, so a negative
spike is stopped near −1 V.

## Connectors

| Ref | Type | Pins | Use |
|---|---|---|---|
| J1 | 2-pin screw (Phoenix MKDS 5.08) | `GND`, `VCC` | Strip power **in** (12 V or 24 V) |
| J3 | 3-pin screw | `GND`, `Data1_in`, `Data2_in` | Signal **in** from the controller / shield channel |
| J2 | 4-pin screw | `VCC`, `Data1_out`, `Data2_out`, `GND` | **Out** to the LED strip — regenerated data + injected power |
| J5 | 2-pin JST-XH | `+5V`, `GND` | 5 V fan |

Screw terminals, not panel connectors — the XLR lives at the cable end. The
incoming cable follows the project-wide pin order
([`docs/HARDWARE.md`](../../../../docs/HARDWARE.md) §8): **1 = GND, 2 = DATA,
3 = CLOCK, 4 = VCC**, so XLR pins 1/2/3 land on J3's `GND` /
`Data1_in` / `Data2_in`. An XLR4 run brings strip power on pin 4 to J1 `VCC`;
with an XLR3 run the strip supply is local and J1 is fed from the node's own
PSU.

## Signal + power flow (per line)

```
Data_in (J3) ─[TVS]─[10k]─ 33Ω ─► 74LVC2G17 (@ +5V) ─► 33Ω ─[TVS]─ Data_out (J2)

VCC (J1, 12/24V) ─┬─► LMR16006 buck ─► +5V (buffer, fan J5)
                  └─► J2 (strip)
```

## Current

The strip current goes from J1 to J2 through a 5 mm track on the top copper
and comes back through the ground plane of the bottom copper, which carries
nothing else. With 35 µm copper that is about **6 A continuous**: the limit is
the track and the four 1.5 mm spokes that tie each ground terminal to the plane.

## V1.1 (2026-11) — what changed from V1.0

- The LD1117S50 only accepted 15 V: the 24 V build was not possible. Replaced by
  the LMR16006X buck.
- J5 was fed by the strip supply through a 0.2 mm track; it is now the fan
  output, on the 5 V of the regulator.
- The 249 Ω resistors and the J4 jumper header are gone: 33 Ω in series on each
  output.
- The four SMAJ5.0CA (bidirectional, about 1 nF) are replaced by SD05 diodes.
- 10 kΩ pull-downs on the two inputs.
- The track that fed J5 cut the ground plane between J2 and J1: the bottom
  copper now carries ground only.
- Every part has its LCSC code (field `LCSC PN`).

Checks: ERC 0 error (two warnings left on the symbol of U1, whose units B and C
are empty), DRC 0 error, 0 unconnected, schematic parity 0. Nothing has been
built or measured.

## Production

The JLCPCB files are not kept in the repository. `../gen/fab.py` (kicad-cli)
writes them in `production/`, with the names the KiCad Fabrication Toolkit
gives them:

- `pixfrog_satellite.zip` — gerbers + drill
- `bom.csv` / `positions.csv` — SMT assembly with LCSC part numbers
- `netlist.ipc`, `designators.csv`

The tables come from the code of the plugin itself (`../gen/ftk.py`), so the
angles are the ones JLCPCB expects: its rotation table, plus the field
`FT Rotation Offset` of U1 (90) and J5 (180), which the table
does not cover or turns wrong.
Checked on 2026-12-22 against the footprints of the JLCPCB library: every
polarised part and every connector falls on its pads, pin for pin. The placement
preview is still worth a look before ordering.

The board itself is placed and routed by `../gen/layout_satellite.py` from the
netlist of the schematic. See [`../gen/README.md`](../gen/README.md).

## Not committed

Working artifacts stay out of the repo: `.history/`, KiCad backups, the
`3d/` model sources and the STEP export (regenerate from the PCB via
File → Export → STEP), and the render source images (the render itself
lives in `docs/img/pixfrog-sat.png`).
