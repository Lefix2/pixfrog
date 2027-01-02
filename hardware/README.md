# The hardware

![The rig on a stage: the rack in front, the satellites on the floor, sixteen V1 bars of 1 m on a truss](../docs/img/stage.jpg)

| | Boards, KiCad 10 | Mechanics |
|---|---|---|
| **Rack**, the controller | [shield](pcb/V1/pixfrog_shield/README.md) | [1U rack](meca/pixfrog_rack/README.md) |
| **Satellite**, the far end of a long cable | [satellite](pcb/V1/pixfrog_satellite/README.md) | [box](meca/pixfrog_satellite/README.md) |
| **LED bars**, 1 m | V1: 12 V tape on a satellite, no board of their own. V2, in development, 48 V and [RibBit](../docs/RIBBIT.md): [card of a bar](pcb/V2/lilypad/led/README.md), [card of the supply](pcb/V2/lilypad/pwr/README.md), [LED strips](pcb/V2/led_strip/README.md), [shield V2](pcb/V2/pixfrog_shield/README.md) | [bar and its truss mount](meca/pixfrog_led_bar/README.md) |

The V1 boards in service are V1.0. The files here are V1.1, and like the V2 boards they are
drawn and not built yet.

- **Wiring, connectors, pins**: [HARDWARE](../docs/HARDWARE.md). The reasons behind the V2:
  [LONG_RUNS](../docs/LONG_RUNS.md), whose figures come from `tools/power_budget.py`.
- **Production files** are not kept: the scripts of each board write them again.
- **The pictures** of the rig and of the bars come from [`tools/render`](tools/render/README.md).
- **The `.f3z` archives** are in Git LFS and a clone does not download them:
  `git lfs pull --include="*.f3z" --exclude=""`.
