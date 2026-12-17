# pixfrog shield V2: the copper (KiCad 10 python, no GUI). Starts from the board placed by layout_v2.py.
# usage: route_v2.py placed.kicad_pcb netlist.xml out.kicad_pcb
# out.kicad_pcb goes in another copy of the project folder, with the .kicad_pro that layout_v2.py wrote next to the
# placed board: the rules and the net classes are in it.
# Environment, all optional: VERBOSE=1 (where the clashes are, round by round), ROUNDS, PMAX, HIST, RIVAL (the
# negotiation, see gridroute4.py), STATE_OUT=file (the routes are saved there), STATE_IN=file (start from saved routes).
#
# Layers: F.Cu signals / In1.Cu ground planes / In2.Cu supplies, long runs of the logic, isolated 5 V planes / B.Cu signals.
#  1. The supplies are drawn by coordinates:
#     +5V  - along the east side of the 2x20 socket, on three layers, from pins 2 and 4 down to a wide trunk on In2
#            that goes to the 5 V input: this is the way of the devkit's own current;
#          - from that trunk up the west side of the corridor (In2), then one line per row of outputs through pin 2
#            of the two DC/DC of the row;
#          - from pin 2 up round the east side of the screw H2 (In2) and along the top band to the DC/DC of the
#            DMX512 input.
#     +3V3 - from pin 1 of the socket up round the west side of H2 to a line along the top band, just under the 5 V;
#          - from pin 17 across the corridor (B.Cu) to a lane next to the 5 V one, and from it one line along the
#            middle of each band of logic (it crosses the 5 V lane on B.Cu).
#     Nothing of the supplies goes through the mouth of the corridor, under H2: it is the narrowest place of the board
#     and all the logic of the outputs has to pass there. The two lanes of the corridor are on In2, against its west
#     side and against each other: no via can be put above them, and a track that leaves the corridor for a band has
#     to be on its outer layer before it gets there.
#     Each DC/DC has its two capacitors and its minimum load tied to its pins by short wide tracks.
#  2. Everything else is routed by gridroute4.py: the signals, the short tracks from each pad to those supply lines,
#     and a via from each ground and isolated-supply pad to its plane.
#  3. The supply lines drawn longer than needed are cut back to their last branch.
#  4. Zones: ground of the logic on In1 and, around the tracks, on In2; isolated ground (In1) and isolated 5 V (In2)
#     of each island.
import sys, os, math, shutil, collections, time
HERE = os.path.dirname(os.path.abspath(__file__))
for d in (os.path.join(HERE, '..', '..', '..', 'V1', 'gen'), os.path.join(HERE, '..', '..', 'pixfrog_v1_gen')):   # boardlib.py: in the
    if os.path.isdir(d): sys.path.insert(0, d)                                                                 # repo, in the working copy
import numpy as np
import pcbnew
from boardlib import Board, V2, mm, NM
from geom_v2 import *
from gridroute4 import Router, d_rect, drop_stubs

src, netlist, out = sys.argv[1:4]
shutil.copy(src, out)
B = Board(out, netlist, 'pixfrog_shield_v2.kicad_sch')
b = B.b
assert b.GetCopperLayerCount() == 4 and not list(b.GetTracks()), 'start from the board placed by layout_v2.py'
LAY = (pcbnew.F_Cu, pcbnew.In1_Cu, pcbnew.In2_Cu, pcbnew.B_Cu)
F, G, P, K = 0, 1, 2, 3                                     # indices in LAY: front, ground planes, power and long runs, back
W, CL, VD, VDR = 0.15, 0.15, 0.45, 0.2
GRID0, PITCH = (184.96, 77.42), 0.15                        # the grid of the router: a point it passes through, its step
gy = lambda y: GRID0[1] + round((y - GRID0[1]) / PITCH) * PITCH       # a supply line the router branches on is drawn on the grid
V5, V33, GND = '+5V', '+3V3', 'GND'
E = os.environ.get
log = lambda *a: print(*a, flush=True)


def T(net, pts, w, l):
    out = []
    for (x1, y1), (x2, y2) in zip(pts, pts[1:]):
        t = pcbnew.PCB_TRACK(b); t.SetLayer(LAY[l]); t.SetStart(V2(x1, y1)); t.SetEnd(V2(x2, y2)); t.SetWidth(mm(w)); t.SetNet(B.net(net)); b.Add(t)
        out.append(t)
    return out


OPEN = []                                                    # lines drawn longer than needed: cut back to their last branch after routing


def V(net, x, y, d=VD, drill=VDR):
    v = pcbnew.PCB_VIA(b); v.SetPosition(V2(x, y)); v.SetViaType(pcbnew.VIATYPE_THROUGH); v.SetLayerPair(pcbnew.F_Cu, pcbnew.B_Cu)
    v.SetWidth(pcbnew.F_Cu, mm(d)); v.SetDrill(mm(drill)); v.SetNet(B.net(net)); b.Add(v)


def pad_of(ref, net):
    """Centre of the pad of ref that is on `net` (full name, or its last part)."""
    got = [p for p in B.fp[ref].Pads() if p.GetNetname() == net or p.GetNetname().split('/')[-1] == net]
    assert len(got) == 1, (ref, net, len(got))
    return got[0].GetPosition().x / NM, got[0].GetPosition().y / NM


# ------------------------------------------------------------------ 1a. each DC/DC and its three passives (B.Cu)
ports = {}                                                   # sheet -> refs
for ref, c in B.comps.items():
    if c['value'] == 'B0505S-1WR3': ports[c['sheetname']] = dict(PS=ref)
for ref, c in B.comps.items():
    nets = {B.pin_net.get((ref, p), '').split('/')[-1] for p in ('1', '2')}
    if c['sheetname'] in ports:
        if c['value'] == '10uF': ports[c['sheetname']]['C_IN' if V5 in nets else 'C_OUT'] = ref
        if c['value'] == '330' and nets == {'VISO', 'GNDISO'}: ports[c['sheetname']]['R_LOAD'] = ref
assert len(ports) == 9 and all(len(r) == 4 for r in ports.values()), ports
for sheet, r in sorted(ports.items()):
    ps = r['PS']; iso = sheet.rstrip('/') + '/'
    T(V5, [pad_of(r['C_IN'], V5), B.pad(ps, '2')], 0.5, K)
    T(GND, [pad_of(r['C_IN'], GND), B.pad(ps, '1')], 0.5, K)
    for net, pin in (('VISO', '4'), ('GNDISO', '3')):       # the farther of the two passives, the nearer one, the pin
        px = B.pad(ps, pin)[0]
        T(iso + net, sorted((pad_of(r[k], net) for k in ('C_OUT', 'R_LOAD')), key=lambda q: -abs(q[0] - px)) + [B.pad(ps, pin)], 0.5, K)

# ------------------------------------------------------------------ 1b. +5V
XE = 187.6                                                   # lane east of the socket: 0.17 mm from its pads, 0.55 mm from the edge
XW = 178.06                                                  # west side of the corridor
YTR = 108.6                                                  # trunk along the bottom band, on In2
(x2, y2), (x4, y4) = B.pad('J1', '2'), B.pad('J1', '4')
assert B.nn('J1', '2') == V5 and B.nn('J1', '4') == V5 and abs(x2 - 186.23) < 0.01
for l in (F, P, K):
    T(V5, [(x2, y2), (XE, y2), (XE, YTR - 0.65 if l != P else YTR)], 0.7, l)
    T(V5, [(x4, y4), (XE, y4)], 0.7, l)
V(V5, XE, YTR - 0.65)
xj, yj = B.pad('J10', '1'); assert B.nn('J10', '1') == V5
T(V5, [(XE - 0.35, YTR), (xj, YTR), (xj, yj)], 1.4, P)
for ref in ('C4', 'C5', 'C6'):                               # bulk capacitors of the 5 V input: straight up to a via in the trunk
    x, y = pad_of(ref, V5); assert y > YTR + 1.0, (ref, y)
    T(V5, [(x, y), (x, YTR + 0.3)], 0.5, K); V(V5, x, YTR + 0.3)
ROWS = []                                                    # (y of pin 2, x of the left pin, x of the right pin) of each row of outputs
for row in range(4):
    l_ref, r_ref = (ports['/CH%d/' % CHAN[(c, row)]]['PS'] for c in (0, 1))
    (xl, yl), (xr, yr) = B.pad(l_ref, '2'), B.pad(r_ref, '2'); assert abs(yl - yr) < 0.01 and B.nn(l_ref, '2') == V5
    T(V5, [(XW, yr), (xr, yr), (xl, yl)], 0.45, P); ROWS.append((yl, xl, xr))
T(V5, [(XW, YTR), (XW, ROWS[0][0])], 0.6, P)                 # the lane of the corridor stops at the first row: nothing through the mouth
xd, yd = B.pad(ports['/DMX_IN/']['PS'], '2')                 # to the DMX512 input: east of H2 (In2 only: its head is on the outer
Y5T = 49.57                                                  # layers), then straight along the top band, above the 3.3 V line, and
T(V5, [(XE, y2), (XE, Y5T), (xd, Y5T), (xd, yd)], 0.45, P)   # down to pin 2

# ------------------------------------------------------------------ 1c. +3V3
X3, XV = 178.66, 178.81                                      # lane down the corridor, 0.15 mm east of the 5 V one; its vias, clear of the 5 V
Y3T = gy(Y5T + 1.02)                                         # line along the top band, under the 5 V one
x1, y1 = B.pad('J1', '1'); assert B.nn('J1', '1') == V33     # pin 1: up along the west side of H2, 0.35 mm from its hole
OPEN.append(T(V33, [(x1, y1), (x1, y1 - 1.77), (x1 - 0.79, y1 - 2.57), (x1 - 0.79, Y3T), (110.0, Y3T)], 0.3, P)[-1])
x, y = B.pad('J13', '2'); assert B.nn('J13', '2') == V33     # the display: under the 5 V line on B.Cu, a via on the 3.3 V line
T(V33, [(x, y), (x, Y3T)], 0.4, K); V(V33, x, Y3T)
BANDS = [gy((YC[0] + YC[1]) / 2), gy((YC[2] + YC[3]) / 2)]   # middle of each band of logic
x17, y17 = B.pad('J1', '17'); assert B.nn('J1', '17') == V33 # pin 17: across the corridor on B.Cu to the lane of the bands
T(V33, [(x17, y17), (XV, y17)], 0.3, K); V(V33, XV, y17); T(V33, [(XV, y17), (X3, y17)], 0.3, P)
T(V33, [(X3, BANDS[0]), (X3, BANDS[1])], 0.3, P)             # the two lanes are kept as narrow as they can be: no via can be put above them
for yb in BANDS:                                             # over the 5 V lane on B.Cu, then In2 to the far end of the band
    V(V33, XV, yb); T(V33, [(XV, yb), (X3, yb)], 0.3, P); T(V33, [(XV, yb), (XW - 1.11, yb)], 0.3, K); V(V33, XW - 1.11, yb)
    OPEN.append(T(V33, [(XW - 1.11, yb), (107.2, yb)], 0.3, P)[-1])

# ------------------------------------------------------------------ 2. the router
R = Router(b, LAY, (X0, YT, X1, YB), GRID0, pitch=PITCH, w=W, clearance=CL, via_d=VD, via_drill=VDR, via_pitch=0.9, via_pad_gap=0.1)
R.verbose = bool(E('VERBOSE'))
R.load_board()
inside = R.field(d_rect((X0 + X1) / 2, (YT + YB) / 2, (X1 - X0) / 2, (YB - YT) / 2, 0.0, RAD))      # < 0 inside the outline
XX, YY = np.meshgrid(R.X, R.Y)
heads = lambda r: np.logical_and.reduce([np.hypot(XX - hx, YY - hy) >= r for hx, hy in HOLES.values()])


def region(name, rects):
    tr = np.zeros((4, R.ny, R.nx), bool)
    for l in range(4):
        tr[l] = R.rects(rects, W / 2) & (inside <= -(EDGE + W / 2))
        if l in (F, K): tr[l] &= heads(HEAD + W / 2 + 0.03)                  # nothing under a screw head on the outer layers
    R.domain(name, tr, R.rects(rects, VD / 2) & (inside <= -(EDGE + VD / 2)) & heads(HEAD + VD / 2 + 0.03))


region('logic', LOGIC)
for name, box in ISLANDS.items(): region(name, [box])
R.distance_graph('logic', (F, P, K))                        # guides the nets that go from one band to another

one_rect = lambda bb: any(q[0] <= bb[0] and bb[2] <= q[2] and q[1] <= bb[1] and bb[3] <= q[3] for q in LOGIC)
planes, signals = [], []
for net in sorted(set(B.pin_net.values())):
    if net.startswith('unconnected-'): continue
    dom = domain(net) or 'logic'; last = net.split('/')[-1]
    if net == GND or last == 'GNDISO': ok = R.add_net(net, dom, (F, K), plane=G, halo=2.5); kind = planes
    elif last == 'VISO': ok = R.add_net(net, dom, (F, K), plane=P, halo=2.5); kind = planes
    elif dom != 'logic': ok = R.add_net(net, dom, (F, K), halo=3.0); kind = signals
    else:
        ok = R.add_net(net, 'logic', (F, P, K), halo=4.0); kind = signals
        if ok and not one_rect(R.nets[net]['bbox']):        # from one band to another: the way goes through the corridor
            x0, y0, x1b, y1b = R.nets[net]['bbox']; R.nets[net]['box'] = (x0 - 4.0, y0 - 4.0, XR, y1b + 4.0)
    if ok: kind.append(net)
span = lambda n: (R.nets[n]['bbox'][2] - R.nets[n]['bbox'][0]) + (R.nets[n]['bbox'][3] - R.nets[n]['bbox'][1])
R.order = sorted(signals, key=span) + planes                 # short nets first, then the long ones, then the vias to the planes
log('router: grid %d x %d, %d nets to join, %d nets with a plane (%d pads to tie)'
    % (R.nx, R.ny, len(signals), len(planes), sum(len(R.nets[n]['off']) for n in planes)))
t0 = time.time()
blocked, fights = R.negotiate(iters=int(E('ROUNDS', '150')), grow=float(E('GROW', '1.3')), pres_max=float(E('PMAX', '200')),
                              every=int(E('EVERY', '5')), hist_inc=float(E('HIST', '1.0')), rival_inc=float(E('RIVAL', '1.0')),
                              state_in=E('STATE_IN'), state_out=E('STATE_OUT'), redo_all=bool(E('REDO_ALL')),
                              via_cost=float(E('VIACOST', '24')), greed=float(E('GREED', '1.5')), log=log)
DRAWN = {t.m_Uuid.AsString() for t in b.GetTracks()}        # what is drawn by coordinates: the supplies
nt, nv = R.commit(lambda net, l, xa, ya, xb, yb: T(net, [(xa, ya), (xb, yb)], W, l), lambda net, x, y: V(net, x, y))
log('routed in %.0f s: %d tracks, %d vias - blocked: %s - still in a clash: %s' % (time.time() - t0, nt, nv, ' '.join(blocked) or 'none', ' '.join(fights) or 'none'))

# ------------------------------------------------------------------ 3. a supply line stops at its last branch
for t in OPEN:
    (xa, ya), (xb, yb) = ((q.x / NM, q.y / NM) for q in (t.GetStart(), t.GetEnd())); hw = t.GetWidth() / NM / 2
    Lg = math.hypot(xb - xa, yb - ya); ux, uy = (xb - xa) / Lg, (yb - ya) / Lg; me = t.m_Uuid.AsString(); last = 0.0
    pts = [(q.x / NM, q.y / NM, hw) for o in b.GetTracks() if o.GetNetCode() == t.GetNetCode() and o.m_Uuid.AsString() != me
           and (o.GetClass() == 'PCB_VIA' or o.GetLayer() == t.GetLayer()) for q in ((o.GetPosition(),) if o.GetClass() == 'PCB_VIA' else (o.GetStart(), o.GetEnd()))]
    pts += [(q.GetPosition().x / NM, q.GetPosition().y / NM, min(q.GetSize(pcbnew.F_Cu).x, q.GetSize(pcbnew.F_Cu).y) / NM / 2)
            for f in b.GetFootprints() for q in f.Pads() if q.GetNetCode() == t.GetNetCode() and q.IsOnLayer(t.GetLayer())]
    for x, y, r in pts:                                      # what joins the line: a track end, a via or a pad whose centre is in its copper
        along = (x - xa) * ux + (y - ya) * uy
        if 0.0 <= along <= Lg + r and abs((x - xa) * uy - (y - ya) * ux) <= r: last = max(last, min(along, Lg))   # + r: on its round end
    assert last > 0.0, 'a supply line that nothing joins'
    if last < Lg - 1e-6:
        t.SetEnd(V2(xa + ux * last, ya + uy * last)); log('supply line of %s cut back by %.2f mm' % (t.GetNetname(), Lg - last))
log('stubs taken out: %d' % drop_stubs(b, DRAWN))           # the last step of a way that ends in the copper of a supply line

# ------------------------------------------------------------------ 4. zones


def zone(l, net, pts, name, prio=0):
    z = pcbnew.ZONE(b); z.SetLayer(LAY[l]); z.SetNet(B.net(net)); z.SetZoneName(name); z.SetAssignedPriority(prio)
    z.SetLocalClearance(mm(0.15)); z.SetMinThickness(mm(0.127))            # two vias 0.9 mm apart leave a web of 0.15 mm
    z.SetPadConnection(pcbnew.ZONE_CONNECTION_THERMAL); z.SetThermalReliefGap(mm(0.25)); z.SetThermalReliefSpokeWidth(mm(0.5))
    z.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
    o = z.Outline(); o.NewOutline()
    for x, y in pts: o.Append(mm(x), mm(y))
    b.Add(z); return z


rect = lambda q: [(q[0], q[1]), (q[2], q[1]), (q[2], q[3]), (q[0], q[3])]
zone(G, GND, LOGIC_POLY, 'GND')
# The ground of In2 fills what the tracks leave. It is tied to the plane of In1 by the vias of the ground pads, not by
# the through-hole pins: those are on the plane of In1 already, and here the tracks would leave most of them one spoke.
zone(P, GND, LOGIC_POLY, 'GND_In2').SetPadConnection(pcbnew.ZONE_CONNECTION_NONE)
for name, box in ISLANDS.items():
    iso = '/' + name.replace(' ', '_') + '/'
    zone(G, iso + 'GNDISO', rect(box), name + ' GNDISO'); zone(P, iso + 'VISO', rect(box), name + ' VISO')
pcbnew.ZONE_FILLER(b).Fill(b.Zones())
B.title('pixfrog shield V2', 'study', '2026-11-20')
pcbnew.SaveBoard(out, b)
log('saved', out)
if blocked or fights: sys.exit('NOT FINISHED: the board is saved as it is, with nets blocked or still in a clash')
