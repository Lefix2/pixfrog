# pixfrog satellite, the case

The box for the far end of a long LED cable, around
[its board](../../pcb/V1/pixfrog_satellite/README.md). `pixfrog_satellite.f3z` is the case
and the whole assembly, for Fusion 360.

![The satellite in its case](../../../docs/img/satellite-box.jpg)

**12 V, 200 W, from the mains.** Everything enters on one end and leaves on the other, so
satellites follow each other along a rig.

| End | Marked | Connector |
|---|---|---|
| In | SIGNAL IN | Neutrik XLR, 3 pins (NC3MD-L-1) and 4 pins (NC4MD-L-1), male |
| | POWER IN | Neutrik powerCON, blue (NAC3MPXXA) |
| Out | SIGNAL OUT | Neutrik XLR, 3 pins (NC3FD-L-1) and 4 pins (NC4FD-L-1), female |
| | POWER OUT | Neutrik powerCON, grey (NAC3MPXXB): the mains, for the next one |

Inside: the board, an enclosed 12 V supply and a 40 × 20 mm fan. The supply
(`S-300W-12V`) can give 300 W; the lid says 200 W because the cables are the limit. The
honeycomb vents are on the lid and on one side.

The XLR carry [the pins of every pixfrog output](../../../docs/HARDWARE.md#output-connectors):
1 GND, 2 DATA, 3 CLOCK, 4 VCC. The model has the parts, not the wires between them.

> Mains voltage inside. Bond the metal parts to earth, and keep the mains wiring apart
> from the 12 V side.

Open the `.f3z` with *File → Open* in Fusion 360. It is in Git LFS and a clone does not
download it:

```bash
git lfs install     # once per computer
git lfs pull --include="hardware/meca/pixfrog_satellite/*.f3z" --exclude=""
```
