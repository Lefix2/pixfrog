---
name: hw-validate
description: Replayable hardware regression suite — run after any flash to prove every feature still works on the board
---

```bash
cd firmware/tools/hw_validate && ./run_all.py              # all but OTA (~3 min)
./run_all.py --with-ota                            # + OTA round-trip
./run_all.py scenes auth                           # subset
```
Validators: artnet, sacn, failsafe, scenes, show, control_mode, osc, output, identify_gamma, fseq,
display, webops,
auth, network (needs a DHCP server on the bench LAN), ota. Opt-in (not in the default run):
`sacn_multicast` (`MCAST_FROM=<sender on the LAN>`), `multiboard` (`OTHER_IP=<sibling>`).
Env: `PORT` (default /dev/ttyACM0), `BOARD_IP` (default 192.168.1.200),
`PIXFROG_BIN` for the OTA image (default `firmware/build/pixfrog.bin`).

Each validator holds ONE serial session (open = board reset, ~4 s sync) and
restores the defaults it touched. UDP tests repeat datagrams — the WSL2 NAT
eats single packets on cold ARP. Port gone? `usbipd.exe attach --wsl --busid <BUSID>`.
