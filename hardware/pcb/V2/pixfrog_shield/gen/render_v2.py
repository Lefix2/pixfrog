# Picture of the copper of a board, or of a part of it (KiCad 10 python + PIL): to look at a routing without KiCad.
# usage: render_v2.py board.kicad_pcb out.png [layers=FPB] [scale=20] [x0 y0 x1 y1]
# layers: any of F (front, red), G (In1, yellow), P (In2, green), B (back, blue). Zone fills are drawn pale.
import sys
import pcbnew
from PIL import Image, ImageDraw, ImageFont

b = pcbnew.LoadBoard(sys.argv[1]); out = sys.argv[2]
LAY = sys.argv[3] if len(sys.argv) > 3 else 'FPB'
S = float(sys.argv[4]) if len(sys.argv) > 4 else 20.0
IU = 1e6
bb = b.GetBoardEdgesBoundingBox()
x0, y0, x1, y1 = (float(v) for v in sys.argv[5:9]) if len(sys.argv) > 8 else (bb.GetLeft() / IU - 0.5, bb.GetTop() / IU - 0.5, bb.GetRight() / IU + 0.5, bb.GetBottom() / IU + 0.5)
W, H = int((x1 - x0) * S), int((y1 - y0) * S)
img = Image.new('RGB', (W, H), (14, 14, 18)); d = ImageDraw.Draw(img, 'RGBA')
P = lambda x, y: ((x - x0) * S, (y - y0) * S)
try: font = ImageFont.truetype('arial.ttf', max(9, int(S * 0.5)))
except Exception: font = ImageFont.load_default()
ID = {'F': pcbnew.F_Cu, 'G': pcbnew.In1_Cu, 'P': pcbnew.In2_Cu, 'B': pcbnew.B_Cu}
COL = {'F': (220, 60, 60), 'G': (220, 200, 60), 'P': (70, 200, 90), 'B': (70, 120, 235)}


def poly(sp, col, outline=None):
    for i in range(sp.OutlineCount()):
        o = sp.Outline(i)
        pts = [P(o.CPoint(k).x / IU, o.CPoint(k).y / IU) for k in range(o.PointCount())]
        if len(pts) > 2: d.polygon(pts, fill=col, outline=outline)


for s in b.GetDrawings():
    if s.GetLayer() == pcbnew.Edge_Cuts and s.GetClass() == 'PCB_SHAPE':
        a, c = s.GetStart(), s.GetEnd(); d.line([P(a.x / IU, a.y / IU), P(c.x / IU, c.y / IU)], fill=(200, 200, 60), width=1)
for k in 'BPGF':
    if k not in LAY: continue
    lid = ID[k]; c = COL[k]
    for z in b.Zones():
        if z.GetIsRuleArea() or not z.IsOnLayer(lid) or not z.IsFilled(): continue
        poly(z.GetFilledPolysList(lid), c + (45,))
    for t in b.GetTracks():
        if t.GetClass() == 'PCB_VIA' or t.GetLayer() != lid: continue
        a, e = t.GetStart(), t.GetEnd()
        d.line([P(a.x / IU, a.y / IU), P(e.x / IU, e.y / IU)], fill=c + (215,), width=max(1, int(round(t.GetWidth() / IU * S))))
    for fp in b.GetFootprints():
        for pad in fp.Pads():
            if not pad.IsOnLayer(lid): continue
            sp = pcbnew.SHAPE_POLY_SET(); pad.TransformShapeToPolygon(sp, lid, 0, 20000, pcbnew.ERROR_INSIDE)
            net = pad.GetNetname()
            col = (150, 150, 150) if not net or net.startswith('unconnected') else (235, 215, 90) if 'GND' in net else (250, 140, 50) if net in ('+5V', '+3V3') or 'VISO' in net else (230, 230, 230)
            poly(sp, col + (150 if pad.HasHole() else 220,), outline=c + (255,))
for fp in b.GetFootprints():
    if S >= 14:
        p = fp.GetPosition(); d.text(P(p.x / IU - 0.8, p.y / IU - 0.4), fp.GetReference(), fill=(120, 255, 255, 200), font=font)
for t in b.GetTracks():
    if t.GetClass() == 'PCB_VIA':
        p = t.GetPosition(); r = t.GetWidth(pcbnew.F_Cu) / IU / 2; x, y = P(p.x / IU, p.y / IU)
        d.ellipse([x - r * S, y - r * S, x + r * S, y + r * S], fill=(250, 240, 120, 255), outline=(0, 0, 0))
for z in b.Zones():
    if z.GetIsRuleArea(): poly(z.Outline(), None, outline=(255, 0, 255, 200))
img.save(out); print('saved', out, W, H)
