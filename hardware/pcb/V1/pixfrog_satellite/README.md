# pixfrog satellite, the board

Over a long cable the signal loses its edges and the strip its voltage. This board makes the
signal of one output clean again and feeds the strip on the spot. It goes into
[the case of the satellite](../../../meca/pixfrog_satellite/README.md).

![The board of the satellite, V1.0](../../../../docs/img/pixfrog-sat.png)

`pixfrog_satellite.kicad_pro` opens in KiCad 10. It is **V1.1, not built nor measured yet**:
the picture, and the board in the model of the case, are V1.0.

```text
DATA, CLOCK in (J3) ─ clamp ─ 10 kΩ to GND ─ 33 Ω ─ 74LVC2G17 at 5 V ─ 33 Ω ─ clamp ─ out (J2)

VCC in (J1), 12 V or 24 V ─┬─ LMR16006X ─ 5 V for the buffer and the fan (J5)
                           └─ strip (J2)
```

| Part | Does |
|---|---|
| U1, 74LVC2G17 | Schmitt buffer: two clean 5 V lines out of two tired ones |
| R5, R6 | 10 kΩ to ground: an unplugged input reads low |
| R1–R4 | 33 Ω in series with each line, in and out |
| D1–D4, SD05 | 5 V clamps, about 350 pF: low enough for a clocked strip |
| U2, LMR16006X | the 5 V, 0.6 A in all, from 12 V or 24 V alike |
| H1, H2 | mounting holes, tied to GND |

| Connector | Pins |
|---|---|
| J1, supply in | `GND`, `VCC`: the voltage of the strip |
| J3, signal in | `GND`, `Data1_in`, `Data2_in` = XLR 1, 2, 3 |
| J2, strip | `VCC`, `Data1_out`, `Data2_out`, `GND` = XLR 4, 2, 3, 1 |
| J5, fan | `+5V`, `GND` |

`Data1` is DATA, `Data2` is CLOCK, unused by an NRZ strip. The current of the strip goes from
J1 to J2 through a 5 mm track and comes back through the ground plane: about **6 A** without
a break, by calculation.

## With a V1.0 board

- 12 V only: its regulator, an LD1117, does not take 24 V.
- 249 Ω in each output, or about 34 Ω with J4 closed, for a long cable.
- J5 has the voltage of the strip on a 0.2 mm track, not 5 V.

`../gen/layout_satellite.py` places and routes the board from its schematic, and
`../gen/fab.py` writes the JLCPCB files: see [the generators](../gen/README.md). KiCad finds
no error, nothing unconnected, and the board true to its schematic. The parts fall on the pads
of the JLCPCB library, pin for pin. Look at the placement preview before ordering all the same.
