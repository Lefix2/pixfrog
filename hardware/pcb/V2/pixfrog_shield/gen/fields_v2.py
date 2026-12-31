# pixfrog V2 boards: copy the value, the fields and the BOM flag of the symbols onto the footprints of a board that
# already exists, without moving anything. It is what layout_v2.py does for a new board (boardlib.Board.place); this
# script does it for a routed one, so that a change of field in the schematic does not ask for a new routing.
# Written for the shield V2; it works on any board (lilypad LED card).
#
# The fields that matter here are the ones the Fabrication Toolkit plugin reads when it writes the files for JLCPCB:
# the LCSC code of the part, "FT Rotation Offset" (degrees added to the angle of the position file, for the parts
# JLCPCB draws in another direction than KiCad).
#
# usage (python of KiCad 10): fields_v2.py in.kicad_pcb net.xml out.kicad_pcb
#   net.xml: kicad-cli sch export netlist --format kicadxml -o net.xml <root sheet>.kicad_sch
#   out.kicad_pcb goes to a scratch folder (pcbnew writes a .kicad_pro and a .kicad_prl next to it); check it with
#   check_v2.py, then copy the board over the project's.
import os, sys
import pcbnew

HERE = os.path.dirname(os.path.abspath(__file__))
for d in (os.path.join(HERE, '..', '..', '..', 'V1', 'gen'), os.path.join(HERE, '..', '..', 'pixfrog_v1_gen')):   # boardlib.py: in the
    if os.path.isdir(d): sys.path.insert(0, d)                                                                 # repo, in the working copy
from boardlib import read_netlist

src, netlist, dst = sys.argv[1:4]
comps, _ = read_netlist(netlist)
b = pcbnew.LoadBoard(src)
seen = set(); changed = []
for fp in sorted(b.GetFootprints(), key=lambda f: f.GetReference()):
    ref = fp.GetReference(); c = comps.get(ref)
    if c is None: sys.exit('footprint %s is not in the netlist: place the board again (layout_v2.py)' % ref)
    seen.add(ref)
    if fp.GetValue() != c['value']:
        changed.append('%s: value = %r (was %r)' % (ref, c['value'], fp.GetValue())); fp.SetValue(c['value'])
    for k, v in sorted(c['fields'].items()):
        if k in ('Footprint', 'Reference', 'Value'): continue
        old = fp.GetField(k).GetText() if fp.HasField(k) else None
        if (v or old is not None) and old != v:
            fp.SetField(k, v); changed.append('%s: %s = %r (was %r)' % (ref, k, v, old))
            if old is None: fp.GetField(k).SetVisible(False)   # a new field is not drawn; one that was there keeps its look
    for f in fp.GetFields():                                    # a field the symbol no longer has
        k = f.GetName()
        if k in ('Reference', 'Value', 'Footprint', 'Datasheet', 'Description') or k in c['fields']: continue
        if f.GetText() and k.startswith('FT '): f.SetText(''); changed.append('%s: %s emptied, the symbol no longer has it' % (ref, k))
    no_bom = 'exclude_from_bom' in c['props']
    if bool(fp.GetAttributes() & pcbnew.FP_EXCLUDE_FROM_BOM) != no_bom:
        fp.SetExcludedFromBOM(no_bom); changed.append('%s: %s the BOM' % (ref, 'out of' if no_bom else 'back in'))
missing = sorted(set(comps) - seen)
if missing: sys.exit('in the netlist but not on the board: %s: place the board again (layout_v2.py)' % ' '.join(missing))
pcbnew.SaveBoard(dst, b)
for line in changed: print(line)
print('%d footprints, %d changes, written %s' % (len(seen), len(changed), dst))
