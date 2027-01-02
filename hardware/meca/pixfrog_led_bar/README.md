# pixfrog LED bar, the mechanics

An LED bar in an aluminium profile, and the printed mount that hangs it from a truss hook.

![The mount on the back of a bar](../../../docs/img/led-bar-mount.jpg)

A bar is **1 m long**: a Topmet LINEA20 profile, 23 × 25.2 mm, closed by a square E7 diffuser.
The profile, the diffuser and the mount are the same for the two versions, the inside is not:

- **V1, in service**: two 12 V LED tapes of 60 LED/m, side by side. A
  [satellite](../pixfrog_satellite/README.md) feeds them, and a 2 mm² cable along the back of the
  bar carries the current.
- **V2, drawn and not built yet**: four [LED cards](../../pcb/V2/led_strip/README.md), and a
  [lilypad card](../../pcb/V2/lilypad/led/README.md) under the first one, which takes the 48 V and
  [RibBit](../../../docs/RIBBIT.md). With 120 pixels, 240 LEDs, it draws 43 W.

![A V2 bar with its diffuser pulled back](../../../docs/img/led-bar-open.jpg)

## The parts

![Exploded view of a V2 bar, numbered](../../../docs/img/led-bar-exploded.jpg)

| | Part | File in `model/` |
|---|---|---|
| 1 | E7 diffuser | `diffuseur_e7.dxf`, the section |
| 2 | LED card, 249.75 mm, V2 only | in `hardware/pcb/V2` |
| 3 | Lilypad card, V2 only | in `hardware/pcb/V2` |
| 4 | LINEA20 profile | `linea20.dxf`, the section |
| 5 | **Body**, slides in the back of the profile | `corps.step` |
| 6 | **Lever**, locks the body where it is | `leviers_1_a_6.step` |
| 7 | **Hook adapter**, with its 2.5 mm rod | `adaptateur_crochet.step` |
| 8 | M10 screw, 22 mm washer and nut | `vis_m10.step`, `rondelle_m10.step`, `ecrou_m10.step` |

In bold, the printed ones. `leviers_1_a_6.step` holds six levers, from the loosest to the
tightest, marked with one to six lines: **use the one with five**.

**Printing**: PLA Tough+, or PA12 by laser sintering. 0.2 mm layers, 4 walls, 100 % infill.

## Mounting

1. Put the washer in the slot of the adapter, then the M10 screw from below.
2. Push the 2.5 mm rod, or a hex key, through the side hole: it keeps the head from turning.
3. Put the hook on the screw, tighten the nut, take the rod out.
4. Slide the body in the back of the profile, by one end, and close the lever.
5. Slide the adapter on the body, by the end away from the lever, until the tooth of the body
   catches it.

On a bar that hangs upright, the adapter is at the bottom of the body and the lever above it.

> The holding force of the lever is **computed, not tested**, and the plastic relaxes with time
> and heat. On an upright bar, add a mechanical stop under the body, and a safety bond on
> anything above people.

## The model

`model/` is the whole design: the parts as STEP, the two sections as DXF, and the assembly with
its joints and clearances in `main.asm` and the `.part` files, in partdown text. The hook
(`crochet_schema.step`) only has the right base, 7.7 mm thick: take the one you own.

The length of the profile is `longueur` in `main.asm`. The pictures are drawn by [`hardware/tools/render`](../../tools/render/README.md).
