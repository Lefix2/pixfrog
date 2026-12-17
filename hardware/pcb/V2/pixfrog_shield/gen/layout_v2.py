# pixfrog shield V2: board outline, four copper layers, design rules and placement, by coordinates (KiCad 10 python,
# no GUI). No copper is drawn here: route_v2.py does it.
# usage: layout_v2.py empty.kicad_pcb netlist.xml out.kicad_pcb        netlist: kicad-cli sch export netlist --format kicadxml
# out.kicad_pcb must be in a folder that holds the project (.kicad_pro, fp-lib-table, lib/): the rules go to its .kicad_pro.
#
# What does not move from the V1 shield: the left and right edges (x = 100 and 188.5), the four screws, the 2x20 socket.
# The eight outputs sit between the two rows of screws, in two columns of four around a field of eight connectors.
# An output is an isolated island (a band 6.2 mm deep) on one side of a barrier line, the 3.3 V logic on the other
# side; the DC/DC, the isolator, the optocoupler and the relay straddle that line. Two outputs face each other across a
# shared band of logic, and every band opens on the corridor that runs along the 2x20 socket: all the logic of the
# board goes through it. Each part is told what it is by its value and its nets, not by its reference: annotating the
# schematic again changes nothing here.
import sys, os, re, math, collections, shutil
HERE = os.path.dirname(os.path.abspath(__file__))
for d in (os.path.join(HERE, '..', '..', '..', 'V1', 'gen'), os.path.join(HERE, '..', '..', 'pixfrog_v1_gen')):   # boardlib.py: in the
    if os.path.isdir(d): sys.path.insert(0, d)                                                                 # repo, in the working copy
import pcbnew
from boardlib import Board, V2, mm, NM
from geom_v2 import *

src, netlist, out = sys.argv[1:4]
shutil.copy(src, out)                                       # the board is loaded from the project folder: its settings come with it
PROJLIB = os.path.join(os.path.dirname(os.path.abspath(out)), 'lib')


class Board2(Board):
    def place(self, ref, x=None, y=None, rot=None, back=False, show_ref=False):
        lib, name = self.comps[ref]['footprint'].split(':')
        if ref not in self.fp and os.path.isdir(os.path.join(PROJLIB, lib + '.pretty')):       # a footprint of the project library
            fp = self.io.FootprintLoad(os.path.join(PROJLIB, lib + '.pretty'), name)
            assert fp is not None, 'footprint not found: ' + self.comps[ref]['footprint']
            fp.SetFPID(pcbnew.LIB_ID(lib, name)); self.b.Add(fp); fp.SetPosition(V2(x, y))
            if back: fp.Flip(fp.GetPosition(), pcbnew.FLIP_DIRECTION_TOP_BOTTOM)
            fp.SetOrientationDegrees(rot or 0); fp.Reference().SetVisible(show_ref); fp.Value().SetVisible(False)
            self.fp[ref] = fp
            return Board.place(self, ref)
        return Board.place(self, ref, x, y, rot, back, show_ref)


B = Board2(out, netlist, 'pixfrog_shield_v2.kicad_sch')
assert not B.fp, 'start from the empty board (gen/empty.kicad_pcb), not from a placed one'
SHEETFILE = lambda name: 'pixfrog_shield_v2.kicad_sch' if name == '/' else 'dmx_in.kicad_sch' if 'DMX' in name else 'channel.kicad_sch'
b = B.b

# ------------------------------------------------------------------ four layers, rules, one netclass per isolated side
# Stack: F.Cu signals and parts / In1.Cu ground planes (logic ground, and the isolated ground of each island) /
# In2.Cu long runs of the logic, supplies, and the isolated 5 V plane of each island / B.Cu signals and parts.
b.SetCopperLayerCount(4)
ls = b.GetEnabledLayers(); ls.AddLayer(pcbnew.In1_Cu); ls.AddLayer(pcbnew.In2_Cu); b.SetEnabledLayers(ls)
bds = b.GetDesignSettings()
bds.m_MinClearance = mm(0.15); bds.m_TrackMinWidth = mm(0.15); bds.m_ViasMinSize = mm(0.45); bds.m_MinThroughDrill = mm(0.2)
bds.m_ViasMinAnnularWidth = mm(0.1); bds.m_HoleClearance = mm(0.25); bds.m_HoleToHoleMin = mm(0.25); bds.m_CopperEdgeClearance = mm(EDGE)
ns = bds.m_NetSettings
ns.ClearNetclasses(); ns.ClearNetclassPatternAssignments()


def rules(nc):
    nc.SetClearance(mm(0.15)); nc.SetTrackWidth(mm(0.15)); nc.SetViaDiameter(mm(0.45)); nc.SetViaDrill(mm(0.2))


rules(ns.GetDefaultNetclass())
doms = collections.defaultdict(list)
for name in sorted(set(B.pin_net.values())):
    if domain(name): doms[domain(name)].append(name)
for dom in sorted(doms):                                    # pixfrog_shield_v2.kicad_dru keeps two different classes 1 mm apart
    nc = pcbnew.NETCLASS(netclass(dom)); rules(nc); ns.SetNetclass(netclass(dom), nc)
    for name in doms[dom]: ns.SetNetclassPatternAssignment(name, netclass(dom))
assert len(doms) == 9, sorted(doms)

placed, labels = {}, []
islands = {}                                                # the rectangle each port was placed in (pads are checked against it)


def cbox(fp):
    fp.BuildCourtyardCaches()
    cy = fp.GetCourtyard(pcbnew.B_CrtYd if fp.IsFlipped() else pcbnew.F_CrtYd)
    bb = cy.BBox() if cy.OutlineCount() else fp.GetBoundingBox(False)
    return bb.GetLeft() / NM, bb.GetTop() / NM, bb.GetRight() / NM, bb.GetBottom() / NM


def put(ref, cx, cy, rot=0, back=False, show=False, origin=False):
    """Place ref with the centre of its courtyard at (cx, cy); origin=True places its own origin there instead."""
    fp = B.place(ref, cx, cy, rot, back, show_ref=show)
    if not origin:
        l, t, r, bb = cbox(fp); p = fp.GetPosition()
        fp.SetPosition(pcbnew.VECTOR2I(p.x + mm(cx - (l + r) / 2), p.y + mm(cy - (t + bb) / 2)))
    fp.SetSheetfile(SHEETFILE(B.comps[ref]['sheetname']))
    placed[ref] = fp
    return fp


def turn(ref, cx, cy, angles, pad, towards, back=False, show=False):
    """Same, with the one of `angles` that brings pad `pad` nearest to the point `towards`."""
    best = None
    for a in angles:
        put(ref, cx, cy, a, back, show)
        x, y = B.pad(ref, pad); d = math.hypot(x - towards[0], y - towards[1])
        if best is None or d < best[0]: best = (d, a)
    return put(ref, cx, cy, best[1], back, show)


def nat(r): return (re.sub(r'\d', '', r), int(re.sub(r'\D', '', r) or 0))


def roles(sheet):
    """What each part of a port sheet is, from its value and its nets."""
    val = collections.defaultdict(list)
    for r in sorted((r for r, c in B.comps.items() if c['sheetname'] == sheet), key=nat): val[B.comps[r]['value']].append(r)
    nets = lambda r: {B.pin_net.get((r, p), '').split('/')[-1] for p in ('1', '2')}
    R = {}

    def take(role, value, test=None):
        got = [r for r in val[value] if test is None or test(r)]
        assert got, '%s: no %s (%s)' % (sheet, role, value)
        R[role] = got[0]; val[value].remove(got[0])
    take('PS', 'B0505S-1WR3'); take('ISO', 'CA-IS3741LW')
    take('J', 'DMX_IN' if 'DMX' in sheet else 'OUT')
    take('C_IN', '10uF', lambda r: '+5V' in nets(r)); take('C_OUT', '10uF', lambda r: 'VISO' in nets(r))
    take('C_ISO1', '100nF', lambda r: '+3V3' in nets(r)); take('C_ISO2', '100nF', lambda r: 'VISO' in nets(r))
    take('C_XP', '100nF', lambda r: 'VISO' in nets(r))
    take('R_LOAD', '330', lambda r: nets(r) == {'VISO', 'GNDISO'}); take('R_RET', '100')
    # XP: the transceiver of the pair (the one whose receiver is read). On an output it also drives DATA in TTL, and
    # XD drives CLOCK. DP, DM: the 0 ohm of pin 3 (CLOCK or D+) and of pin 2 (DATA or D-).
    if 'DMX' in sheet:
        take('XP', 'THVD2450DR'); take('TVS', 'SM712'); take('R_TERM', '120'); take('JP', 'TERM')
    else:
        take('XP', 'THVD2450DR', lambda r: B.pin_net[(r, '1')].endswith('RO_I')); take('XD', 'THVD2450DR')
        take('K', 'TLP172AM'); take('OPTO', 'EL357N'); take('OR', '74LVC1G332'); take('INV', '74LVC2G04')
        take('C_XD', '100nF', lambda r: 'VISO' in nets(r)); take('C_GATE', '100nF', lambda r: '+3V3' in nets(r))
        take('R_K', '330', lambda r: '+3V3' in nets(r)); take('R_OPTO', '330', lambda r: 'LED2' in nets(r))
        take('R_DE2', '10k'); take('R_DP', '0', lambda r: 'DRV_DP' in nets(r)); take('R_DM', '0', lambda r: 'DRV_DM' in nets(r))
    left = [r for v in val.values() for r in v]
    assert not left, '%s: parts with no place: %s' % (sheet, left)
    return R


def port(R, name, col, yc, d, xj):
    """One isolated port. col: 0 = drawn from the left edge, 1 = mirrored. yc: barrier line. d: side of the island.
    xj: centre of the connector, in left-column coordinates."""
    X = (lambda x: x) if col == 0 else (lambda x: 2 * XM - x)
    Y = lambda v: yc + d * v                                   # v: distance from the line, positive into the island
    far = lambda x: (X(x), Y(9))
    # ---- on the line, component side: DC/DC, isolator, then optocoupler and relay next to the connector
    turn(R['PS'], X(103.945), yc, (0, 180), '4', far(103.945))
    turn(R['ISO'], X(112.94), yc, (90, 270), '16', far(112.94))
    if 'K' in R:
        turn(R['OPTO'], X(120.69), yc, (90, 270), '4', far(120.69))
        turn(R['K'], X(125.09), yc, (90, 270), '6', far(125.09))
        for k, x in (('R_DM', 120.69), ('R_DP', 125.09)):                             # the two 0 ohm, where they can be reached:
            turn(R[k], X(x), Y(5.22), (0, 180), '2', (X(xj), Y(5.22)))                # the pad of the line on the connector's side
    jy = yc - 2.42 if d < 0 else yc + 2.08                                            # pads 1.9 or 2.6 mm from the line: the body is not symmetric
    put(R['J'], X(xj), jy, 180)
    labels.append((name, X(xj), jy + 0.52 + (3.1 if d < 0 else -4.15)))
    # ---- solder side of the island: the transceivers and their capacitors. The transceiver of the pair is under the
    # isolator, which carries its three lines; the CLOCK one is under the optocoupler that enables it and the relay
    turn(R['XP'], X(111.24), Y(3.3), (0, 180), '6', (X(xj), Y(3.3)), back=True)
    put(R['C_ISO2'], X(115.92), Y(3.0), 90, back=True); put(R['C_XP'], X(117.63), Y(3.0), 90, back=True)
    if 'XD' in R:
        turn(R['XD'], X(122.36), Y(3.3), (0, 180), '6', (X(xj), Y(3.3)), back=True)
        put(R['C_XD'], X(127.04), Y(3.0), 90, back=True); put(R['R_DE2'], X(128.65), Y(3.0), 90, back=True)
    else:
        put(R['TVS'], X(129.7), Y(3.1), 0, back=True)                                 # between pin 1 of the connector and the screw
        put(R['JP'], X(131.0), Y(3.2), 90)                                            # the termination jumper stays on the component side
        put(R['R_TERM'], X(123.0), Y(4.7), 0, back=True)                              # its resistor, under the pins of the connector
    # ---- beside the pins of the DC/DC, solder side: its two capacitors and its minimum load
    l, t, r, bb = cbox(placed[R['PS']]); px = B.pad(R['PS'], '4')[0]
    lo = l + 0.15 if px - l > r - px else px + 1.05
    # pad 1 of each looks at the island: the 5 V pad of the input capacitor is the one next to pin 2 of the DC/DC, the
    # isolated 5 V pads of the output capacitor and of the load are in line with pin 4 (route_v2.py joins them)
    turn(R['C_OUT'], lo + 1.02, Y(3.0), (90, 270), '1', far(lo + 1.02), back=True)
    turn(R['R_LOAD'], lo + 2.97, Y(3.0), (90, 270), '1', far(lo + 2.97), back=True)
    turn(R['C_IN'], lo + 1.02, Y(-2.75), (90, 270), '1', far(lo + 1.02), back=True)
    # ---- logic side of the line, solder side
    put(R['C_ISO1'], X(110.0), Y(-1.75), 0, back=True); put(R['R_RET'], X(115.9), Y(-1.75), 0, back=True)
    if 'K' in R:
        put(R['R_OPTO'], X(120.69), Y(-1.75), 0, back=True); put(R['R_K'], X(125.09), Y(-1.75), 0, back=True)
        gy = yc + 3.85 if d < 0 else yc - 4.65                                        # the two gates, between the connectors of the two rows
        put(R['OR'], X(130.3), gy); put(R['INV'], X(135.3), gy); put(R['C_GATE'], X(132.8), gy, 0, back=True)
    islands[name] = ISLANDS[name]


# ------------------------------------------------------------------ the eight outputs and the DMX512 input
for (col, row), n in sorted(CHAN.items(), key=lambda kv: -kv[1]):
    port(roles('/CH%d/' % n), 'CH%d' % n, col, YC[row], DIR[row], 133.1)
port(roles('/DMX_IN/'), 'DMX IN', 0, YDMX, +1, XJ_DMX)

# ------------------------------------------------------------------ what does not move
for ref, (x, y) in HOLES.items(): put(ref, x, y, origin=True)
put('J1', 183.69, 58.37, 180, back=True, origin=True)
want = {'1': (183.69, 58.37), '2': (186.23, 58.37), '39': (183.69, 106.63), '40': (186.23, 106.63)}
for num, xy in want.items():
    got = B.pad('J1', num)
    assert abs(got[0] - xy[0]) < 0.01 and abs(got[1] - xy[1]) < 0.01, 'J1 pad %s at %s, V1 has it at %s' % (num, got, xy)

# ------------------------------------------------------------------ top band
# On the edge, left to right: the spare lines of U2 (J15), the encoder (J14) and the display (J13), the outer sides of
# the three on one line. The header J15 is the lower of the three, so the two expanders go under it, where there is room
# around their pins: U2 on the left, its spare lines up to J15, then U1 and the pull-downs of its sixteen lines, which
# then run east to the mouth of the corridor and down to the outputs. Under the display connector: the status LED.
turn('J15', 141.26, 43.96, (90, 270), '10', (100.0, 43.96))  # pin 1 (+3V3) towards the encoder, pin 10 (GND) above the DMX512 input
turn('J14', 158.6, 44.54, (0, 180), '1', (158.6, 60.0))      # encoder (I2C), vertical: contacts on the lower side, as the pins of J13
put('R1', 158.6, 44.6, 90, back=True); put('R2', 160.4, 44.6, 90, back=True)      # I2C pull-ups, under it
put('J13', 174.75, 45.52, 180)                               # display
turn('U2', 144.4, 51.7, (90, 270), '16', (144.4, 40.0))      # P10..P17 look at J15
put('RN9', 144.4, 51.7, 0, back=True)                        # under U2: the four version straps,
put('R5', 173.5, 48.5, 0, back=True); put('R6', 168.5, 48.5, 0, back=True)          # pull-downs of the display reset and chip select, next to pins 5 and 7 of J13
turn('U1', 154.3, 51.7, (90, 270), '5', (154.3, 40.0))       # P00..P07 (RS485_n) above, P10..P17 (TXEN1_n) below
for k in range(4):                                           # their pull-downs, east of U1: RN5, RN6 above, RN7, RN8 below
    turn('RN%d' % (5 + k), 160.3 + 3.3 * (k % 2), 50.9 + 4.0 * (k // 2), (0, 180), '8', (154.3, 50.9 + 4.0 * (k // 2)))
for u, c in (('U1', 'C1'), ('U2', 'C2')):                    # decoupling: on the solder side, at the corner of pin 24
    x24, y24 = B.pad(u, '24'); yu = cbox(placed[u]); up = y24 < (yu[1] + yu[3]) / 2
    put(c, x24 + (0.6 if x24 < (yu[0] + yu[2]) / 2 else -0.6), y24 + (-1.4 if up else 1.4), 0, back=True)
put('C3', 155.7, 44.6, 0, back=True)                         # 10 uF of the 3.3 V, next to pin 1 of J15 and to J14
put('R3', 163.3, 47.4, 0, back=True)                         # backlight pull-up, next to pin 8 of J13
put('D1', 166.3, 51.2, 90); put('R8', 166.3, 54.6, 90)       # status LED

# ------------------------------------------------------------------ bottom band: 5 V in, the pull-ups of the data lines next
# to the corridor they come down, and the series resistor of the clock as close to its pin of the 2x20 socket as it can be
# The devkit has a 2x2 pin header under x 139.4..144.5, y 108.9..114 (Fusion assembly: its pins end 2.7 mm under the
# shield). Nothing with pins goes above it: the 5 V connector sits 3 mm further east.
put('J10', 148.75, 110.98, 180)
for ref, x in (('C4', 153.0), ('C5', 155.3), ('C6', 157.6)): turn(ref, x, 111.2, (90, 270), '1', (x, 100.0), back=True)   # 5 V pad towards the 5 V trunk
for k in range(2): put('RN%d' % (1 + k), 174.0 - 4.0 * k, 111.0)
put('R64', 178.4, 110.6, 90); put('R65', 165.9, 111.0, 90)   # the clock: series resistor, pull-down
put('R4', 160.2, 111.0, 90)                                  # pull-down of TXEN2
DEVKIT_HEADER = (139.4, 108.9, 144.5, 114.0)

missing = sorted(set(B.comps) - set(placed), key=nat)
assert not missing, 'not placed: %s' % missing
for f in placed.values():                                    # an unused pin on an island is copper of that island too
    for p in f.Pads():
        x, y = p.GetPosition().x / NM, p.GetPosition().y / NM
        if p.GetNetname().startswith('unconnected-'):
            for dom, (xa, ya, xb, yb) in ISLANDS.items():
                if xa <= x <= xb and ya <= y <= yb: ns.SetNetclassPatternAssignment(p.GetNetname(), netclass(dom))

# ------------------------------------------------------------------ outline, screw heads, texts


def seg(x1, y1, x2, y2, layer=pcbnew.Edge_Cuts, w=0.1):
    s = pcbnew.PCB_SHAPE(b); s.SetShape(pcbnew.SHAPE_T_SEGMENT); s.SetStart(V2(x1, y1)); s.SetEnd(V2(x2, y2)); s.SetLayer(layer); s.SetWidth(mm(w)); b.Add(s)


def arc(cx, cy, a0, layer=pcbnew.Edge_Cuts, w=0.1):                       # quarter of a circle of radius RAD, from angle a0 (degrees, screen)
    p = lambda a: V2(cx + RAD * math.cos(math.radians(a)), cy + RAD * math.sin(math.radians(a)))
    s = pcbnew.PCB_SHAPE(b); s.SetShape(pcbnew.SHAPE_T_ARC); s.SetArcGeometry(p(a0), p(a0 + 45), p(a0 + 90)); s.SetLayer(layer); s.SetWidth(mm(w)); b.Add(s)


seg(X0 + RAD, YT, X1 - RAD, YT); seg(X1, YT + RAD, X1, YB - RAD); seg(X1 - RAD, YB, X0 + RAD, YB); seg(X0, YB - RAD, X0, YT + RAD)
arc(X0 + RAD, YT + RAD, 180); arc(X1 - RAD, YT + RAD, 270); arc(X1 - RAD, YB - RAD, 0); arc(X0 + RAD, YB - RAD, 90)

for ref, (x, y) in HOLES.items():                            # no copper under a screw head on the outer layers: the screw is at chassis earth
    z = pcbnew.ZONE(b); z.SetIsRuleArea(True); z.SetZoneName('SCREW_HEAD')
    ls = pcbnew.LSET(); ls.AddLayer(pcbnew.F_Cu); ls.AddLayer(pcbnew.B_Cu); z.SetLayerSet(ls)
    z.SetDoNotAllowTracks(True); z.SetDoNotAllowVias(True); z.SetDoNotAllowPads(False); z.SetDoNotAllowFootprints(False)
    (z.SetDoNotAllowZoneFills if hasattr(z, 'SetDoNotAllowZoneFills') else z.SetDoNotAllowCopperPour)(True)
    o = z.Outline(); o.NewOutline()
    for k in range(32): o.Append(mm(x + HEAD * math.cos(2 * math.pi * k / 32)), mm(y + HEAD * math.sin(2 * math.pi * k / 32)))
    b.Add(z)

for name, x, y in labels: B.text(name, x, y, 0.8)
B.text('AUX', 129.8, 46.6, 0.8); B.text('TFT', 184.9, 49.45, 0.8); B.text('ENC', 160.6, 47.9, 0.8)
B.text('5V IN', 156.2, 113.7, 0.8)
B.text('pixfrog shield V2', 116.0, 110.2, 1.5)
for name, (xa, ya, xb, yb) in islands.items():                            # the isolated islands, as a comment layer: nothing is fabricated from it
    for p, q in (((xa, ya), (xb, ya)), ((xb, ya), (xb, yb)), ((xb, yb), (xa, yb)), ((xa, yb), (xa, ya))): seg(*p, *q, layer=pcbnew.Cmts_User, w=0.15)
    B.text(name + ' isolated', (xa + xb) / 2, (ya + yb) / 2, 0.8, pcbnew.Cmts_User)
B.title('pixfrog shield V2', 'study', '2026-11-14')

# ------------------------------------------------------------------ checks: nothing overlaps, nothing leaves the board, every pad is in its domain
bad = []
box = {r: cbox(f) for r, f in placed.items()}
side = {r: f.IsFlipped() for r, f in placed.items()}
tht = {r: [(p.GetPosition().x / NM, p.GetPosition().y / NM, p.GetSize(pcbnew.F_Cu).x / NM / 2 + 0.2) for p in f.Pads() if p.HasHole()] for r, f in placed.items()}
hit = lambda a, c: a[0] < c[2] - 1e-6 and c[0] < a[2] - 1e-6 and a[1] < c[3] - 1e-6 and c[1] < a[3] - 1e-6
refs = sorted(placed, key=nat)
for i, r in enumerate(refs):
    l, t, rr, bb = box[r]
    out_ = l < X0 + 0.3 or rr > X1 - 0.3 or t < YT + 0.3 or bb > YB - 0.3
    for cx, cy in ((X0 + RAD, YT + RAD), (X1 - RAD, YT + RAD), (X1 - RAD, YB - RAD), (X0 + RAD, YB - RAD)):     # the corners are rounded
        for px, py in ((l, t), (rr, t), (rr, bb), (l, bb)):
            if (px - cx) * (cx - (X0 + X1) / 2) > 0 and (py - cy) * (cy - (YT + YB) / 2) > 0 and math.hypot(px - cx, py - cy) > RAD - 0.3: out_ = True
    if out_ and not r.startswith('H'): bad.append('%s leaves the board: %s' % (r, [round(v, 2) for v in box[r]]))
    for q in refs[i + 1:]:
        if side[r] == side[q] and hit(box[r], box[q]): bad.append('%s and %s overlap' % (r, q))
    for q in refs:                                                        # the pins of a through-hole part come out on the other side
        if q != r and not tht[r] and tht[q] and side[r] != side[q]:
            if any(l < x + rad and x - rad < rr and t < y + rad and y - rad < bb for x, y, rad in tht[q]): bad.append('%s sits on a pin of %s' % (r, q))
    if any(DEVKIT_HEADER[0] - rad < x < DEVKIT_HEADER[2] + rad and DEVKIT_HEADER[1] - rad < y < DEVKIT_HEADER[3] + rad for x, y, rad in tht[r]) or        (side[r] and hit(box[r], DEVKIT_HEADER)): bad.append('%s is above the 2x2 header of the devkit' % r)
    if not r.startswith('H') and r != 'J1':                           # J1 is where V1 has it, its courtyard brushes two screws there too
        for h, (hx, hy) in HOLES.items():
            dx, dy = max(l - hx, 0, hx - rr), max(t - hy, 0, hy - bb)
            if math.hypot(dx, dy) < HEAD: bad.append('%s under the screw head of %s' % (r, h))
# a pad belongs where the copper of its domain may be; the pins of a DC/DC, 1.27 mm from the line, stick out by a quarter of a millimetre
inrect = lambda x, y, q, tol: q[0] - tol <= x <= q[2] + tol and q[1] - tol <= y <= q[3] + tol
npad = 0
for r, f in placed.items():
    for p in f.Pads():
        net = p.GetNetname(); x, y = p.GetPosition().x / NM, p.GetPosition().y / NM
        if not net or net.startswith('unconnected-') or p.GetAttribute() == pcbnew.PAD_ATTRIB_NPTH: continue
        npad += 1
        dom = domain(net); hx, hy = p.GetBoundingBox().GetWidth() / NM / 2, p.GetBoundingBox().GetHeight() / NM / 2
        tol = 0.25 if B.comps[r]['value'] == 'B0505S-1WR3' else 0.0
        corners = [(x - hx, y - hy), (x + hx, y - hy), (x + hx, y + hy), (x - hx, y + hy)]
        if dom:
            if not all(inrect(cx, cy, ISLANDS[dom], tol) for cx, cy in corners): bad.append('%s pad %s (%s) leaves the island of %s' % (r, p.GetNumber(), net, dom))
        elif not all(any(inrect(cx, cy, q, tol) for q in LOGIC) for cx, cy in corners):
            bad.append('%s pad %s (%s) leaves the logic domain' % (r, p.GetNumber(), net))
n_top = sum(1 for r in placed if not side[r]); n_bot = len(placed) - n_top
print('board %.1f x %.1f mm, %d copper layers, %d parts placed (%d component side, %d solder side), %d pads checked against their domain'
      % (X1 - X0, YB - YT, b.GetCopperLayerCount(), len(placed), n_top, n_bot, npad))
for m in bad: print('  PROBLEM:', m)
print('problems:', len(bad))
B.save(out, fill=False)
