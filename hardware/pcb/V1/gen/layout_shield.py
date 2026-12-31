# pixfrog shield V1.1: the board brought in line with the schematic, placed and routed (KiCad 10 python).
# usage: layout_shield.py board_in.kicad_pcb netlist.xml board_out.kicad_pcb workdir
#
# What moved from V1.0 (same outline, same J1, same J2..J9, same mounting holes):
#   - the DIP switches and the 249 ohm resistors are gone: 33 ohm in series on each of the 16 outputs;
#   - one low-capacitance unidirectional TVS (SD05, SOD-323) per output in place of the 16 SMAJ5.0CA;
#   - each buffer now serves four channels, clock and data (U1: CH5..CH8, U2: CH1..CH4), in the order of the connectors:
#     the 16 outputs reach their connector on the top copper without crossing, and the bottom copper under them is one
#     unbroken ground plane;
#   - a via to that plane at every ground pad; a ground pour on the top copper as well, stitched to the bottom one;
#   - +5V: 1 mm trunk, 10 uF beside each buffer, a JST XH input (J10) above J13;
#   - J13 is a JST XH 8 for the display (GND, 3V3, SCL, SDA, RES, DC, CS, BL), with the pull-up of GPIO36;
#   - 10 k pull-downs on the 16 inputs (four arrays under the buffers).
# Drawn by coordinates: the outputs, +5V, the grounds, a via at each buffer input. Left to the grid router of
# gridroute.py: the inputs from J1 to those vias, the display lines, +3V3; the bottom copper is closed to it everywhere
# but along J1, under the buffers and along J13.
import sys, os, subprocess, math
import pcbnew
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from boardlib import Board, F, Bk, mm, V2, NM
from gridroute import GridRouter

src, netlist, out, work = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
os.makedirs(work, exist_ok=True)
tmp = os.path.join(work, '_strip.kicad_pcb')
subprocess.run([sys.executable, os.path.join(HERE, 'strip_board.py'), src, netlist, tmp], check=True)
B = Board(tmp, netlist, 'PixFrog_Shield.kicad_sch')
b = B.b
nn = B.nn
GND, V5, V33 = 'GND', '+5V', '+3V3'

# ---------------------------------------------------------------- who is on which line (from the netlist)
def other(ref, net):
    """net on the other pin of a two-pin part"""
    a, c = nn(ref, '1'), nn(ref, '2')
    return c if a == net else a
by_net = {}
for (ref, pin), net in B.pin_net.items(): by_net.setdefault(net, []).append((ref, pin))
CONN_X = {'J%d' % (i + 1): 187.0 - 10.0 * i for i in range(1, 9)}      # J2 (CH1) x 177 .. J9 (CH8) x 107
LINES = {}                                                             # (U, k) -> dict of the output line of B_k
for u in ('U1', 'U2'):
    for k in range(8):
        bnet = nn(u, str(18 - k))
        r = [x for x, p in by_net[bnet] if x.startswith('R')][0]
        onet = other(r, bnet)
        d = [x for x, p in by_net[onet] if x.startswith('D')][0]
        j, jp = [(x, p) for x, p in by_net[onet] if x.startswith('J')][0]
        assert nn(d, '1') == onet and nn(d, '2') == GND and jp in ('1', '2'), (u, k, d, j, jp)
        xc = CONN_X[j]
        LINES[(u, k)] = dict(bnet=bnet, r=r, onet=onet, d=d, j=j, pin=jp, xc=xc, xd=xc + (1.9 if jp == '1' else -1.9))
for u in ('U1', 'U2'):
    xs = [LINES[(u, k)]['xd'] for k in range(8)]
    assert xs == sorted(xs), ('outputs of %s are not in connector order' % u, xs)

# ---------------------------------------------------------------- placement
XU = {'U1': 149.5, 'U2': 166.5}; YU = 101.4
YRN = 109.2
YR, YD = 90.6, 69.3
PLACE = {'U1': (XU['U1'], YU, 90), 'U2': (XU['U2'], YU, 90),
         'C1': (XU['U1'] - 4.6, 100.9, 270), 'C4': (XU['U1'] - 6.5, 100.9, 270),
         'C2': (XU['U2'] - 4.6, 100.9, 270), 'C5': (XU['U2'] - 6.5, 100.9, 270),
         'J13': (136.4, 87.9, 270), 'J10': (136.4, 79.4, 270), 'R33': (142.6, 106.6, 0), 'C3': (179.65, 76.0, 180),
         'H1': (136.0, 53.5, 0), 'H2': (185.0, 53.5, 0), 'H3': (185.0, 111.5, 0), 'H4': (136.0, 111.5, 0)}
XR = {}
for (u, k), L in LINES.items():
    XR[(u, k)] = XU[u] + 0.65 - 7.0 + 2.0 * k                         # resistor row centred on the eight B pins
    PLACE[L['r']] = (XR[(u, k)], YR, 90)                              # pad 1 (buffer side) below, pad 2 above
    if L['pin'] == '2':   PLACE[L['d']] = (L['xc'] - 2.95, YD, 180)   # clock: cathode on the line, anode outward
    elif L['xc'] > 176:   PLACE[L['d']] = (L['xc'] + 0.85, YD, 180)   # CH1 data: anode inward, the +5V trunk runs outside
    else:                 PLACE[L['d']] = (L['xc'] + 2.95, YD, 0)
for u, rn in (('U1', ('RN1', 'RN2')), ('U2', ('RN3', 'RN4'))):
    PLACE[rn[0]] = (XU[u] - 2.032, YRN, 90); PLACE[rn[1]] = (XU[u] + 2.032, YRN, 90)
B.sync(PLACE)
P = B.pad
for pad in B.fp['J1'].Pads():                                         # ground pins of J1: straight into the pours (the escape
    if pad.GetNetname() == GND: pad.SetLocalZoneConnection(pcbnew.ZONE_CONNECTION_FULL)   # tracks leave no room for spokes)
for u, rn in (('U1', ('RN1', 'RN2')), ('U2', ('RN3', 'RN4'))):
    for i, r in enumerate(rn):
        for j, pin in enumerate(('8', '7', '6', '5')):
            assert nn(r, pin) == nn(u, str(2 + 4 * i + j)), (r, pin)       # arrays in the order of the A pins
            assert nn(r, str(j + 1)) == GND
for ref in ('U1', 'U2'):
    assert nn(ref, '20') == V5 and nn(ref, '1') == V5 and nn(ref, '10') == GND and nn(ref, '19') == GND
assert nn('J10', '1') == V5 and nn('J10', '2') == GND and nn('J13', '1') == GND and nn('J13', '2') == V33
assert nn('J1', '2') == V5 and nn('J1', '4') == V5 and nn('J1', '1') == V33

# Mounting holes: bare holes, and no copper on either side under the screw head or the spacer (they are at the
# potential of the chassis, which is earth, not the ground of the board)
HOLES = [(B.fp[h].GetPosition().x / NM, B.fp[h].GetPosition().y / NM) for h in ('H1', 'H2', 'H3', 'H4')]
RHEAD = 3.3
for h in ('H1', 'H2', 'H3', 'H4'):
    assert not any(p.GetNetCode() for p in B.fp[h].Pads()), h + ' still has a pad on a net'
for hx, hy in HOLES:
    for layer in (F, Bk):
        ra = pcbnew.ZONE(b); ra.SetIsRuleArea(True); ra.SetLayer(layer); ra.SetZoneName('SCREW_HEAD')
        ra.SetDoNotAllowZoneFills(True); ra.SetDoNotAllowTracks(True); ra.SetDoNotAllowVias(True); ra.SetDoNotAllowPads(False); ra.SetDoNotAllowFootprints(False)
        o = ra.Outline(); o.NewOutline()
        for a in range(0, 360, 10): o.Append(mm(hx + RHEAD * math.cos(math.radians(a))), mm(hy + RHEAD * math.sin(math.radians(a))))
        b.Add(ra)

# ---------------------------------------------------------------- outputs, all on the top copper
W = 0.25
LANE = {}
for k in range(8):
    LANE[('U1', k)] = 76.85 - 0.493 * k                               # U1 fans to the left: leftmost connector, lowest lane
for k in range(6):
    LANE[('U2', k)] = 72.9 - 0.5 * k                                  # U2: six lines to the left ...
LANE[('U2', 7)], LANE[('U2', 6)] = 72.9, 72.4                         # ... two to the right
YTURN = 97.4
for (u, k), L in LINES.items():
    xp, yp = P(u, str(18 - k)); xr = XR[(u, k)]
    dx = xr - xp
    B.track(L['bnet'], [(xp, yp), (xp, YTURN), (xr, YTURN - abs(dx)), P(L['r'], '1')], W)      # buffer to its resistor
    yl = LANE[(u, k)]; xd = L['xd']; xj, yj = P(L['j'], L['pin'])
    B.track(L['onet'], [P(L['r'], '2'), (xr, yl), (xd, yl), (xd, yj), (xj, yj)], W)             # resistor, lane, TVS, connector
    xk, yk = P(L['d'], '1')
    assert abs(xk - xd) < 0.01, (L['d'], xk, xd)                      # the cathode sits on the line

# ---------------------------------------------------------------- ground vias
VIAS = []
def gvia(x, y): B.via(GND, x, y); VIAS.append((x, y))
def gstub(ref, num, x, y, w=0.3): B.track(GND, [P(ref, num), (x, y)], w); gvia(x, y)
anodes = sorted(P(L['d'], '2') for L in LINES.values())
i = 0
while i < len(anodes):                                                # one via between two neighbouring anodes, else one each
    x, y = anodes[i]
    if i + 1 < len(anodes) and abs(anodes[i + 1][0] - x - 2.0) < 0.05:
        B.track(GND, [(x, y), anodes[i + 1]], 0.3); gvia(x + 1.0, y); i += 2
    elif abs(x - 176.8) < 0.05:
        B.track(GND, [(x, y), (x, 67.2), P('J2', '3')], 0.3); i += 1     # CH1 data: straight to the ground pin of J2
    else:
        B.track(GND, [(x, y), (x - 1.0, y)], 0.3); gvia(x - 1.0, y); i += 1
# Ground of each buffer. The input tracks of the bottom copper run under and below the buffers and cut the plane
# there, so nothing relies on a via in that area: the capacitors, CE, GND and the pull-down row are tied together on the
# top copper and go up the right side of the buffer to a via on the unbroken part of the plane (y < 97).
for u, c100, c10, rna, rnb in (('U1', 'C1', 'C4', 'RN1', 'RN2'), ('U2', 'C2', 'C5', 'RN3', 'RN4')):
    xu = XU[u]; yrow = P(rna, '1')[1]
    xs = xu + 5.7
    B.track(GND, [(xu - 3.85, yrow), (xu + 3.95, yrow), (xs, yrow), (xs, 96.3)], 0.5); gvia(xs, 96.3)
    x10, y10 = P(u, '10'); B.track(GND, [(x10, y10), (xs, y10)], 0.4)
    x19, y19 = P(u, '19'); B.track(GND, [(x19, y19), (x19, 99.9), (x10 - 0.5, 102.9), (x10, 103.6)], 0.25)   # CE to GND, under the body
    xa, ya = P(c10, '2'); xc, yc = P(c100, '2')
    B.track(GND, [(xa, ya), (xc, ya), (xc, yrow), (xu - 3.85, yrow)], 0.4)
xc3, yc3 = P('C3', '2'); B.track(GND, [(xc3, yc3), (175.3, yc3)], 0.3); gvia(175.3, yc3)      # via on the unbroken plane

# ---------------------------------------------------------------- +5V: J1 pins 2 and 4, down the edge, along the bottom,
# up to each buffer and to J10
x2, y2 = P('J1', '2'); x4, y4 = P('J1', '4'); ym = (y2 + y4) / 2
B.track(V5, [(x2, y2), (x4, y4)], 0.8)
B.track(V5, [(x2, ym), (182.05, ym)], 0.4)                                      # two necks between pins of the inner row
B.track(V5, [(x4, y4), (x4, y4 + 1.27), (182.05, y4 + 1.27)], 0.4)
xj, yj = P('J10', '1')
B.track(V5, [(182.05, ym), (182.05, 104.5), (181.0, 105.55), (181.0, 112.8), (180.2, 113.6),
             (141.0, 113.6), (140.2, 112.8), (140.2, yj + 1.2), (139.0, yj), (xj, yj)], 1.0)
for u, c100, c10, xb in (('U1', 'C1', 'C4', 140.2), ('U2', 'C2', 'C5', 158.6)):
    xa, ya = P(c10, '1'); xc, yc = P(c100, '1'); x20, y20 = P(u, '20'); x1, y1 = P(u, '1')
    if u == 'U2': B.track(V5, [(xb, 113.6), (xb, ya + 0.5), (xb + 0.5, ya), (xa, ya)], 0.6)
    else:         B.track(V5, [(xb, ya), (xa, ya)], 0.6)
    B.track(V5, [(xa, ya), (xc, ya), (xc + 0.7, 99.3), (x20, 99.0)], 0.4)
    B.track(V5, [(x20, y20), (x1, y1)], 0.3)                                    # VCC to DIR, under the body

# ---------------------------------------------------------------- +3V3: pin 1 of J1 down to C3 on the top copper, left of
# the +5V trunk, then a via and the bottom copper to pin 17
XV3 = 180.95
x1, y1 = P('J1', '1'); x17, y17 = P('J1', '17'); xc, yc = P('C3', '1')
assert nn('J1', '17') == V33 and nn('C3', '1') == V33 and abs(xc - XV3) < 0.45
B.track(V33, [(x1, y1), (XV3 + 0.65, y1), (XV3, y1 + 0.65), (XV3, yc), (XV3, y17)], 0.4)
B.via(V33, XV3, y17)
B.track(V33, [(XV3, y17), (x17, y17)], 0.4, Bk)

# ---------------------------------------------------------------- inputs: buffer pin, fan-out to a row of vias 1.016 mm
# apart (the tracks from J1 reach them on the bottom copper, from above or from below), then the pull-down
YVIA = 106.6; FAN = []
for u, rn in (('U1', ('RN1', 'RN2')), ('U2', ('RN3', 'RN4'))):
    for i, r in enumerate(rn):
        for j, pin in enumerate(('8', '7', '6', '5')):
            k = 4 * i + j
            xa, ya = P(u, str(2 + k)); xr, yr = P(r, pin); net = nn(r, pin); xv = XU[u] + 1.016 * (k - 3.5)
            B.track(net, [(xa, ya), (xa, 105.2), (xv, 105.2 + abs(xv - xa)), (xv, YVIA), (xv, 107.2), (xr, 107.2 + abs(xr - xv)), (xr, yr)], 0.2)
            FAN.append((B.via(net, xv, YVIA), xv))

def arc(cx, cy, r, a0, a1, n=6):
    return [(cx + r * math.cos(math.radians(a0 + (a1 - a0) * i / n)), cy + r * math.sin(math.radians(a0 + (a1 - a0) * i / n))) for i in range(n + 1)]
def outline(d):
    return (arc(103, 53, 3 - d, 180, 270) + arc(185.5, 53, 3 - d, 270, 360) + arc(185.5, 112, 3 - d, 0, 90) +
            arc(135.5, 112, 3 - d, 90, 180) + arc(129.5, 80.5, 3 + d, 0, -90) + arc(103, 74.5, 3 - d, 90, 180))
# ---------------------------------------------------------------- the rest: grid router
# Bottom copper closed to it under the outputs, down to the top pins of the buffers and east to 1.7 mm beyond the two
# outputs of CH1. Open: along J1, under and below the buffers, along J13. On the top copper the same tracks keep
# 0.6 mm away from the outputs of CH1.
NO_B = [(100.2, 50.2), (176.0, 50.2), (176.0, 93.2), (172.2, 97.0), (141.2, 97.0), (141.2, 77.6), (100.2, 77.6)]
NO_F = [(172.3, 73.6), (175.0, 73.6), (175.0, 92.6), (172.3, 95.3)]
R = GridRouter(B, (133.0, 55.0, 188.5, 115.0), P('J1', '1'))
R.verbose = bool(os.environ.get('VERBOSE'))
R.load_board()
R.keep_inside(outline(0.5 + 0.125 + 0.1), outline(0.5 + 0.3 + 0.1))
R.close(NO_B, Bk); R.close(NO_F, F)
for hx, hy in HOLES: R.block_disc(hx, hy, RHEAD)
# Every track leaves J1 on the bottom copper and turns down towards the buffers: the pins are taken from the bottom of
# J1 upwards, so that each new track runs outside the ones already there and closes nobody in.
key = {}                                                               # net -> (row of its pin on J1, inner row last)
for pad in B.fp['J1'].Pads():
    n = int(pad.GetNumber()); key[pad.GetNetname()] = (-((n - 1) // 2), n % 2)      # +3V3: its last pin, 17
todo = [nn('U1', str(2 + k)) for k in range(8)] + [nn('U2', str(2 + k)) for k in range(8)] + [nn('J13', str(k)) for k in range(3, 9)] + [V33]
todo.sort(key=lambda n: key[n])
assert len(R.groups(V5)) == 1, '+5V is not in one piece'
open_nets = [n for n in sorted(set(B.pin_net.values())) if n != GND and n not in todo and len(R.groups(n)) > 1]
assert not open_nets, open_nets
E = os.environ.get                                                     # settings of the negotiation that closed the board
failed = R.negotiate(todo, iters=int(E('ROUNDS', '80')), grow=float(E('GROW', '1.3')), pres_max=float(E('PMAX', '60')),
                     every=int(E('EVERY', '4')), hist_inc=float(E('HIST', '0.4')), via_cost=float(E('VIACOST', '24')))
# Ground of J1. The input tracks leave J1 towards the west and cut both pours along it, and the mounting holes no
# longer tie anything: the ground pins get their own tracks to copper that sits on the unbroken plane (a ground via
# under the outputs, the ground pin of an output connector), found around the tracks just routed. A pin that the
# signals have closed in on both layers goes back into the negotiation, for a track to any other ground pin of J1:
# the signals around it are routed again until it has its way out.
def inside(pts, x, y):
    n = False
    for (x1, y1), (x2, y2) in zip(pts, pts[1:] + pts[:1]):
        if (y1 > y) != (y2 > y) and x < x1 + (y - y1) * (x2 - x1) / (y2 - y1): n = not n
    return n
gnd = {n: P('J1', str(n)) for n in range(1, 41) if nn('J1', str(n)) == GND}
ANCHORS = [v for v in VIAS if inside(NO_B, *v)] + [P(j, '3') for j in CONN_X]
linked = []
for go in range(4):
    if failed: break
    left = R.try_tie(GND, ANCHORS, list(gnd.values()))
    alone = [n for n, p in gnd.items() if p in left]
    if not alone: break
    more = [n for n in alone if n not in linked]
    print('ground pins of J1 closed in:', alone, '- back into the negotiation:', more)
    if not more: break
    linked += more
    failed = R.negotiate(todo, iters=int(E('ROUNDS2', '40')), hist_inc=float(E('HIST', '0.4')), via_cost=float(E('VIACOST', '24')), resume=True,
                         links=[('GND/J1.%d' % n, GND, [[gnd[n]], [p for m, p in gnd.items() if m != n]]) for n in more])
print('grid router: %d tracks, %d vias - left open: %s' % (sum(it[1] == 't' for it in R.out), sum(it[1] == 'v' for it in R.out), ', '.join(failed) or 'none'))
ends = {(round(it[k], 3), round(it[k + 1], 3)) for it in R.out if it[1] == 't' and it[2] == 1 for k in (3, 5)}     # bottom copper
idle = [v for v, xv in FAN if (round(xv, 3), round(YVIA, 3)) not in ends]         # input vias the tracks did not use
R.commit(); R.fix()
n0 = len(R.out)
alone = R.tie(GND, ANCHORS, list(gnd.values()))
print('ground of J1: %d tracks, %d vias - pins left to the pours alone: %s' % (sum(it[1] == 't' for it in R.out[n0:]), sum(it[1] == 'v' for it in R.out[n0:]),
      ', '.join('(%.2f, %.2f)' % p for p in alone) or 'none'))
R.commit()
# ---------------------------------------------------------------- pours: the bottom plane stays, a top pour joins it
for j, xc in CONN_X.items():                                           # no top pour on the pin column of an output connector:
    ra = pcbnew.ZONE(b); ra.SetIsRuleArea(True); ra.SetLayer(F); ra.SetZoneName('NO_TOP_POUR')   # its ground pin is on the plane
    ra.SetDoNotAllowZoneFills(True); ra.SetDoNotAllowTracks(False); ra.SetDoNotAllowVias(False); ra.SetDoNotAllowPads(False); ra.SetDoNotAllowFootprints(False)
    o = ra.Outline(); o.NewOutline()
    for x, y in ((xc - 1.5, 58.6), (xc + 1.5, 58.6), (xc + 1.5, 66.6), (xc - 1.5, 66.6)): o.Append(mm(x), mm(y))
    b.Add(ra)
zf = B.zone(F, GND, [(100.0, 50.0), (188.5, 50.0), (188.5, 115.0), (132.5, 115.0), (132.5, 77.5), (100.0, 77.5)], 'GND_F',
            clearance=0.2, min_w=0.2, gap=0.5, spoke=0.5)                      # same settings as the bottom plane of V1.0
zb = [z for z in b.Zones() if z.GetLayer() == Bk and not z.GetIsRuleArea()][0]
zb.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
filler = pcbnew.ZONE_FILLER(b); filler.Fill(b.Zones())
# stitching, where the bottom plane is whole (not along J1, not under the buffers): a via wherever both pours are
# solid over a 0.55 mm disc, on a 4 mm grid
def solid(x, y):
    pts = [(x, y)] + [(x + 0.55 * math.cos(a * math.pi / 4), y + 0.55 * math.sin(a * math.pi / 4)) for a in range(8)]
    return all(z.HitTestFilledArea(z.GetLayer(), V2(px, py), 0) for z in (zf, zb) for px, py in pts)
nst = 0
PLANE = [(100.2, 50.2), (175.4, 50.2), (175.4, 93.0), (172.0, 96.4), (141.8, 96.4), (141.8, 77.0), (100.2, 77.0)]   # NO_B, 0.6 mm in
for i in range(23):
    for j in range(17):
        x, y = 102.0 + 4.0 * i, 52.0 + 4.0 * j
        if inside(PLANE, x, y) and all(abs(x - vx) > 1.5 or abs(y - vy) > 1.5 for vx, vy in VIAS) and all(math.hypot(x - hx, y - hy) > 4.6 for hx, hy in HOLES) and solid(x, y):
            gvia(x, y); nst += 1
print('stitching vias', nst)

# ---------------------------------------------------------------- silkscreen
OLD = {'GND', '45', '36', '27', '21', '20', '6', '0', '+3V3', 'DataA', 'DataB', 'on=R//R'}
for d in list(b.GetDrawings()):
    if d.GetClass() == 'PCB_TEXT' and d.GetLayer() == pcbnew.F_SilkS:
        if d.GetText() in OLD: b.Remove(d)
        elif d.GetText().startswith('V1'): d.SetText('V1.1'); d.SetTextThickness(mm(0.15))
def label(s, x, y, size=0.8):
    t = B.text(s, x, y, size); t.SetHorizJustify(pcbnew.GR_TEXT_H_ALIGN_LEFT); return t
for i, s in enumerate(('GND', '3V3', 'SCL', 'SDA', 'RES', 'DC', 'CS', 'BL')):
    label(s, 139.75, P('J13', str(i + 1))[1])
label('5V', 139.75, P('J10', '1')[1] - 0.6); label('GND', 139.75, P('J10', '2')[1] + 0.6)
# CH5 had no name in V1.0: a mounting hole is where it would go. It goes to the left of the screw head.
assert not any(d.GetClass() == 'PCB_TEXT' and d.GetText() == 'CH5' for d in b.GetDrawings())
B.text('CH5', 132.2, 56.5, 1.0)
for v in idle: b.Remove(v)                                             # last: pcbnew and removals
print('input vias removed (input reached on the top copper):', len(idle))
B.title('pixfrog shield', 'V1.1', '2026-11-11')
B.save(out)
print('saved', out, '-', len(b.GetFootprints()), 'footprints -', len(VIAS), 'scripted ground vias')
