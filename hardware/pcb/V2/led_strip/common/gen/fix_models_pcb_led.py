# pcb_led: the EasyEDA models of the single-row edge connectors are symmetric enough to fool attach_models.py (pins /
# body tie); give J1 / J2 back the 3D models of their library footprints instead (placed by make_footprints_e.py from the
# EasyEDA model geometry). J3 (JST PH) keeps the EasyEDA model of C265405 from attach_models.py: KiCad 10 ships no JST PH
# STEP, and the PH footprint (pin row + two tabs) has a single pad match.
# usage: fix_models_pcb_led.py board.kicad_pcb
import os, sys, pcbnew
HERE = os.path.dirname(os.path.abspath(__file__))
KSHARE = r"C:\Program Files\KiCad\10.0\share\kicad\footprints"
OURLIB = os.path.normpath(os.path.join(HERE, '..', 'lib', 'pixfrog_lilypad.pretty'))
b = pcbnew.LoadBoard(sys.argv[1])
LIBFP = {'J1': (OURLIB, 'PinHeader_1x06_P2.54mm_Horizontal_SMD_HXPZ'), 'J2': (OURLIB, 'PinSocket_1x06_P2.54mm_Horizontal_SMD_HXPM')}
for ref, (lib, name) in LIBFP.items():
    fp = b.FindFootprintByReference(ref)
    assert str(fp.GetFPID().GetLibItemName()) == name, ref
    src = pcbnew.PCB_IO_KICAD_SEXPR().FootprintLoad(lib, name)
    fp.Models().clear()                                  # (the python view of Models() hands out copies: rebuild the list)
    for m in src.Models():
        n = pcbnew.FP_3DMODEL(); n.m_Filename = m.m_Filename
        n.m_Offset = m.m_Offset; n.m_Rotation = m.m_Rotation; n.m_Scale = m.m_Scale
        fp.Models().push_back(n)
    print(ref, [(m.m_Filename.split('/')[-1], m.m_Offset.x, m.m_Offset.y, m.m_Offset.z) for m in fp.Models()])
pcbnew.SaveBoard(sys.argv[1], b)
