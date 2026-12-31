# The hardware

| | Boards, KiCad 10 | Case, Fusion 360 |
|---|---|---|
| **Rack**, the controller | [shield](pcb/V1/pixfrog_shield/README.md) | [1U rack](meca/pixfrog_rack/README.md) |
| **Satellite**, the far end of a long cable | [satellite](pcb/V1/pixfrog_satellite/README.md) | [box](meca/pixfrog_satellite/README.md) |
| **LED bars** on 48 V and RS-485, in development | [card of a bar](pcb/V2/lilypad/led/README.md), [card of the supply](pcb/V2/lilypad/pwr/README.md), [LED strips](pcb/V2/led_strip/README.md), [shield V2](pcb/V2/pixfrog_shield/README.md) | |

The V1 boards in service are V1.0. The files here are V1.1, and like the V2 boards they are
drawn and not built yet.

- **Wiring, connectors, pins**: [HARDWARE](../docs/HARDWARE.md). The reasons behind the V2:
  [LONG_RUNS](../docs/LONG_RUNS.md), whose figures come from `tools/power_budget.py`.
- **Production files** are not kept: the scripts of each board write them again.
- **The `.f3z` archives** are in Git LFS and a clone does not download them:
  `git lfs pull --include="*.f3z" --exclude=""`.
