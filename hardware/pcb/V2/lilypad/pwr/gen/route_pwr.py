# pixfrog lilypad PWR: the copper (KiCad 10 python, no GUI). Starts from the board placed by layout_pwr.py.
# usage: route_pwr.py placed.kicad_pcb netlist.xml out.kicad_pcb
# out.kicad_pcb goes next to the .kicad_pro that layout_pwr.py wrote: the rules and the net classes are in it.
# Environment, all optional: VERBOSE=1, ROUNDS (rounds of the negotiation, see gridroute4.py), STATE=prefix (the routes
# of each pass are saved in prefix.<pass> and a later run starts from them).
#
# Layers: F.Cu parts, signals, 48 V / In1.Cu ground plane / In2.Cu 48 V output, ground, some signals / B.Cu signals,
# earth, 48 V input under J1, 3.3 V of the RP2040, ground.
#  1. The core block (../../core) comes with its own copper: tracks, vias, 3.3 V zone.
#  2. The 48 V path is drawn by coordinates on F.Cu, in the order the current takes: J1 - F1 - (TVS, capacitors) - shunt
#     R5 - Q1 - J3. J1 is on the top edge: its 48 V pin is between the earth pin (in the corner) and the 0 V pin, so
#     the copper goes down from it and passes under the 0 V pin, on F.Cu and on B.Cu, the two joined by eight vias in
#     front of the fuse. The breaker U1 sits under the shunt and senses it by two tracks of its own (Kelvin), and so
#     does the current amplifier U2 above it. Gate and output sense of U1 run between U1 and the core block.
#  3. Earth is drawn by coordinates: a track round three sides of the board on B.Cu joins the four screws and the earth
#     pin of J1, which also goes straight to the screw next to it on F.Cu; each cable shield goes from its terminal to
#     its part (C1 and R1, R2) on F.Cu.
#  4. Everything else is routed by gridroute4.py in three passes, each with the width and clearance of its nets:
#     48 V nets, then RS-485 pairs and 3.3 V, then the signals and a via from each ground pad to the plane.
#  5. Zones: ground on the four layers, 48 V on F.Cu along its path, 48 V input on B.Cu and output on In2 as well.
import sys, os, math, shutil, time
HERE = os.path.dirname(os.path.abspath(__file__))
PCB = os.path.join(HERE, '..', '..', '..', '..')                                # hardware/pcb
sys.path[:0] = [os.path.join(PCB, 'V1', 'gen'), os.path.join(HERE, '..', '..', 'core'), os.path.join(PCB, 'V2', 'pixfrog_shield', 'gen')]
import numpy as np
import pcbnew
from boardlib import Board, V2, mm, NM
import core_block
from gridroute4 import Router, d_rect, d_seg, d_disc
from geom_pwr import *

src, netlist, out = sys.argv[1:4]
shutil.copy(src, out)
B = Board(out, netlist, 'pixfrog_lilypad_pwr.kicad_sch')
b = B.b
assert b.GetCopperLayerCount() == 4 and not list(b.GetTracks()), 'start from the board placed by layout_pwr.py'
LAY = (pcbnew.F_Cu, pcbnew.In1_Cu, pcbnew.In2_Cu, pcbnew.B_Cu)
F, G, P, K = 0, 1, 2, 3                                     # indices in LAY: front, ground plane, power and signals, back
E = os.environ.get
log = lambda *a: print(*a, flush=True)
FULL = {}                                                    # last part of a net name -> its full name
for n in sorted(set(B.pin_net.values())):
    assert FULL.setdefault(last(n), n) == n, 'two nets end in ' + last(n)
p = B.pad


def T(net, pts, w, l):
    for (x1, y1), (x2, y2) in zip(pts, pts[1:]):
        t = pcbnew.PCB_TRACK(b); t.SetLayer(LAY[l]); t.SetStart(V2(x1, y1)); t.SetEnd(V2(x2, y2)); t.SetWidth(mm(w)); t.SetNet(B.net(FULL.get(net, net))); b.Add(t)


def VIA(net, x, y, d=0.45, drill=0.2):
    v = pcbnew.PCB_VIA(b); v.SetPosition(V2(x, y)); v.SetViaType(pcbnew.VIATYPE_THROUGH); v.SetLayerPair(pcbnew.F_Cu, pcbnew.B_Cu)
    v.SetWidth(pcbnew.F_Cu, mm(d)); v.SetDrill(mm(drill)); v.SetNet(B.net(FULL.get(net, net))); b.Add(v)


rect = lambda x0, y0, x1, y1: [(x0, y0), (x1, y0), (x1, y1), (x0, y1)]

# ------------------------------------------------------------------ 1. the core block
blk = core_block.Block()
nt, nv = blk.copper(B, CORE_DX, CORE_DY)
CORE = set(blk.refs)
V33_BOX = [q[1:] for q in blk.zone_boxes(CORE_DX, CORE_DY)]              # no other track on B.Cu inside the 3.3 V zone
refs_of = {}
for (ref, pin), n in B.pin_net.items(): refs_of.setdefault(n, set()).add(ref)
INNER = {n for n, rs in refs_of.items() if rs <= CORE}                    # nets of the block alone: done
log('core block: %d parts, %d tracks, %d vias, %d nets of its own' % (len(CORE), nt, nv, len(INNER)))

# ------------------------------------------------------------------ 2. the 48 V path, on F.Cu
YS = AXIS + 0.2                                              # axis of the wide track between F1 and the shunt
j12, f11 = p('J1', '2'), p('F1', '1')
for l in (F, K):                                             # J1 to the fuse: down from the pin, then under the 0 V pin, on both sides
    T('48V_IN', [j12, (j12[0], AXIS), f11], 3.6, l)
for x in (f11[0] - 2.3, f11[0] - 4.1, f11[0] - 5.9, f11[0] - 7.7):       # B.Cu back to F.Cu in front of the fuse: 1.8 mm apart, so that
    for y in (AXIS - 1.0, AXIS + 1.0): VIA('48V_IN', x, y, 0.8, 0.4)      # the ground plane stays whole between them
(xa, _), (xb, yb) = p('F1', '2'), p('R5', '1')
T('48V_A', [(xa, YS), (xb, YS)], 2.4, F)                     # through pad 1 of D1, C3, C4, C5
for ref in ('D1', 'C3', 'C4', 'C5'):
    x, y = p(ref, '1'); assert abs(y - YS) < 0.4, ref
x7, y7 = p('R7', '1'); T('48V_A', [(x7, YS + 0.9), (x7, y7)], 0.3, F)   # top of the UVLO / OVLO divider
(xc, yc) = p('R5', '2'); qx, qy = PLACE['Q1'][:2]
T('48V_SNS', [(xc, yc), (qx - 4.0, yc)], 3.0, F)             # shunt to the tab of Q1
x4 = p('Q1', '7')[0]
T('48V_SNS', [(qx + 2.0, qy), (x4, qy)], 0.8, F)             # the short drain lead of Q1, tied to its tab
# Kelvin sensing of the shunt: U1 (VIN, SENSE) from below, U2 (IN+, IN-) from above, each to the inner side of a pad
xv, yv = p('U1', '2'); T('48V_A', [(xv, yv), (xv, AXIS + 1.0), (xv - 1.0, AXIS), (xb + 0.3, AXIS)], 0.2, F)
xs, ys = p('U1', '1'); T('48V_SNS', [(xs, ys), (xs, AXIS + 1.0), (xs + 1.0, AXIS), (xc - 0.3, AXIS)], 0.2, F)
x3, y3 = p('U2', '3'); xk = xb + 0.2625; T('48V_A', [(x3, y3), (x3, AXIS - 3.1), (xk, AXIS - 3.1 + x3 - xk), (xk, AXIS - 0.4)], 0.2, F)
x5, y5 = p('U2', '4'); xk = xc - 0.2625; T('48V_SNS', [(x5, y5), (x5, AXIS - 3.1), (xk, AXIS - 3.1 + xk - x5), (xk, AXIS - 0.4)], 0.2, F)
# gate: U1 - R6 - Q1, and the output sense of U1 to the far end of the source bar: side by side between U1 and the core
# block, then one each side of R6
XB = x4 + 3.55                                               # the bar that joins the five source leads
YG, YO = 18.6, 19.45
xg, yg = p('U1', '10'); g1 = p('Q1', '1'); r61, r62 = p('R6', '1'), p('R6', '2')
T('PROT_GATE', [(xg, yg), (xg, YG - 0.3), (xg + 0.3, YG), (r61[0] - 1.375 - (YG - r61[1]), YG), (r61[0] - 1.375, r61[1]), r61], 0.25, F)
T('PROT_G', [r62, (g1[0] - 1.45, r62[1]), (g1[0], r62[1] - 1.45), g1], 0.25, F)
xo, yo = p('U1', '9'); y2 = p('Q1', '2')[1]
T('48V_PROT', [(xo, yo), (xo, YO - 0.7), (xo + 0.7, YO), (XB - (YO - 18.0), YO), (XB, 18.0), (XB, y2)], 0.25, F)
for n in ('2', '3', '5', '6', '7'):
    x, y = p('Q1', n); T('48V_PROT', [(x, y), (XB, y)], 0.8, F)
T('48V_PROT', [(XB, p('Q1', '7')[1]), (XB, y2)], 1.6, F)
j32 = p('J3', '2'); YT = AXIS + 0.15
T('48V_PROT', [(XB + 1.2, YT), (91.8, YT)], 3.2, F); T('48V_PROT', [(91.8, YT), j32], 2.6, F)
for ref, w, ye in (('D2', 1.2, 11.0), ('R17', 0.4, 12.5), ('R42', 0.3, 12.8)):
    x, y = p(ref, '1'); T('48V_PROT', [(x, y), (x, ye)], w, F)
x, y = p('TP3', '1'); T('48V_PROT', [(x, y), (x, 8.2)], 0.4, F)
for x in (77.6, 79.4, 81.2, 83.0, 84.8):                     # F.Cu to the In2 copper of the output
    for y in (YT - 0.8, YT + 0.8): VIA('48V_PROT', x, y, 0.8, 0.4)

# ------------------------------------------------------------------ 3. earth
RING = [HOLES['H3'], (1.2, H - 4.0), (1.2, 4.0), HOLES['H1'], (4.0, 1.2), (W - 4.0, 1.2), HOLES['H2'], (W - 1.2, 4.0), (W - 1.2, H - 4.0), HOLES['H4']]
T('CHASSIS', RING, 0.6, K)
j13 = p('J1', '3'); T('CHASSIS', [(j13[0], 1.2), j13], 0.6, K)             # the earth pin, in the corner: to the belt,
T('CHASSIS', [j13, (j13[0] - 1.5, 4.0), (HOLES['H1'][0] + 2.0, 4.0)], 1.0, F)   # and straight into the pad of H1
c22, r32 = p('C2', '2'), p('R3', '2')                        # the 0 V to earth option (not fitted), next to the 0 V pin:
T('CHASSIS', [j13, (j13[0], 2.7), (j13[0] + 1.0, 1.7), (c22[0] - 1.3, 1.7), (c22[0] - 0.8, 2.2), c22], 0.6, F)   # earth comes along the top edge
T('CHASSIS', [r32, c22], 0.5, F)
c12 = p('C1', '2'); T('CHASSIS', [c12, (c12[0], 6.4)], 0.6, F)                                  # into the pad of H1
r22 = p('R2', '2'); T('CHASSIS', [r22, (r22[0], H - 1.4), (W - 6.4, H - 1.4), (W - 5.0, H - 2.8)], 0.6, F)   # into the pad of H4
j21, c11, r11 = p('J2', '1'), p('C1', '1'), p('R1', '1')     # the upstream shield: up from its terminal to C1 and to R1
T('SHIELD_A', [j21, (j21[0], c11[1] + j21[0] - c11[0]), c11], 0.5, F)
T('SHIELD_A', [(j21[0], c11[1] + j21[0] - c11[0]), (j21[0], r11[1] + r11[0] - j21[0]), r11], 0.5, F)
j41, r21 = p('J4', '1'), p('R2', '1')
T('SHIELD_B', [j41, (j41[0], r21[1] - 5.1), (j41[0] - 5.1, r21[1]), r21], 0.5, F)

# ------------------------------------------------------------------ zones of the 48 V (their rectangles are also what the router keeps away from)
IN = [(13.3, 3.3), (19.4, 3.3), (19.4, 7.2), (27.0, 7.2), (27.0, 11.6), (13.3, 11.6)]       # round the 0 V pin of J1
IN_R = [(13.3, 3.3, 19.4, 11.6), (19.4, 7.2, 27.0, 11.6)]
ZONES = [   # layer, net, outline, name, priority, rectangles that cover it
    (F, '48V_IN', IN, '48V_IN', 3, IN_R),
    (K, '48V_IN', IN, '48V_IN_B', 3, IN_R),
    (F, '48V_A', [(29.75, 7.3), (31.6, 7.3), (31.6, 5.35), (48.6, 5.35), (48.6, 10.9), (29.75, 10.9)], '48V_A', 3,
     [(29.75, 7.3, 31.6, 10.9), (31.6, 5.35, 48.6, 10.9)]),
    (F, '48V_SNS', [(53.05, 7.65), (57.6, 7.65), (57.6, 3.95), (67.3, 3.95), (67.3, 14.95), (57.6, 14.95), (57.6, 11.25), (53.05, 11.25)], '48V_SNS', 3,
     [(53.05, 7.65, 57.6, 11.25), (57.6, 3.95, 67.3, 14.95)]),
    (F, '48V_PROT', [(68.9, 2.2), (90.6, 2.2), (90.6, 8.4), (96.4, 8.4), (96.4, 13.4), (76.7, 13.4), (76.7, 12.55), (68.9, 12.55)],
     '48V_PROT', 3, [(68.9, 2.2, 90.6, 12.55), (76.7, 12.55, 96.4, 13.4), (90.6, 8.4, 96.4, 12.55)]),
    (P, '48V_PROT', rect(70.0, 2.2, 96.4, 13.4), '48V_PROT_In2', 1, [(70.0, 2.2, 96.4, 13.4)]),
]

# ------------------------------------------------------------------ 4. the router


def need(net):
    """Clearance the copper of a net asks from the copper of another."""
    c = netclass(net) if net else None
    return EARTH_CLR if c == 'EARTH' else HV_CLR if c in ('PWR_48V', 'HV') else 0.2 if c in ('RS485', 'PWR') else 0.15


FINE = []                                                    # courtyards where 48 V copper keeps the plain clearance: the rule
for ref in ('U1', 'U2', 'U3', 'Q1'):                         # "48V fine-pitch pins" of pixfrog_lilypad_pwr.kicad_dru
    f = B.fp[ref]; f.BuildCourtyardCaches(); q = f.GetCourtyard(pcbnew.F_CrtYd).BBox()
    FINE.append((q.GetLeft() / NM, q.GetTop() / NM, q.GetRight() / NM, q.GetBottom() / NM))


def outside_fine(dist):
    """The same shape, less what lies in one of the FINE courtyards."""
    def f(X, Y):
        d = dist(X, Y); inside = np.zeros(np.shape(d), bool)
        for x0, y0, x1, y1 in FINE: inside |= (X >= x0) & (X <= x1) & (Y >= y0) & (Y <= y1)
        return np.where(inside, 1e9, d)
    return f


class FineRouter(Router):
    """The router reads on each pad the clearance of its net class. In the FINE courtyards a 48 V pad keeps the plain
    clearance to its neighbours (stamp_extra gives it back its own outside the courtyard)."""
    fine = False

    def add_pad(self, pad):
        x, y = pad.GetPosition().x / NM, pad.GetPosition().y / NM
        self.fine = any(x0 <= x <= x1 and y0 <= y <= y1 for x0, y0, x1, y1 in FINE)
        Router.add_pad(self, pad); self.fine = False

    def copper(self, layers, dist, box, nid, extra=0.0):
        Router.copper(self, layers, dist, box, nid, 0.0 if self.fine else extra)


def stamp_extra(R, cl):
    """What asks for more than the clearance of this pass, drawn again in the maps of the router with its own."""
    hv = lambda net, dist: outside_fine(dist) if need(net) == HV_CLR else dist
    for f in b.GetFootprints():
        for pad in f.Pads():
            net = pad.GetNetname(); ex = need(net) - cl
            if not net or ex <= 1e-9: continue
            ls = [k for k, Lid in enumerate(LAY) if pad.IsOnLayer(Lid)]
            bb = pad.GetBoundingBox(); x, y = bb.GetCenter().x / NM, bb.GetCenter().y / NM; hx, hy = bb.GetWidth() / NM / 2, bb.GetHeight() / NM / 2
            if ls: R.copper(ls, hv(net, d_rect(x, y, hx, hy, 0.0)), (x - hx, y - hy, x + hx, y + hy), R.nid(net), ex)
    for t in b.GetTracks():
        net = t.GetNetname(); ex = need(net) - cl
        if ex <= 1e-9: continue
        if t.GetClass() == 'PCB_VIA':
            x, y = t.GetPosition().x / NM, t.GetPosition().y / NM; h = t.GetWidth(pcbnew.F_Cu) / NM / 2
            R.copper(range(4), d_disc(x, y, h), (x - h, y - h, x + h, y + h), R.nid(net), ex)
        else:
            (x1, y1), (x2, y2) = ((q.x / NM, q.y / NM) for q in (t.GetStart(), t.GetEnd())); h = t.GetWidth() / NM / 2
            R.copper((LAY.index(t.GetLayer()),), hv(net, d_seg(x1, y1, x2, y2, h)), (min(x1, x2) - h, min(y1, y2) - h, max(x1, x2) + h, max(y1, y2) + h), R.nid(net), ex)
    for l, net, _, _, _, rects in ZONES:
        for x0, y0, x1, y1 in rects:
            R.copper((l,), d_rect((x0 + x1) / 2, (y0 + y1) / 2, (x1 - x0) / 2, (y1 - y0) / 2, 0.0), (x0, y0, x1, y1), R.nid(FULL[net]), max(0.0, need(FULL[net]) - cl))


GRID0, PITCH = (49.95, 29.9), 0.1                           # the pads of the RP2040 (0.4 mm apart) are on the grid
LAYERS = (F, P, K)


def outside_core(R, net):
    """The pieces of a net that are not copper of the core block: the block is complete as it comes."""
    mine = set()
    for f in b.GetFootprints():
        if f.GetReference() in CORE: continue
        for pad in f.Pads():
            if pad.GetNetname() == net:
                j, i = R.cell(pad.GetPosition().x / NM, pad.GetPosition().y / NM)
                mine |= {(l, j, i) for l, Lid in enumerate(LAY) if pad.IsOnLayer(Lid)}
    core, rest = {}, []
    for g in R.groups(net):
        if mine & set(g): rest.append(g)
        else: core.update(g)
    return core, rest


def run(tag, nets, w, cl, vd, vdr, rounds):
    """nets: [(full name, kind)], kind 'net' (join every piece), 'rail' (join what is outside the core block to it),
    'plane' (a via to In1 for every pad outside the core block)."""
    R = FineRouter(b, LAY, (0.0, 0.0, W, H), GRID0, pitch=PITCH, w=w, clearance=cl, via_d=vd, via_drill=vdr, via_pitch=0.9, via_pad_gap=0.1)
    R.verbose = bool(E('VERBOSE'))
    R.load_board(); stamp_extra(R, cl)
    inside = R.field(d_rect(W / 2, H / 2, W / 2, H / 2, 0.0))               # < 0 inside the outline
    tr = np.zeros((4, R.ny, R.nx), bool)
    for l in LAYERS: tr[l] = inside <= -(EDGE + w / 2)
    tr[K] &= ~R.rects(V33_BOX, -(w / 2 + 0.2))
    R.domain('all', tr, inside <= -(EDGE + vd / 2))
    R.distance_graph('all', LAYERS)
    signals, planes = [], []
    for net, kind in nets:
        if kind == 'net': ok = R.add_net(net, 'all', LAYERS, halo=4.0); dest = signals
        elif kind == 'rail':
            core, rest = outside_core(R, net); ok = bool(rest) and R.add_net(net, 'all', LAYERS, halo=4.0, groups=[core] + rest); dest = signals
        else:
            core, rest = outside_core(R, net); ok = bool(rest) and R.add_net(net, 'all', (F, K), plane=G, halo=2.5, groups=rest); dest = planes
        if ok: dest.append(net)
    span = lambda n: (R.nets[n]['bbox'][2] - R.nets[n]['bbox'][0]) + (R.nets[n]['bbox'][3] - R.nets[n]['bbox'][1])
    if E('MAP') and FULL.get(E('MAP').split(',')[0]) in R.nets:   # MAP=NET,x0,y0,x1,y1 (last part of its name): what is open to that net on F.Cu, and stop
        net = FULL[E('MAP').split(',')[0]]; x0, y0, x1, y1 = (float(v) for v in E('MAP').split(',')[1:]); nid = R.nid(net)
        own = {(j, i) for l, j, i in R.nets[net]['cells'] if l == F}
        log('F.Cu for %s: . open  # closed  o own pad or track  (a column is %.2f mm; first column x = %.2f)' % (net, PITCH, R.X[R.cell(x0, y0)[1]]))
        for j in range(R.cell(x0, y0)[0], R.cell(x1, y1)[0] + 1):
            row = ''
            for i in range(R.cell(x0, y0)[1], R.cell(x1, y1)[1] + 1):
                o = R.occ_t[F, j, i]; row += 'o' if (j, i) in own else '.' if (o == -1 or o == nid) and tr[F, j, i] else '#'
            log('%7.2f %s' % (R.Y[j], row))
        sys.exit(0)
    R.order = sorted(signals, key=span) + planes
    if not R.order: log('%s: nothing to route' % tag); return [], []
    log('%s: grid %d x %d, %d nets to join, %d with a plane' % (tag, R.nx, R.ny, len(signals), len(planes)))
    t0 = time.time()
    st = E('STATE') and '%s.%s' % (E('STATE'), tag.split()[0])            # STATE=prefix: the routes of each pass are kept there, and taken from there
    blocked, fights = R.negotiate(iters=rounds, grow=1.3, pres_max=200.0, every=5, hist_inc=1.0, rival_inc=1.0, via_cost=24.0, greed=1.5, log=log,
                                  state_out=st, state_in=st if st and os.path.exists(st) else None)
    n_t, n_v = R.commit(lambda net, l, xa, ya, xb, yb: T(net, [(xa, ya), (xb, yb)], w, l), lambda net, x, y: VIA(net, x, y, vd, vdr))
    log('%s: %.0f s, %d tracks, %d vias - blocked: %s - still in a clash: %s' % (tag, time.time() - t0, n_t, n_v, ' '.join(blocked) or 'none', ' '.join(fights) or 'none'))
    return blocked, fights


todo = sorted(n for n in set(B.pin_net.values()) if not n.startswith('unconnected-') and n not in INNER)
DRAWN = {t.m_Uuid.AsString() for t in b.GetTracks()}             # the core block and what is drawn by coordinates
cls = lambda n: netclass(n)
ROUNDS = int(E('ROUNDS', '80'))
bad = []
bad += sum(run('48 V', [(n, 'net') for n in todo if cls(n) in ('PWR_48V', 'HV')], 0.3, 0.3, 0.6, 0.3, ROUNDS), [])
bad += sum(run('RS-485 and 3.3 V', [(n, 'net') for n in todo if cls(n) == 'RS485'] + [(FULL['+3V3'], 'rail')], 0.25, 0.2, 0.45, 0.2, ROUNDS), [])
rest = [n for n in todo if cls(n) not in ('PWR_48V', 'HV', 'RS485', 'EARTH', '3V3') and last(n) != 'GND']
bad += sum(run('signals and ground', [(n, 'net') for n in rest] + [(FULL['GND'], 'plane')], 0.15, 0.15, 0.45, 0.2, ROUNDS), [])



def drop_stubs():
    """Where two ways of a net meet half a cell apart the router leaves a track shorter than its width, both ends inside
    one other track of the net. It joins nothing more, and KiCad reports it as a dangling end: taken out. Only what
    the router drew: the core block and the tracks drawn by coordinates stay as they are."""
    segs = [t for t in b.GetTracks() if t.GetClass() != 'PCB_VIA']; gone = 0
    for t in segs:
        if t.m_Uuid.AsString() in DRAWN or t.GetLength() >= t.GetWidth(): continue
        for o in segs:
            if o is t or o.GetLayer() != t.GetLayer() or o.GetNetCode() != t.GetNetCode() or o.GetLength() < o.GetWidth(): continue
            a, c = o.GetStart(), o.GetEnd()
            if all(core_block._seg_dist(q.x, q.y, a.x, a.y, c.x, c.y) <= o.GetWidth() / 2 for q in (t.GetStart(), t.GetEnd())):
                b.Remove(t); gone += 1; break
    return gone


log('stubs taken out: %d' % drop_stubs())

# ------------------------------------------------------------------ 5. zones


def zone(l, net, pts, name, prio, clr, minw, solid):
    z = pcbnew.ZONE(b); z.SetLayer(LAY[l]); z.SetNet(B.net(FULL[net])); z.SetZoneName(name); z.SetAssignedPriority(prio)
    z.SetLocalClearance(mm(clr)); z.SetMinThickness(mm(minw))
    z.SetPadConnection(pcbnew.ZONE_CONNECTION_FULL if solid else pcbnew.ZONE_CONNECTION_THERMAL)
    z.SetThermalReliefGap(mm(0.25)); z.SetThermalReliefSpokeWidth(mm(0.4)); z.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
    o = z.Outline(); o.NewOutline()
    for x, y in pts: o.Append(mm(x), mm(y))
    b.Add(z); return z


for ref in TERMINALS:                                       # the terminal blocks carry the line current: no thermal relief
    for pad in B.fp[ref].Pads(): pad.SetLocalZoneConnection(pcbnew.ZONE_CONNECTION_FULL)
board = rect(0.0, 0.0, W, H)                                # ground: the settings of the LED line card (solid connections), so that
zone(G, 'GND', board, 'GND_In1', 0, 0.15, 0.10, True)        # the copper of the core block finds the same ground around it
zone(F, 'GND', board, 'GND_F', 0, 0.25, 0.25, True)
zone(K, 'GND', board, 'GND_B', 0, 0.25, 0.25, True)
zone(P, 'GND', board, 'GND_In2', 0, 0.15, 0.10, True)
for l, net, pts, name, prio, _ in ZONES: zone(l, net, pts, name, prio, 0.3, 0.25, True)
pcbnew.ZONE_FILLER(b).Fill(b.Zones())
B.title('pixfrog lilypad PWR', '', '2026-11-16')
pcbnew.SaveBoard(out, b)
log('saved', out)
if bad: sys.exit('NOT FINISHED: the board is saved as it is, with nets blocked or still in a clash: ' + ' '.join(sorted(set(bad))))
