# pixfrog shield V2: the footprints of the project library, built from those of KiCad (KiCad 10 python, no GUI).
# usage: make_footprints.py project_dir
#
# B0505S_SIP4_RoundPads: the Murata CRE1 footprint of KiCad (same body, same pin order as the B0505S-1WR3) has oval pads
# 1.5 x 2.0 mm on a 2.54 mm pitch, which leaves 0.54 mm between pin 2 (+5V, controller side) and pin 3 (isolated
# ground). Round pads of 1.5 mm leave 1.04 mm: the isolation gap of the board is then 1 mm everywhere, and two tracks
# pass between two pins. Holes: 1.0 mm, as the EVISUN datasheet of the B0505S-1WR3 asks (pins 0.5 x 0.3 mm); the
# KiCad footprint drills 0.7 mm.
import sys, os
import pcbnew

proj = os.path.abspath(sys.argv[1])
KSHARE = os.path.join('C:/Program Files/KiCad/10.0/share/kicad', 'footprints')
LIB = os.path.join(proj, 'lib', 'pixfrog_shield_v2.pretty')
os.makedirs(LIB, exist_ok=True)
mm = pcbnew.FromMM
io = pcbnew.PCB_IO_KICAD_SEXPR()

fp = io.FootprintLoad(os.path.join(KSHARE, 'Converter_DCDC.pretty'), 'Converter_DCDC_Murata_CRE1xxxxxxSC_THT')
name = 'B0505S_SIP4_RoundPads'
for p in fp.Pads():
    was = (p.GetSize(pcbnew.F_Cu).x / 1e6, p.GetSize(pcbnew.F_Cu).y / 1e6, p.GetDrillSize().x / 1e6)
    p.SetShape(pcbnew.F_Cu, pcbnew.PAD_SHAPE_RECTANGLE if p.GetNumber() == '1' else pcbnew.PAD_SHAPE_CIRCLE)
    p.SetSize(pcbnew.F_Cu, pcbnew.VECTOR2I(mm(1.5), mm(1.5))); p.SetDrillSize(pcbnew.VECTOR2I(mm(1.0), mm(1.0)))
    print('pad', p.GetNumber(), 'was %.2f x %.2f, drill %.2f -> 1.50 round, drill 1.00' % was, '(square)' if p.GetNumber() == '1' else '')
fp.SetFPID(pcbnew.LIB_ID('pixfrog_shield_v2', name))
fp.SetLibDescription('Isolated 1 W DC/DC, SIP-4 (B0505S-1WR3 and pin-compatible), round 1.5 mm pads, 1.0 mm holes: 1.04 mm between '
                     'pins 2 and 3. From Converter_DCDC_Murata_CRE1xxxxxxSC_THT of KiCad.')
fp.SetKeywords('DCDC isolated SIP-4 B0505S')
fp.SetValue(name)
io.FootprintSave(LIB, fp)
print('saved', os.path.join(LIB, name + '.kicad_mod'))
