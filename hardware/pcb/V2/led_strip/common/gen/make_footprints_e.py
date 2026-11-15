# Footprints of the rev E LED bar edge connectors (single row, 2.54 mm), written into common/lib/pixfrog_lilypad.pretty with
# KiCad's own engine. Pads from the JLCEDA/EasyEDA official library footprints (https://lceda.cn/, https://easyeda.com); body
# outlines and 3D placement measured on the EasyEDA models (common/lib/easyeda.3dshapes). Both parts point to +Y (pins / socket
# openings), pin 1 at +X (the six contacts are identical, the numbering only fixes the pinout):
#  - PinHeader_1x06_P2.54mm_Horizontal_SMD_HXPZ : hanxia HX PZ2.54-1x6P WT (LCSC C46061679), 1x6 male, right angle, SMD legs;
#    plastic body y 3.66 .. 6.26, pins ending at y 12.11, contact centre 1.25 mm above the board.
#  - PinSocket_1x06_P2.54mm_Horizontal_SMD_HXPM : hanxia HX PM2.54-1x6P WT (LCSC C46061770), 1x6 female, right angle (side
#    entry), SMD legs; body 15.74 x 7.75 mm at y 3.18 .. 10.93, openings on the y 10.93 face, contact centre 1.27 mm above the
#    board (the male pins of the next board meet it at the same height).
import os, pcbnew
mm = pcbnew.FromMM
HERE = os.path.dirname(os.path.abspath(__file__))
LIB = os.path.normpath(os.path.join(HERE, '..', 'lib', 'pixfrog_lilypad.pretty'))
PIO = pcbnew.PCB_IO_KICAD_SEXPR()
V2 = lambda x, y: pcbnew.VECTOR2I(mm(x), mm(y))
MODELS = '${KIPRJMOD}/../common/lib/easyeda.3dshapes/'

def shape(fp, layer, kind, a, b, w=0.12):
    s = pcbnew.PCB_SHAPE(fp); s.SetShape(kind); s.SetLayer(layer); s.SetStart(V2(*a)); s.SetEnd(V2(*b)); s.SetWidth(mm(w)); fp.Add(s); return s

def text_fields(fp, y_ref, y_val):
    fp.Reference().SetPosition(V2(0, y_ref)); fp.Reference().SetTextSize(pcbnew.VECTOR2I(mm(1.0), mm(1.0))); fp.Reference().SetTextThickness(mm(0.15))
    fp.Value().SetPosition(V2(0, y_val)); fp.Value().SetTextSize(pcbnew.VECTOR2I(mm(1.0), mm(1.0))); fp.Value().SetTextThickness(mm(0.15)); fp.Value().SetLayer(pcbnew.F_Fab)

def pads(fp, size):
    for i in range(6):
        p = pcbnew.PAD(fp); p.SetNumber(str(i + 1)); p.SetShape(pcbnew.PAD_SHAPE_RECT); p.SetAttribute(pcbnew.PAD_ATTRIB_SMD)
        p.SetSize(pcbnew.VECTOR2I(mm(size[0]), mm(size[1]))); p.SetPosition(V2(6.35 - 2.54 * i, 0))
        ls = pcbnew.LSET(); ls.AddLayer(pcbnew.F_Cu); ls.AddLayer(pcbnew.F_Paste); ls.AddLayer(pcbnew.F_Mask); p.SetLayerSet(ls); fp.Add(p)

def model(fp, name, off):
    m = pcbnew.FP_3DMODEL(); m.m_Filename = MODELS + name
    m.m_Offset = pcbnew.VECTOR3D(*off); fp.Models().push_back(m)

# ---- 1x6 male
fp = pcbnew.FOOTPRINT(pcbnew.BOARD())
fp.SetFPID(pcbnew.LIB_ID('pixfrog_lilypad', 'PinHeader_1x06_P2.54mm_Horizontal_SMD_HXPZ'))
fp.SetAttributes(pcbnew.FP_SMD)
fp.SetLibDescription('1x6 male header 2.54 mm, right angle, SMD legs, hanxia HX PZ2.54-1x6P WT (LCSC C46061679); body y 3.66..6.26, pin tips y 12.11 (+Y), contacts 1.25 mm high; pin 1 at +X')
pads(fp, (1.02, 3.16))
shape(fp, pcbnew.F_SilkS, pcbnew.SHAPE_T_SEGMENT, (7.3, -1.6), (7.3, -0.6))               # pin 1 marker
shape(fp, pcbnew.F_SilkS, pcbnew.SHAPE_T_RECT, (-7.74, 3.66), (7.74, 6.26))
shape(fp, pcbnew.F_Fab, pcbnew.SHAPE_T_RECT, (-7.62, 3.66), (7.62, 6.26), 0.1)
for i in range(6):
    x = 6.35 - 2.54 * i
    shape(fp, pcbnew.F_Fab, pcbnew.SHAPE_T_SEGMENT, (x, 6.26), (x, 12.11), 0.3)
    shape(fp, pcbnew.F_SilkS, pcbnew.SHAPE_T_SEGMENT, (x, 6.26), (x, 12.11), 0.12)
shape(fp, pcbnew.F_CrtYd, pcbnew.SHAPE_T_RECT, (-8.0, -2.0), (8.0, 12.6), 0.05)
text_fields(fp, -2.8, 9.0)
model(fp, 'C46061679.step', (-6.35, -4.661, 0.0))
PIO.FootprintSave(LIB, fp); print('saved PinHeader_1x06_P2.54mm_Horizontal_SMD_HXPZ')

# ---- 1x6 female
fp = pcbnew.FOOTPRINT(pcbnew.BOARD())
fp.SetFPID(pcbnew.LIB_ID('pixfrog_lilypad', 'PinSocket_1x06_P2.54mm_Horizontal_SMD_HXPM'))
fp.SetAttributes(pcbnew.FP_SMD)
fp.SetLibDescription('1x6 female socket 2.54 mm, right angle (side entry), SMD legs, hanxia HX PM2.54-1x6P WT (LCSC C46061770); body 15.74 x 7.75 at y 3.18..10.93, openings on the +Y face, contacts 1.27 mm high; pin 1 at +X')
pads(fp, (1.02, 3.0))
shape(fp, pcbnew.F_SilkS, pcbnew.SHAPE_T_SEGMENT, (7.3, -1.5), (7.3, -0.5))
shape(fp, pcbnew.F_SilkS, pcbnew.SHAPE_T_RECT, (-7.99, 3.18), (7.99, 10.93))
shape(fp, pcbnew.F_Fab, pcbnew.SHAPE_T_RECT, (-7.87, 3.18), (7.87, 10.93), 0.1)
shape(fp, pcbnew.F_CrtYd, pcbnew.SHAPE_T_RECT, (-8.2, -1.9), (8.2, 11.2), 0.05)
text_fields(fp, -2.7, 7.0)
model(fp, 'C46061770.step', (0.0, -6.678, 1.27))
PIO.FootprintSave(LIB, fp); print('saved PinSocket_1x06_P2.54mm_Horizontal_SMD_HXPM')
for name in ('PinHeader_1x06_P2.54mm_Horizontal_SMD_HXPZ', 'PinSocket_1x06_P2.54mm_Horizontal_SMD_HXPM'):
    f = PIO.FootprintLoad(LIB, name); print(name, 'pads', f.Pads().size(), 'items', f.GraphicalItems().size(), 'models', f.Models().size())
