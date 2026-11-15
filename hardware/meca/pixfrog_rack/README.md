# pixfrog rack

The 1U case of the controller, 200 mm deep: the dev-kit under its
[shield](../../pcb/V1/pixfrog_shield/README.md), a 5 V supply, eight XLR, the screen and the knob.

![The rack, open](../../../docs/img/rack-open.jpg)

`pixfrog_rack.f3z` is the whole assembly for Fusion 360 (*File → Open*).

| Part | |
|---|---|
| `rack_1U_200_pixfrog` | the case |
| `UI_holder` | the bracket of the screen and the knob, behind the front panel |
| `ESP32-P4-Module-DEV-KIT_20250427`, `shield_v1` | the dev-kit and the shield on it |
| `écran_tft_2.79` | the NV3007 bar screen, mounted upside down |
| `adafruit_seesaw`, `knob` | the encoder and its knob |
| `NC3FD-V` | the Neutrik XLR |
| `S-15-5 power`, `powerplug` | the 5 V, 15 W supply and the mains inlet |
| `captive_CFBSOAM3-6`, `-10` | the captive M3 screws of the panels |

Each connector of the shield goes to an XLR of the front panel, and the order changes on
the way: JST 1 (DATA) to XLR 2, JST 2 (CLOCK) to XLR 3, JST 3 (GND) to XLR 1. See
[Output connectors](../../../docs/HARDWARE.md#output-connectors).

> Mains voltage inside. Bond the case to earth.

## Getting the file

It is in Git LFS and a clone does not download it, to spare the bandwidth of the account.
What you see first is a pointer that Fusion takes for a broken archive:

```bash
git lfs install     # once per computer
git lfs pull --include="*.f3z" --exclude=""
```
