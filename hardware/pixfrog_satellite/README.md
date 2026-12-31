# pixfrog satellite

The box for the far end of a long LED cable. Over distance the signal loses its edges and
the strip its voltage. The satellite makes the signal of one output clean again and feeds
the strip on the spot.

![The satellite in its case](../../docs/img/satellite-box.jpg)

| File | |
|---|---|
| `pixfrog_satellite.f3z` | the case and the whole assembly, Fusion 360 |
| `pixfrog_satellite.kicad_pro` | the board, KiCad 10 |
| `production/` | gerbers, parts and positions for JLCPCB |

## The case

**12 V, 200 W, from the mains.** Everything enters on one end and leaves on the other, so
satellites follow each other along a rig.

| End | Marked | Connector |
|---|---|---|
| In | SIGNAL IN | Neutrik XLR, 3 pins (NC3MD-L-1) and 4 pins (NC4MD-L-1), male |
| | POWER IN | Neutrik powerCON, blue (NAC3MPXXA) |
| Out | SIGNAL OUT | Neutrik XLR, 3 pins (NC3FD-L-1) and 4 pins (NC4FD-L-1), female |
| | POWER OUT | Neutrik powerCON, grey (NAC3MPXXB): the mains, for the next one |

Inside: the board below, an enclosed 12 V supply and a 40 × 20 mm fan. The supply
(`S-300W-12V`) can give 300 W; the lid says 200 W because the cables are the limit. The
honeycomb vents are on the lid and on one side.

The XLR carry [the pins of every pixfrog output](../../docs/HARDWARE.md#output-connectors):
1 GND, 2 DATA, 3 CLOCK, 4 VCC. The model has the parts, not the wires between them.

> Mains voltage inside. Bond the metal parts to earth, and keep the mains wiring apart
> from the 12 V side.

Open the `.f3z` with *File → Open* in Fusion 360. It is in Git LFS and a clone does not
download it:

```bash
git lfs install     # once per computer
git lfs pull --include="hardware/pixfrog_satellite/*.f3z" --exclude=""
```

## The board

![The board of the satellite](../../docs/img/pixfrog-sat.png)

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
