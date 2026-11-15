# Render a board region to PNG: F.Cu red, B.Cu blue, In2 green, pads grey, vias yellow, unrouted pairs black.
import os, sys, re
import pcbnew
from PIL import Image, ImageDraw, ImageFont
d = os.path.dirname(os.path.abspath(__file__))
src, out = sys.argv[1], sys.argv[2]
x0, x1 = float(sys.argv[3]), float(sys.argv[4])
S = float(sys.argv[5]) if len(sys.argv) > 5 else 40.0
log = sys.argv[6] if len(sys.argv) > 6 else None
y0, y1 = float(os.environ.get("Y0", "99.5")), float(os.environ.get("Y1", "120.5"))
b = pcbnew.LoadBoard(src)
W, H = int((x1 - x0) * S), int((y1 - y0) * S)
im = Image.new("RGB", (W, H), (255, 255, 255))
dr = ImageDraw.Draw(im, "RGBA")
NM = 1e6
P = lambda x, y: ((x - x0) * S, (y - y0) * S)
def poly(ps, fill):
    for i in range(ps.OutlineCount()):
        o = ps.Outline(i)
        pts = [P(o.CPoint(j).x / NM, o.CPoint(j).y / NM) for j in range(o.PointCount())]
        if len(pts) > 2:
            dr.polygon(pts, fill=fill)
# In2 plane fill, faint
for z in b.Zones():
    if z.IsOnLayer(pcbnew.In2_Cu) and not z.GetIsRuleArea():
        poly(z.GetFilledPolysList(pcbnew.In2_Cu), (0, 160, 0, 25))
for z in b.Zones():
    for L, c in ((pcbnew.F_Cu, (255, 120, 120, 60)), (pcbnew.B_Cu, (120, 160, 255, 60))):
        if z.IsOnLayer(L) and not z.GetIsRuleArea(): poly(z.GetFilledPolysList(L), c)
col = {pcbnew.F_Cu: (220, 0, 0, 170), pcbnew.B_Cu: (0, 60, 230, 150), pcbnew.In2_Cu: (0, 150, 0, 200)}
for t in b.GetTracks():
    if t.GetClass() == "PCB_VIA":
        continue
    L = t.GetLayer()
    if L not in col: continue
    a, e = t.GetStart(), t.GetEnd()
    dr.line([P(a.x / NM, a.y / NM), P(e.x / NM, e.y / NM)], fill=col[L], width=max(1, int(t.GetWidth() / NM * S)))
for fp in b.GetFootprints():
    for pad in fp.Pads():
        ps = pcbnew.SHAPE_POLY_SET()
        lay = pcbnew.F_Cu if pad.IsOnLayer(pcbnew.F_Cu) else pcbnew.B_Cu
        pad.TransformShapeToPolygon(ps, lay, 0, int(0.005 * NM), pcbnew.ERROR_INSIDE)
        poly(ps, (90, 90, 90, 160) if lay == pcbnew.F_Cu else (120, 120, 200, 160))
for t in b.GetTracks():
    if t.GetClass() == "PCB_VIA":
        p = t.GetPosition(); r = t.GetWidth(pcbnew.F_Cu) / 2 / NM
        cx, cy = P(p.x / NM, p.y / NM)
        dr.ellipse([cx - r * S, cy - r * S, cx + r * S, cy + r * S], fill=(230, 180, 0, 220))
try:
    font = ImageFont.truetype("C:/Windows/Fonts/arial.ttf", int(S * 0.6))
except Exception:
    font = None
for fp in b.GetFootprints():
    p = fp.GetPosition()
    if x0 <= p.x / NM <= x1:
        dr.text(P(p.x / NM, p.y / NM), fp.GetReference(), fill=(0, 0, 0, 255), font=font, anchor="mm")
# board edge
bb = b.GetBoardEdgesBoundingBox(); dr.rectangle([P(bb.GetLeft() / NM, bb.GetTop() / NM), P(bb.GetRight() / NM, bb.GetBottom() / NM)], outline=(0, 0, 0), width=2)
if log:
    for line in open(os.path.join(d, log), encoding="utf-8", errors="replace"):
        m = re.search(r"(STILL|FAIL) \w+ (\S+) at \(([\d.]+), ([\d.]+)\) -> \(([\d.]+), ([\d.]+)\)", line)
        if m and "STILL" in line:
            ax, ay, bx, by = map(float, m.groups()[2:])
            dr.line([P(ax, ay), P(bx, by)], fill=(0, 0, 0, 255), width=2)
            dr.text(P((ax + bx) / 2, (ay + by) / 2), m.group(2).lstrip("/"), fill=(120, 0, 120, 255), font=font)
im.save(out)
print("saved", out, W, H)
