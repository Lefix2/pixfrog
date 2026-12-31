# pixfrog lilypad PWR: board outline, four copper layers, design rules and placement, by coordinates (KiCad 10 python,
# no GUI). No copper is drawn here: route_pwr.py does it.
# usage: layout_pwr.py netlist.xml out.kicad_pcb
#   netlist.xml       kicad-cli sch export netlist --format kicadxml -o netlist.xml ../pixfrog_lilypad_pwr.kicad_sch
#   out.kicad_pcb     in a copy of the project folder (.kicad_pro, fp-lib-table) placed next to a copy of ../../lib,
#                     so that the rules go to that copy's .kicad_pro
#
# The logic supply and the RP2040 with its flash, quartz and USB are the block shared by the lilypad cards: its parts
# come from ../../core/core_block.kicad_pcb, moved by (CORE_DX, CORE_DY). Everything else is placed here: see PLACE in
# geom_pwr.py.
import sys, os, re, math, shutil
HERE = os.path.dirname(os.path.abspath(__file__))
PCB = os.path.join(HERE, '..', '..', '..', '..')                                # hardware/pcb
sys.path[:0] = [os.path.join(PCB, 'V1', 'gen'), os.path.join(HERE, '..', '..', 'core')]      # boardlib.py, core_block.py
import pcbnew
from boardlib import Board, V2, mm, NM
import core_block
from geom_pwr import *

netlist, out = sys.argv[1:3]
shutil.copy(os.path.join(PCB, 'V2', 'pixfrog_shield', 'gen', 'empty.kicad_pcb'), out)
B = Board(out, netlist, 'pixfrog_lilypad_pwr.kicad_sch', libdirs=[os.path.join(HERE, '..', '..', 'lib')])
b = B.b
sheet = lambda ref: B.comps[ref]['sheetname'].strip('/')
for (ref, num), net in WIRING.items():                       # the terminals carry what geom_pwr.py says
    assert last(B.pin_net[(ref, num)]) == net, '%s pin %s is on %s, expected %s' % (ref, num, B.pin_net[(ref, num)], net)
nat = lambda r: (re.sub(r'\d', '', r), int(re.sub(r'\D', '', r) or 0))

# ------------------------------------------------------------------ four layers, rules, net classes (as the LED line card)
# Stack: F.Cu parts, signals, 48 V / In1.Cu ground plane / In2.Cu 48 V output and ground / B.Cu signals, 3.3 V, ground.
b.SetCopperLayerCount(4)
ls = b.GetEnabledLayers(); ls.AddLayer(pcbnew.In1_Cu); ls.AddLayer(pcbnew.In2_Cu); b.SetEnabledLayers(ls)
bds = b.GetDesignSettings()
bds.m_MinClearance = mm(0.1); bds.m_TrackMinWidth = mm(0.1); bds.m_ViasMinSize = mm(0.45); bds.m_MinThroughDrill = mm(0.2)
bds.m_ViasMinAnnularWidth = mm(0.1); bds.m_HoleClearance = mm(0.25); bds.m_HoleToHoleMin = mm(0.25); bds.m_CopperEdgeClearance = mm(EDGE)
bds.SetBoardThickness(mm(1.6))
ns = bds.m_NetSettings
ns.ClearNetclasses(); ns.ClearNetclassPatternAssignments()


def rules(nc, clr, w, via, drill):
    nc.SetClearance(mm(clr)); nc.SetTrackWidth(mm(w)); nc.SetViaDiameter(mm(via)); nc.SetViaDrill(mm(drill))


rules(ns.GetDefaultNetclass(), 0.15, 0.15, 0.45, 0.2)
for name, vals in CLASSES.items():
    nc = pcbnew.NETCLASS(name); rules(nc, *vals); ns.SetNetclass(name, nc)
assigned = {}
for net in sorted(set(B.pin_net.values())):
    if netclass(net): ns.SetNetclassPatternAssignment(net, netclass(net)); assigned.setdefault(netclass(net), []).append(last(net))
for name, want in MEMBERS.items():
    assert sorted(assigned.get(name, [])) == sorted(want), 'net class %s: found %s, expected %s' % (name, assigned.get(name), want)

# ------------------------------------------------------------------ placement: the core block, then the rest
core = core_block.Block().place(B, CORE_DX, CORE_DY)
placed = {ref: B.fp[ref] for ref in core}
for ref, (x, y, rot) in sorted(PLACE.items(), key=lambda kv: nat(kv[0])):
    assert ref in B.comps, 'PLACE has a part the schematic does not: ' + ref
    assert ref not in placed, ref + ' is in the core block'
    placed[ref] = B.place(ref, x, y, rot)
missing = sorted(set(B.comps) - set(placed), key=nat)
assert not missing, 'not placed: %s' % missing
for ref, fp in placed.items(): fp.SetSheetfile(SHEETFILE[sheet(ref)])
for (ref, num), (x, y) in EXPECT.items():
    gx, gy = B.pad(ref, num)
    assert abs(gx - x) < 0.02 and abs(gy - y) < 0.02, '%s pad %s is at (%.3f, %.3f), expected (%.3f, %.3f)' % (ref, num, gx, gy, x, y)

# the test pads placed here show their short name, as those of the core block do
for ref, (dx, dy) in TP_LABEL.items():
    v = placed[ref].Value(); v.SetVisible(True); v.SetLayer(pcbnew.F_SilkS); v.SetTextSize(pcbnew.VECTOR2I(mm(0.8), mm(0.8)))
    v.SetTextThickness(mm(0.15)); v.SetPosition(placed[ref].GetPosition() + pcbnew.VECTOR2I(mm(dx), mm(dy)))

# ------------------------------------------------------------------ outline, texts
for (x1, y1), (x2, y2) in (((0, 0), (W, 0)), ((W, 0), (W, H)), ((W, H), (0, H)), ((0, H), (0, 0))):
    s = pcbnew.PCB_SHAPE(b); s.SetShape(pcbnew.SHAPE_T_SEGMENT); s.SetStart(V2(x1, y1)); s.SetEnd(V2(x2, y2)); s.SetLayer(pcbnew.Edge_Cuts); s.SetWidth(mm(0.1)); b.Add(s)

for s, x, y, size, rot in LABELS: B.text(s, x, y, size, pcbnew.F_SilkS, rot)
for k, s in enumerate(BACK_TEXT): B.text(s, W / 2, BACK_Y + 3.0 * k, 1.2 if k == 0 else 1.0, pcbnew.B_SilkS)
B.title('pixfrog lilypad PWR', '', '2026-11-16')

# ------------------------------------------------------------------ checks: nothing overlaps, nothing leaves the board


def cbox(fp):
    fp.BuildCourtyardCaches()
    cy = fp.GetCourtyard(pcbnew.F_CrtYd)
    bb = cy.BBox() if cy.OutlineCount() else fp.GetBoundingBox(False)
    return bb.GetLeft() / NM, bb.GetTop() / NM, bb.GetRight() / NM, bb.GetBottom() / NM


bad = []
box = {r: cbox(f) for r, f in placed.items()}
hit = lambda a, c: a[0] < c[2] - 1e-6 and c[0] < a[2] - 1e-6 and a[1] < c[3] - 1e-6 and c[1] < a[3] - 1e-6
refs = sorted(placed, key=nat); incore = set(core)
for i, r in enumerate(refs):
    l, t, rr, bb = box[r]
    if not r.startswith('H') and (l < 0.3 or rr > W - 0.3 or t < 0.3 or bb > H - 0.3): bad.append('%s leaves the board: %s' % (r, [round(v, 2) for v in box[r]]))
    for q in refs[i + 1:]:
        if hit(box[r], box[q]) and not (r in incore and q in incore): bad.append('%s and %s overlap' % (r, q))
    if not r.startswith('H'):
        for h, (hx, hy) in HOLES.items():
            dx, dy = max(l - hx, 0, hx - rr), max(t - hy, 0, hy - bb)
            if math.hypot(dx, dy) < HEAD: bad.append('%s under the screw head of %s' % (r, h))
print('board %.0f x %.0f mm, %d copper layers, %d parts placed: %d of the core block, %d here' % (W, H, b.GetCopperLayerCount(), len(placed), len(core), len(placed) - len(core)))
for m in bad: print('  PROBLEM:', m)
print('problems:', len(bad))
B.save(out, fill=False)
