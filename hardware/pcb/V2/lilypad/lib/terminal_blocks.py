# The screw terminal blocks of the lilypad cards (DORABO, bought at LCSC) as footprints of pixfrog_lilypad.pretty
# (KiCad 10 python, no GUI). Each one is the footprint of the KiCad library for the Phoenix part of the same pitch,
# outline, courtyard and 3D model included, with the holes of the footprint LCSC gives for the DORABO part: the KiCad
# holes are those of the Phoenix pins and are 0.1 to 0.2 mm smaller.
#
#   python terminal_blocks.py [folder of the KiCad footprint libraries]
#
# Run again after a KiCad update that changes the Phoenix footprints; nothing else writes these three files.
import os, sys
import pcbnew

HERE = os.path.dirname(os.path.abspath(__file__))
PRETTY = os.path.join(HERE, 'pixfrog_lilypad.pretty')
KICAD = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.dirname(sys.executable)), 'share', 'kicad', 'footprints')
mm = pcbnew.FromMM
# name here: (KiCad footprint, hole, pad, what it is)
PARTS = {
    'TerminalBlock_DORABO_DB128V-5.08-2P_1x02_P5.08mm_Horizontal':
        ('TerminalBlock_Phoenix_MKDS-1,5-2-5.08_1x02_P5.08mm_Horizontal', 1.5, 2.6, 'DORABO DB128V-5.08-2P (LCSC C2915639), 16 A, wire up to 2.5 mm2'),
    'TerminalBlock_DORABO_DB128V-5.08-3P_1x03_P5.08mm_Horizontal':
        ('TerminalBlock_Phoenix_MKDS-1,5-3-5.08_1x03_P5.08mm_Horizontal', 1.5, 2.6, 'DORABO DB128V-5.08-3P (LCSC C2915640), 16 A, wire up to 2.5 mm2'),
    'TerminalBlock_DORABO_DB125-3.5-3P_1x03_P3.50mm_Horizontal':
        ('TerminalBlock_Phoenix_PT-1,5-3-3.5-H_1x03_P3.50mm_Horizontal', 1.3, 2.4, 'DORABO DB125-3.5-3P (LCSC C466971), 10 A, wire 0.08 to 1.3 mm2 (AWG 28 to 16)'),
}
for name, (src, hole, pad, what) in PARTS.items():
    f = pcbnew.FootprintLoad(os.path.join(KICAD, 'TerminalBlock_Phoenix.pretty'), src)
    assert f is not None, 'not in the KiCad library: ' + src
    was = set()
    for p in f.Pads():
        assert p.GetNumber() and p.GetAttribute() == pcbnew.PAD_ATTRIB_PTH, src
        was.add(p.GetDrillSize().x / 1e6)
        p.SetDrillSize(pcbnew.VECTOR2I(mm(hole), mm(hole))); p.SetSize(pcbnew.F_Cu, pcbnew.VECTOR2I(mm(pad), mm(pad)))
    f.SetFPID(pcbnew.LIB_ID('pixfrog_lilypad', name)); f.SetValue(name)
    f.SetLibDescription('Screw terminal block, %s. Outline, courtyard and 3D model of %s (KiCad library); holes %.1f mm as the LCSC footprint (see terminal_blocks.py)' % (what, src, hole))
    f.SetKeywords('screw terminal block DORABO')
    pcbnew.FootprintSave(PRETTY, f)
    print('%s: %d pads, holes %s -> %.1f mm, pads %.1f mm' % (name, len(list(f.Pads())), '/'.join('%.1f' % v for v in sorted(was)), hole, pad))
