# V1 boards — scripts

The V1.1 shield and satellite boards are not drawn by hand: each is rebuilt
from the netlist of its schematic by a script, so that a change of the
schematic is followed by running the script again, not by re-routing.

Two interpreters: the scripts that touch a board need the Python that ships
with KiCad 10 (`pcbnew`, numpy, PIL), the others run with any Python 3.

| Script | Python | Role |
|---|---|---|
| `layout_satellite.py` | KiCad | Satellite: placement and every track, by coordinates |
| `layout_shield.py` | KiCad | Shield: placement, outputs, power and grounds by coordinates; the inputs, the display lines and +3V3 by `gridroute.py` |
| `gridroute.py` | KiCad | Two-layer router on a 0.127 mm grid. The nets negotiate their place (each is routed again and again, passing too close to another costs more at each round) until no two routes are within clearance; `tie()` then gives a pad its own track to the plane |
| `boardlib.py` | KiCad | Board helpers: footprints, fields and nets from the netlist, tracks, vias, zones |
| `strip_board.py` | KiCad | Removes the copper and the footprints that changed, in a process of its own (pcbnew does not like reading a board again after removals) |
| `check.py` | any | ERC, DRC with refilled zones and schematic parity on a scratch copy, short summary |
| `fab.py` | KiCad | `production/` (not kept in the repository): gerbers and drill (kicad-cli), BOM, positions with the JLCPCB rotations, IPC netlist (code of the Fabrication Toolkit plugin, which must be installed) |
| `ftk.py` | KiCad | Loads the Fabrication Toolkit plugin as a library, for `fab.py` and the LED strip panel (`V2/led_strip/common/gen/panel_pcb_led.py`) |
| `schdump.py`, `sympins.py` | any | Read-only: what a schematic holds, where the pins of a library symbol are |
| `plan_shield_sch.py`, `plan_shield_sch2.py` | any | The V1.1 edits of the shield schematic as lists of operations (applied through the Konnect tools; kept as a record) |

```sh
KPY="C:/Program Files/KiCad/10.0/bin/python.exe"
kicad-cli sch export netlist --format kicadxml -o net.xml ../pixfrog_shield/PixFrog_Shield.kicad_sch
"$KPY" layout_shield.py base/PixFrog_Shield_V1.0.kicad_pcb net.xml out.kicad_pcb workdir
python check.py ../pixfrog_shield workdir/chk out.kicad_pcb    # then copy workdir/chk/PixFrog_Shield.kicad_pcb (zones refilled) over the project's board
"$KPY" fab.py ../pixfrog_shield
```

Both layout scripts start from the V1.0 board, kept in `base/` (outline,
connectors that did not move, logo and texts): running one on its own output
would add its zones and labels a second time. The routing of the shield takes
about three minutes and gives the same board at every run. The KiCad DRC is the
judge, not the router's own account.
