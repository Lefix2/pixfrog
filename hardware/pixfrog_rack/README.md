# pixfrog rack — 1U enclosure

Fusion 360 design for the 1U rack that houses the controller: the
ESP32-P4 Module DEV-KIT plus the [signal shield](../pixfrog_shield/README.md),
the front-panel UI, and the mains-to-5 V supply.

![pixfrog rack, open](../../docs/img/rack-open.jpg)

`pixfrog_rack.f3z` is a Fusion archive (`.f3z`) — the assembly and every linked
component in one file. Open it with **File → Open** in Fusion 360; it unpacks
into a project. Exported at design version 40.

## What's in the assembly

| Component | Role |
|---|---|
| `rack_1U_200_pixfrog` | The 1U chassis itself, 200 mm deep |
| `assembly` | Top-level assembly holding everything below |
| `ESP32-P4-Module-DEV-KIT_20250427` | Waveshare devkit, as the manufacturer's model |
| `shield_v1` | The LED bus shield that plugs onto the devkit's J1 |
| `UI_holder` | Front-panel bracket for the display and encoder |
| `écran_tft_2.79` | NV3007 2.79" bar panel (428×142) |
| `adafruit_seesaw` | Rotary encoder breakout |
| `knob` | Encoder knob |
| `XLR Connector PCB Mount 3 pole Female, NC3FD-V` | Neutrik XLR, DMX-style output |
| `powerplug` | Mains inlet |
| `S-15-5 power` | 5 V / 15 W enclosed PSU |
| `captive_CFBSOAM3-6`, `captive_CFBSOAM3-10` | Captive panel screws, M3 |

## Front-panel outputs

The eight channels reach the front panel on XLR connectors, wired from the
shield's JST-XH outputs. The pin order is the project-wide convention
([`docs/HARDWARE.md`](../../docs/HARDWARE.md) §8):

| Pin | Signal | Carries |
|----:|--------|---------|
| 1 | GND | signal + power return |
| 2 | DATA+ | DATA (NRZ and clocked strips); DATA+ under the DMX node firmware |
| 3 | DATA− | CLOCK (clocked strips), unused on WS281x; DATA− under the DMX node firmware |
| 4 | VCC | strip supply — XLR4 shells only |

Pins 1-3 match the DMX512 standard pinout, so a plain 3-pin DMX cable carries a
pixfrog channel, and the DMX node firmware drives a fixture directly. The XLR4 shell
adds strip power on pin 4; it cannot mate with a 3-pin one, which is what keeps
powered runs and signal-only runs apart.

The pin assignments the UI and shield depend on are in
[`boards/esp32_p4_devkit.h`](../../boards/esp32_p4_devkit.h) — the single source
of truth. Panel geometry for the display is in
[`docs/HARDWARE.md`](../../docs/HARDWARE.md) §5.

## Note on the file

A `.f3z` is an opaque binary (~27 MB), and git would otherwise store a fresh
copy of it per revision — no delta applies to a compressed archive. `*.f3z` is
therefore tracked with **Git LFS** (see `.gitattributes` at the repo root): the
commit holds a ~130-byte pointer and the payload lives in LFS storage.

The archive is **not downloaded automatically**: `.lfsconfig` at the repo root
excludes it, because every clone that fetched it used up ~27 MB of the account's
monthly LFS bandwidth. A fresh clone therefore holds the pointer text, which
Fusion reports as a corrupt archive. To get the real file:

```bash
git lfs install     # once per machine
git lfs pull --include="*.f3z" --exclude=""
```
