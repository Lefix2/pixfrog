---
name: uartctl
description: Control the running firmware over UART — get/set any config field, telemetry, DMX injection, buffer readback
---

```bash
firmware/tools/uartctl.sh -q "status" "ch 0" "global"        # -q = suppress device logs
```
Handles the open-port auto-reset (syncs on the `pixfrog>` prompt, ~4 s), prints `key=value` lines per command, exit 1 on any `ERR`/timeout. `PORT=/dev/ttyACMx` overrides.

Commands: `version status stats chstat tasks` (`stats`: `render_decode_us`, `cpu0_load`/`cpu1_load` %; `tasks`: each task's share of a core over 0.5 s — the console's own output loads core 0 while it prints) · `global [<key> <val>]` · `ch <n> [<key> <val>]` · `fix <ch> <n|all> [<key> <val>]` (fixtures from 1: `reversed brightness wb grouping white profile`) · `overlaps` (patch ranges sharing DMX channels) · `dmxw <uni> <slot> <hex>` · `dmxr <uni> [start len]` · `pixr <ch> [start len]` · `cal [-1..3]` (3 = GPIO bit-bang probe of the 16 bus pins, reboot to restore) · `loglevel <none..verbose>` · `factory-reset` · `reboot`. `global` and `ch <n>` alone print every key. An output's LED count is what its fixtures add up to: `ch 0 fixtures 1:60,61:60`.

End-to-end pipeline check (universe → decoded pixels):
```bash
firmware/tools/uartctl.sh -q "ch 0 universe 1" "dmxw 1 1 ff0000" "status" "pixr 0 0 3"   # expect data=ff0000
```
`pixr` reflects an injection only after the **next frame is published** (compose draws a frame ahead, the encoder reads it: up to two frames; `firmware/tools/hw_validate/pixfrog_uart.py` waits 70 ms before each `pixr`) (~16-33 ms) decodes
universes into pixels — a `pixr` issued back-to-back with `dmxw` reads the
pre-injection buffer and prints zeros. Put any command (e.g. `status`) between
them, or read twice.
Config sets persist to NVS and apply next frame; network keys (`dhcp ip mask gw`) need `reboot`; `ip_fallback linklocal|artnet` applies at the next fallback.
