# pixfrog satellite, the board

Over a long cable the signal loses its edges and the strip its voltage. This board makes the
signal of one output clean again and feeds the strip on the spot. It goes into
[the case of the satellite](../../../meca/pixfrog_satellite/README.md), and opens in KiCad 10
(`pixfrog_satellite.kicad_pro`).

![The board of the satellite](../../../../docs/img/pixfrog-sat.png)

```text
DATA, CLOCK in (J3) ─ clamp ─ 33 Ω ─ 74LVC2G17 at 5 V ─ 249 Ω ─ clamp ─ out (J2)
                                                         └ J4 closed: 39 Ω across, ≈ 34 Ω

VCC in (J1) ─┬─ LD1117S50 ─ 5 V for the buffer
             └─ strip (J2), next node (J5)
```

| Part | Does |
|---|---|
| U1, 74LVC2G17 | Schmitt buffer: two clean 5 V lines out of two tired ones |
| R1, R2 · D1–D4 | 33 Ω in each input, a 5 V clamp on every line |
| R5, R6 · R3, R4 with J4 | 249 Ω in each output, or about 34 Ω with J4 closed, for a long line |
| U2, LD1117S50 | 5 V out of the strip supply |
| H1, H2 | mounting holes, tied to GND |

| Connector | Pins |
|---|---|
| J1, supply in | `VCC`, `GND` |
| J3, signal in | `GND`, `Data1_in`, `Data2_in` = XLR 1, 2, 3 |
| J2, strip | `VCC`, `Data1_out`, `Data2_out`, `GND` = XLR 4, 2, 3, 1 |
| J5, next node | `VCC`, `GND` |
| J4, series resistor | 1-2 and 3-4, one line each; open = 249 Ω |

`Data1` is DATA, `Data2` is CLOCK, unused by an NRZ strip. The board is built for 12 V or
for 24 V, that of the strip.
