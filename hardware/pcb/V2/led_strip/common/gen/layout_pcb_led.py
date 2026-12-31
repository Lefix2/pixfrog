# pixfrog pcb_led rev A (2026-11-11): placement, power copper, data chains, BIN lanes and pours of the two 249.75 x 20.9 mm
# two-row LED PCBs with KiCad's own engine (KiCad 10 python, no GUI); the few remaining signals (D0 / B0 at the IN end) are
# routed by Freerouting (route_pcb_led.py).
# usage: layout_pcb_led.py 120|60 netlist.xml out.kicad_pcb
#
# Mechanics (LINEA20 section measured on the Fusion assembly): the slot is 21.0 mm wide, the board 20.9 mm (y 0 .. 20.9,
# centre YC = 10.45). Above the board the lips leave a 15.0 mm window (y 2.95 .. 17.95): no top-side part outside y 3.2 .. 17.7.
# Below, the nubs touch the board on 0.95 mm along each edge: no bottom-side part outside y 1.2 .. 19.7.
# 2026-11-11: no +12V copper on F.Cu under the lips either. The +12V pour and the pads of the +12V vias stay P12_INSET (3.5 mm)
# away from the long edges; the section measured on the profile gives 3.1 mm of lip over each edge.
#
# Geometry (mm, origin at the top-left corner, y down). Pixel k at x_k = X0 + P (k-1), P = 250 / N (8.333 mm for 30 pixels,
# 16.667 mm for 15), symmetric margins; row A (U odd) at y = YC - 4, row B (U even) at y = YC + 4. Both rows are rotated
# 180 deg: left column DIN (y-1.6), GND (y), BIN (y+1.6); right column DO (y-1.6), VDD (y), VCC (y+1.6).
#   Top side: the LEDs; in the 3 mm band between the rows the two 100 nF of each pixel on the internal VCC pins, side by side
#   on y = YC (row A's cap right of the LED axis, row B's left of it, its VCC along the axis under the LED body).
#   Bottom side: the connectors and the 10 uF bulk capacitor, upright between the IN and FEED headers. IN (1x6 male, pins out of the left edge), FEED (JST PH 6P side entry, right of IN,
#   opening toward the inside of the board), OUT (1x6 female flush with the right edge); contacts by position from the top
#   edge: +12V, +12V, DATA, BI, GND, GND (IN and FEED number them 1..6, OUT 6..1).
#   F.Cu: +12V pour between y 3.5 and 17.4, the data chains DO(n) -> DIN(n+2) straight along the pad rows (row A along the
#   outer row y 4.85, row B along the inner row y 12.85). B.Cu: GND pour between y 1.2 and 19.7; the BIN lanes: BIN of an LED = the DO two pixels
#   back, tapped by a via on that F.Cu data segment (middle of the gap two pixels back), a lane on B.Cu one pad row inward,
#   a via in the gap just before the LED and a short F.Cu stub to the BIN pad. Lanes of successive pixels meet end to end
#   at the gap middles and never cross.
import sys, os
import xml.etree.ElementTree as ET
import pcbnew

board, netlist_xml, out_path = sys.argv[1], sys.argv[2], sys.argv[3]
assert board in ('120', '60'), board
HERE = os.path.dirname(os.path.abspath(__file__))
KSHARE = r"C:\Program Files\KiCad\10.0\share\kicad\footprints"
OURLIB = os.path.normpath(os.path.join(HERE, '..', 'lib', 'pixfrog_lilypad.pretty'))
mm = pcbnew.FromMM
NM = 1e6
V2 = lambda x, y: pcbnew.VECTOR2I(mm(x), mm(y))
PIO = pcbnew.PCB_IO_KICAD_SEXPR()

# ---------------------------------------------------------------- netlist
root = ET.parse(netlist_xml).getroot()
pin_net = {}
for net in root.find('nets'):
    for node in net.findall('node'):
        pin_net[(node.get('ref'), node.get('pin'))] = net.get('name')
comps = {}
for c in root.find('components'):
    sp = c.find('sheetpath'); ts = c.findtext('tstamps')
    fields = {f.get('name'): (f.text or '') for f in c.find('fields')} if c.find('fields') is not None else {}
    comps[c.get('ref')] = dict(path=(sp.get('tstamps') if sp is not None else '/') + ts, value=c.findtext('value'),
                                footprint=c.findtext('footprint'), fields=fields,
                                dnp=any(p.get('name') == 'dnp' for p in c.findall('property')))

NPIX = {'120': 30, '60': 15}[board]
NL = 2 * NPIX
LENGTH, WIDTH, THICK = 249.75, 20.9, 1.0
PITCH = 250.0 / NPIX
X0 = (LENGTH - PITCH * (NPIX - 1)) / 2          # 4.04 / 8.21: symmetric margins, pitch kept across the joint
YC = WIDTH / 2                                   # 10.45
YA, YB = YC - 4.0, YC + 4.0                      # 6.45 / 14.45
TOP_OK, BOT_OK = (3.2, 17.7), (1.2, 19.7)        # y band allowed for top / bottom parts (lips above, nubs below)
def X(k): return X0 + PITCH * (k - 1)
def G(k): return X(k) + PITCH / 2                # middle of the gap right of pixel k
def nn(ref, pin): return pin_net[(ref, pin)]
P12, GND = nn('C61', '1'), nn('C61', '2')
assert P12 == '+12V' and GND == 'GND', (P12, GND)
D0N, B0N = nn('U1', '4'), nn('U1', '6')
POS = [P12, P12, 'DATA', 'BI', GND, GND]         # connector contacts by position from the top edge (checked against the netlist)
for ref, order, data, bi in (('J1', '123456', D0N, B0N), ('J3', '123456', D0N, B0N),
                             ('J2', '654321', nn('U%d' % (NL - 1), '3'), nn('U%d' % (NL - 1), '4'))):
    for p, want in zip(order, POS):
        assert nn(ref, p) == {'DATA': data, 'BI': bi}.get(want, want), (ref, p)
INX = 6.26                                       # J1 origin: plastic body x 0 .. 2.6 at the edge, pins out to x -5.85
OUTX = LENGTH - 10.93                            # J2 origin: socket openings flush with x = LENGTH
FEEDX = {'120': X(2) + 4.15, '60': 17.5}[board]  # J3 origin (rotated 270: pads on the left, opening toward x > 0); 120: moved
                                                 # 1.3 mm to the right on 2026-11-11 to seat the bulk capacitor between IN and FEED
P12_INSET = 3.5                                  # F.Cu +12V copper: distance kept from the long edges (lips of the profile)
GND_INSET = 1.2                                  # B.Cu ground pour: distance kept from the long edges (the nubs bear on 0.95 mm)
# +12V vias of IN, OUT and one more at FEED: x, y, pad, drill, then the end of the straight B.Cu hop into the +12V copper of the
# connector and its width. They replace the bars of three 0.8 / 0.4 vias that sat at y 2.2, under the lips. Positions found by a
# search on the routed board: via pad wholly inside the pour, outside every pad of both faces, 0.2 mm from the B.Cu copper of
# the other nets, 1.05 mm between two vias.
P12_VIAS = {
    '120': [(3.24, 4.00, 0.8, 0.4, 4.98, 3.99, 0.8), (4.12, 4.60, 0.8, 0.4, 4.98, 4.29, 0.8),            # IN
            (4.52, 5.60, 0.8, 0.4, 4.98, 6.43, 0.6), (8.40, 6.68, 0.8, 0.4, 8.39, 6.64, 0.8),
            (11.82, 6.44, 0.6, 0.3, X(2) + 0.53, 6.45, 0.8),                                                       # FEED
            (236.59, 8.76, 0.8, 0.4, 237.92, 6.83, 0.6), (237.43, 7.76, 0.8, 0.4, 237.62, 6.83, 0.8),        # OUT
            (238.51, 7.64, 0.6, 0.3, 238.52, 6.83, 0.8), (241.15, 4.04, 0.8, 0.4, 240.02, 4.09, 0.8)],
    '60': [(8.96, 6.68, 0.8, 0.4, 8.97, 6.64, 0.8), (11.96, 6.12, 0.8, 0.4, 11.88, 6.64, 0.8),               # IN, next to FEED
           (12.32, 7.12, 0.8, 0.4, 12.32, 7.08, 0.8), (12.48, 8.16, 0.8, 0.4, 12.69, 7.45, 0.8),
           (235.59, 4.04, 0.8, 0.4, 237.62, 3.89, 0.6), (236.71, 4.04, 0.8, 0.4, 237.62, 4.09, 0.8),         # OUT
           (237.27, 5.68, 0.6, 0.3, 237.62, 6.43, 0.6), (240.31, 5.68, 0.6, 0.3, 240.02, 6.43, 0.6)],
}

# ---------------------------------------------------------------- board
b = pcbnew.BOARD()
def get_net(name):
    n = b.FindNet(name)
    if n is None:
        n = pcbnew.NETINFO_ITEM(b, name); b.Add(n)
    return n
for name in sorted(set(pin_net.values())):
    get_net(name)
bds = b.GetDesignSettings()
bds.m_MinClearance = mm(0.2); bds.m_TrackMinWidth = mm(0.2)
bds.m_ViasMinSize = mm(0.5); bds.m_MinThroughDrill = mm(0.3)
bds.m_CopperEdgeClearance = mm(0.5); bds.m_HoleClearance = mm(0.25); bds.m_HoleToHoleMin = mm(0.25)
bds.SetCopperLayerCount(2); bds.SetBoardThickness(mm(THICK))
nc = bds.m_NetSettings.GetDefaultNetclass()
nc.SetClearance(mm(0.2)); nc.SetTrackWidth(mm(0.25)); nc.SetViaDiameter(mm(0.6)); nc.SetViaDrill(mm(0.3))

def edge(x1, y1, x2, y2):
    s = pcbnew.PCB_SHAPE(b); s.SetShape(pcbnew.SHAPE_T_SEGMENT); s.SetLayer(pcbnew.Edge_Cuts)
    s.SetStart(V2(x1, y1)); s.SetEnd(V2(x2, y2)); s.SetWidth(mm(0.1)); b.Add(s)
edge(0, 0, LENGTH, 0); edge(LENGTH, 0, LENGTH, WIDTH); edge(LENGTH, WIDTH, 0, WIDTH); edge(0, WIDTH, 0, 0)

# ---------------------------------------------------------------- footprints
FP = {}
def finish(fp, ref, hide_ref, solid):
    c = comps[ref]
    fp.SetReference(ref); fp.SetValue(c['value'])
    fp.SetPath(pcbnew.KIID_PATH(c['path'])); fp.SetDNP(c['dnp'] or c['fields'].get('DNP', '') in ('Yes', 'DNP'))
    for pad in fp.Pads():
        n = pin_net.get((ref, pad.GetNumber()))
        if n: pad.SetNet(get_net(n))
        if solid: pad.SetLocalZoneConnection(pcbnew.ZONE_CONNECTION_FULL)
    fp.Reference().SetVisible(not hide_ref)
    fp.Value().SetVisible(False)
    for k2 in ('LCSC', 'FT Rotation Offset', 'POP', 'DNP', 'Description', 'Datasheet'):
        v = c['fields'].get(k2)
        if v:
            fp.SetField(k2, v); fp.GetField(k2).SetVisible(False)
    FP[ref] = fp

def place(ref, x, y, rot, back=False, hide_ref=True, solid=True):
    c = comps[ref]
    lib, name = c['footprint'].split(':')
    fp = PIO.FootprintLoad(os.path.join(KSHARE, lib + '.pretty') if lib != 'pixfrog_lilypad' else OURLIB, name)
    if fp is None: raise SystemExit('footprint not found: ' + c['footprint'])
    fp.SetFPID(pcbnew.LIB_ID(lib, name))             # keep the library nickname (schematic parity)
    b.Add(fp)
    fp.SetPosition(V2(x, y))
    if back: fp.Flip(fp.GetPosition(), pcbnew.FLIP_DIRECTION_TOP_BOTTOM)
    fp.SetOrientationDegrees(rot)
    finish(fp, ref, hide_ref, solid)
    return fp

def strip_layer(fp, layer):
    for g in fp.GraphicalItems():
        if g.GetLayer() == layer: g.SetLayer(pcbnew.User_9)

def set_courtyard(fp, x0, y0, x1, y1):
    layer = pcbnew.F_CrtYd if not fp.IsFlipped() else pcbnew.B_CrtYd
    strip_layer(fp, layer)
    r = pcbnew.PCB_SHAPE(fp); r.SetShape(pcbnew.SHAPE_T_RECT); r.SetLayer(layer)
    r.SetStart(V2(x0, y0)); r.SetEnd(V2(x1, y1)); r.SetWidth(mm(0.05)); fp.Add(r)

def pad(ref, num):
    for p in FP[ref].Pads():
        if p.GetNumber() == num:
            q = p.GetPosition(); return q.x / NM, q.y / NM
    raise KeyError((ref, num))

# caps of pixel k on y = YC: row A pad 1 (VCC) at x_k + 1.45, pad 2 at x_k + 3.0; row B pad 1 at x_k - 0.6, pad 2 at x_k - 2.15
CAPA_DX, CAPB_DX = 2.225, -1.375
for k in range(1, NPIX + 1):
    xk = X(k)
    for n, y in ((2 * k - 1, YA), (2 * k, YB)):
        u = place('U%d' % n, xk, y, 180); set_courtyard(u, xk - 3.15, y - 2.5, xk + 3.15, y + 2.5)
        if 'C%d' % n in comps:
            cx = xk + (CAPA_DX if y == YA else CAPB_DX)
            c = place('C%d' % n, cx, YC, 0 if y == YA else 180)
            set_courtyard(c, cx - 1.45, YC - 0.7, cx + 1.45, YC + 0.7)
for ref, fp in FP.items():
    strip_layer(fp, pcbnew.F_SilkS)
# 10 uF bulk capacitor: the only capacitor of the back, upright between the IN and FEED headers. Pad 1 (top) on the +12V link
# of the two headers, pad 2 beside the ground pins of IN; D0 and B0 cross from one header to the other under its body.
C61X, C61Y = {'120': 9.85, '60': 10.32}[board], YC
c61 = place('C61', C61X, C61Y, 90, back=True)
if pad('C61', '1')[1] > pad('C61', '2')[1]: c61.SetOrientationDegrees(c61.GetOrientationDegrees() + 180)
assert pad('C61', '1')[1] < pad('C61', '2')[1] and abs(pad('C61', '1')[0] - C61X) < 0.01
set_courtyard(c61, C61X - 1.4, C61Y - 2.3, C61X + 1.4, C61Y + 2.3); strip_layer(c61, pcbnew.B_SilkS)
place('J1', INX, YC, 90, back=True)
place('J2', OUTX, YC, 270, back=True)
place('J3', FEEDX, YC, 270, back=True)
for ref in ('J1', 'J2'): strip_layer(FP[ref], pcbnew.B_SilkS)                 # their outlines run over the board edges
for ref in ('J1', 'J2', 'J3'):
    r = FP[ref].Reference(); r.SetTextSize(pcbnew.VECTOR2I(mm(1.0), mm(1.0))); r.SetTextThickness(mm(0.15))
# positions as designed: +12V on top; FEED pin 1 at the top, its pads on the left, the mating face toward x > 0
assert abs(pad('J1', '1')[1] - (YC - 6.35)) < 0.01 and abs(pad('J2', '6')[1] - (YC - 6.35)) < 0.01
assert abs(pad('J3', '1')[1] - (YC - 5.0)) < 0.01 and abs(pad('J3', '1')[0] - (FEEDX - 2.85)) < 0.01
assert all(p.GetPosition().x / NM > FEEDX for p in FP['J3'].Pads() if p.GetNumber() == 'MP')

# mechanical envelope: every top part inside the window, every bottom part clear of the nubs
for ref, fp in FP.items():
    lo, hi = BOT_OK if fp.IsFlipped() else TOP_OK
    for p in fp.Pads():
        pb = p.GetBoundingBox()
        assert lo <= pb.GetTop() / NM and pb.GetBottom() / NM <= hi, (ref, pb.GetTop() / NM, pb.GetBottom() / NM)
print('envelope checked')

# ---------------------------------------------------------------- copper helpers
F, Bk = pcbnew.F_Cu, pcbnew.B_Cu
def track(layer, pts, w, net):
    for (x1, y1), (x2, y2) in zip(pts, pts[1:]):
        t = pcbnew.PCB_TRACK(b); t.SetLayer(layer); t.SetStart(V2(x1, y1)); t.SetEnd(V2(x2, y2))
        t.SetWidth(mm(w)); t.SetNet(get_net(net)); t.SetLocked(True); b.Add(t)
def via(x, y, net, d=0.6, drill=0.3):
    v = pcbnew.PCB_VIA(b); v.SetPosition(V2(x, y)); v.SetWidth(mm(d)); v.SetDrill(mm(drill))
    v.SetViaType(pcbnew.VIATYPE_THROUGH); v.SetLayerPair(F, Bk); v.SetNet(get_net(net)); v.SetLocked(True); b.Add(v)
def zone(layer, net, pts, name, prio, solid=False):
    z = pcbnew.ZONE(b); z.SetLayer(layer); z.SetNet(get_net(net)); z.SetZoneName(name)
    z.SetAssignedPriority(prio); z.SetLocalClearance(mm(0.2)); z.SetMinThickness(mm(0.25))
    z.SetPadConnection(pcbnew.ZONE_CONNECTION_FULL if solid else pcbnew.ZONE_CONNECTION_THERMAL)
    z.SetThermalReliefGap(mm(0.3)); z.SetThermalReliefSpokeWidth(mm(0.5))
    z.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
    o = z.Outline(); o.NewOutline()
    for x, y in pts: o.Append(mm(x), mm(y))
    b.Add(z); return z
WS = 0.25
# 100 nF whose ground via would stand where D0 and B0 cross under the bulk capacitor, or in the way of D0 round the FEED pads
NO_CAP_VIA = {'120': ('C1', 'C3', 'C4'), '60': ('C1',)}[board]

# ---------------------------------------------------------------- per LED: GND via, VCC cap, data chain
for k in range(1, NPIX + 1):
    xk = X(k); xl, xr = xk - 2.45, xk + 2.45
    for row, y in (('A', YA), ('B', YB)):
        n = 2 * k - (1 if row == 'A' else 0)
        # GND pad -> via under the LED body (B.Cu GND pour); the FEED pads take the place under pixel 2 of the 120 board
        if board == '120' and k == 2 and row == 'A':       # small via between the FEED +12V and DATA pads, out to the right
            track(F, [(xl, y), (10.9, y), (12.0, y + 1.1), (12.0, y + 2.0)], WS, GND)
            via(12.0, y + 2.0, GND, 0.5, 0.3)
            track(Bk, [(12.0, y + 2.0), (15.8, y + 2.0), (16.3, y + 2.5), (17.0, y + 2.5)], WS, GND)
        elif board == '120' and k == 2 and row == 'B':     # left, into the gap of pixels 1 / 2 (next to the IN GND pads)
            track(F, [(xl, y), (8.3, y)], WS, GND); via(8.3, y, GND)
        elif board == '60' and k == 1 and row == 'A':      # above the IN-FEED +12V link, in the top GND strip
            gv = (xk, y - 1.15); track(F, [(xl, y), (xk, y), gv], WS, GND); via(gv[0], gv[1], GND)
        elif board == '60' and k == NPIX and row == 'A':   # right of the OUT +12V pads
            gv = (xk + 0.9, y + 1.0); track(F, [(xl, y), (gv[0], y), gv], WS, GND); via(gv[0], gv[1], GND)
        elif row == 'A':
            gv = (xk - 0.9, y + 1.0); track(F, [(xl, y), (gv[0], y), gv], WS, GND); via(gv[0], gv[1], GND)
        else:
            gv = (xk - 1.0, y + 1.1); track(F, [(xl, y), gv], WS, GND); via(gv[0], gv[1], GND)
        cref = 'C%d' % n
        if cref in comps:
            vcc = pin_net[(cref, '1')]
            assert vcc.split('/')[-1] == 'VCC%d' % n and nn('U%d' % n, '1') == vcc, cref
            p1, p2 = pad(cref, '1'), pad(cref, '2')
            if row == 'A':                          # VCC straight down to the cap; GND via in the band, right of the cap
                track(F, [(xr, y + 1.6), p1], WS, vcc); cv = (p2[0] + 0.7, YC)
            else:                                   # VCC from the bottom pad row along the LED axis; GND via left of the cap
                track(F, [(xr, y + 1.6), (xk, y + 1.6), (xk, YC + 0.95), p1], WS, vcc); cv = (xk - 2.95, YC)
            if board == '120' and k == NPIX and row == 'A': cv = (p2[0], YC - 1.15)     # no room right of it before the board edge
            if board == '60' and cref == 'C2':      # between pins 4 and 5 of IN: under the capacitor D0 and B0 close the ground
                track(F, [p2, (6.9, 11.3), (7.2, 11.6), (7.2, 12.99)], WS, GND); via(7.2, 12.99, GND)
            elif cref not in NO_CAP_VIA:            # (the others take their ground by an F.Cu link, below)
                track(F, [p2, cv], WS, GND); via(cv[0], cv[1], GND)
        if k < NPIX:                                # DO(n) -> DIN(n+2) straight along the outer / inner pad row
            assert nn('U%d' % n, '3') == nn('U%d' % (n + 2), '4')
            track(F, [(xr, y - 1.6), (X(k + 1) - 2.45, y - 1.6)], WS, nn('U%d' % n, '3'))

# ---------------------------------------------------------------- BIN lanes (pixels 3 .. N; pixels 1 / 2 take B0 / D0)
for k in range(3, NPIX + 1):
    xk = X(k)
    for row, y in (('A', YA), ('B', YB)):
        n = 2 * k - (1 if row == 'A' else 0)
        src = nn('U%d' % n, '6'); assert src == nn('U%d' % (n - 4), '3'), n
        ytap, ybin = y - 1.6, y + 1.6
        L = ytap + 0.6                              # lane level: one step inward of the data row
        tx, bx = G(k - 2), G(k - 1)
        if board == '60' and k == 3: tx = FEEDX + 0.05            # between the FEED pads and its tab
        if board == '120' and k == NPIX and row == 'B': L = 12.99   # between the OUT BI and GND pads
        if board == '120' and k == 3 and row == 'A':
            # over the FEED: from the gap of pixels 1 / 2 above its pin 1, down past its pads to the gap of pixels 2 / 3
            tx = 8.5
            via(tx, ytap, src)
            xf = FEEDX - 0.695                      # down between pad 1 of the FEED and the via of the next lane
            track(Bk, [(tx, ytap), (tx, 4.25), (xf, 4.25), (xf, 5.48), (bx, 5.48 + bx - xf), (bx, ybin)], WS, src)
            via(bx, ybin, src); track(F, [(bx, ybin), (xk - 2.45, ybin)], WS, src)
            continue
        if board == '120' and k == 3 and row == 'B':
            # the FEED fills the back under pixel 2: D2 on F.Cu from U4 DIN through the LED, under the row, up to U6 BIN
            x2 = X(2)
            track(F, [(x2 - 2.45, ytap), (x2 - 1.17, ytap), (x2 - 1.17, 16.9), (x2 - 0.87, 17.2), (bx - 0.34, 17.2),
                      (bx + 0.81, ybin), (xk - 2.45, ybin)], WS, src)
            assert nn('U%d' % (n - 2), '4') == src
            continue
        via(tx, ytap, src)
        track(Bk, [(tx, ytap), (tx + 0.6, L), (bx - 1.0, L), (bx, L + 1.0), (bx, ybin)], WS, src)
        via(bx, ybin, src); track(F, [(bx, ybin), (xk - 2.45, ybin)], WS, src)

# ---------------------------------------------------------------- connectors: +12V from the back pads to the F.Cu pour
for x, y, d, drill, tx, ty, w in P12_VIAS[board]:
    via(x, y, P12, d, drill); track(Bk, [(x, y), (tx, ty)], w, P12)
track(Bk, [pad('J1', '1'), pad('J1', '2')], 1.0, P12)
# FEED: pins 1 / 2 bridged, vias between them (under the LED of pixel 2 / in the gap), joined to IN +12V
fx = FEEDX - 2.85
track(Bk, [pad('J3', '1'), pad('J3', '2')], 1.0, P12)
FV = (X(2) + 0.53, X(2) + 1.33) if board == '120' else (fx - 1.25, fx, fx + 1.25)
vx0, vx1 = FV[0], FV[-1]
for vx in FV:
    via(vx, YC - 4.0, P12)
track(Bk, [(min(fx, vx0), YC - 4.0), (max(fx, vx1), YC - 4.0)], 0.6, P12)
track(Bk, [pad('J1', '2'), (fx - 2.77, pad('J1', '2')[1]), (fx - 1.96, pad('J3', '2')[1]), pad('J3', '2')], 1.0, P12)
if board == '120':                                 # OUT: the pixel 30 lane runs between pins 6 and 5
    track(Bk, [pad('J2', '5'), (240.9, 7.1)], 0.6, P12); via(240.9, 7.1, P12)
else:
    track(Bk, [pad('J2', '6'), pad('J2', '5')], 1.0, P12)
# OUT data: DO of the last row A LED -> J2.4 from a via above it, round the right of J2; BI out (its DIN net) -> J2.3
xN = X(NPIX); dO, dB = nn('J2', '4'), nn('J2', '3')
assert dO == nn('U%d' % (NL - 1), '3') and dB == nn('U%d' % (NL - 1), '4')
xv = 242.3 if board == '120' else 241.0
track(F, [(xN + 2.45, YA - 1.6), (xN + 2.45, YA - 3.0)], WS, dO); via(xN + 2.45, YA - 3.0, dO)
track(Bk, [(xN + 2.45, YA - 3.0), (xv, YA - 3.0), (xv, pad('J2', '4')[1]), pad('J2', '4')], WS, dO)
if board == '120':                                # from inside the last LED, down its right side (clear of the pixel 30 lanes)
    track(F, [(xN - 2.45, YA - 1.6), (244.6, YA - 1.6)], WS, dB); via(244.6, YA - 1.6, dB)
    track(Bk, [(244.6, YA - 1.6), (245.5, YA - 0.7), (245.5, 11.0), (244.78, pad('J2', '3')[1]), pad('J2', '3')], WS, dB)
else:                                             # from the data segment before the last pixel, down the left of J2
    via(236.2, YA - 1.6, dB)
    track(Bk, [(236.2, YA - 1.6), (236.6, YA - 1.2), (236.6, pad('J2', '3')[1]), pad('J2', '3')], WS, dB)
# ground of the 100 nF without a via: F.Cu links along the band
if board == '60':
    track(F, [pad('C1', '2'), pad('C4', '2')], WS, GND)                        # C1 -> C4, whose via is in the pour
else:
    track(F, [pad('C1', '2'), pad('C4', '2')], WS, GND)                        # C1 -> C4
    track(F, [pad('C4', '2'), (10.22, YC - 1.0), (11.2, YC - 1.0), (12.0, 8.65), (12.0, 8.45)], WS, GND)   # C4 -> ground via of U3
    track(F, [pad('C3', '2'), (X(3) - 2.95, YC)], WS, GND)                     # C3 -> ground via of C6
# bulk capacitor: pad 1 on the +12V link of IN and FEED, pad 2 in the ground pour beside pins 5 and 6 of IN
track(Bk, [(C61X, pad('J1', '2')[1]), pad('C61', '1')], 1.0, P12)

# ---------------------------------------------------------------- D0 / B0 at the IN end
# Kept as data so that the board comes out routed: the autorouter's result (route_pcb_led.py), with the crossing between the two
# headers redrawn by hand under the bulk capacitor on 2026-11-11. Delete in_routes_<board>.json to have them routed again.
RJ = os.path.join(HERE, 'in_routes_%s.json' % board)
if os.path.exists(RJ):
    import json
    for it in json.load(open(RJ)):
        if it[0] == 'via':
            v = pcbnew.PCB_VIA(b); v.SetPosition(V2(it[2], it[3])); v.SetWidth(mm(it[4])); v.SetDrill(mm(it[5]))
            v.SetViaType(pcbnew.VIATYPE_THROUGH); v.SetLayerPair(F, Bk); v.SetNet(get_net(it[1])); b.Add(v)
        else:
            t = pcbnew.PCB_TRACK(b); t.SetLayer(F if it[2] == 'F' else Bk); t.SetStart(V2(it[3], it[4])); t.SetEnd(V2(it[5], it[6]))
            t.SetWidth(mm(it[7])); t.SetNet(get_net(it[1])); b.Add(t)

# ---------------------------------------------------------------- pours
zone(F, P12, [(0.3, P12_INSET), (LENGTH - 0.3, P12_INSET), (LENGTH - 0.3, WIDTH - P12_INSET), (0.3, WIDTH - P12_INSET)],
     'P12_F', 0, solid=True)
zone(Bk, GND, [(0.3, GND_INSET), (LENGTH - 0.3, GND_INSET), (LENGTH - 0.3, WIDTH - GND_INSET), (0.3, WIDTH - GND_INSET)],
     'GND_B', 0, solid=True)

# ---------------------------------------------------------------- silkscreen
def text(s, x, y, size, layer, rot=0):
    t = pcbnew.PCB_TEXT(b); t.SetText(s); t.SetPosition(V2(x, y)); t.SetLayer(layer)
    t.SetTextSize(pcbnew.VECTOR2I(mm(size), mm(size))); t.SetTextThickness(mm(size * 0.15))
    t.SetTextAngleDegrees(rot)
    if layer == pcbnew.B_SilkS: t.SetMirrored(True)
    b.Add(t)
text('IN', 2.6, 18.6, 1.0, pcbnew.B_SilkS)
text('FEED', FEEDX + 6.5, 19.4, 0.8, pcbnew.B_SilkS)
text('OUT', OUTX + 6.0, 18.6, 1.0, pcbnew.B_SilkS)
text('IN / OUT / FEED, du haut : +12V +12V DATA BI GND GND', 75.0, 10.45, 0.8, pcbnew.B_SilkS)
text('pixfrog pcb_led_%s  rev A  2026-11  249.75 x 20.9 x 1.0 mm  2 x %d WS2815B' % (board, NPIX), 175.0, 10.45, 0.8, pcbnew.B_SilkS)

b.BuildConnectivity()                            # (island removal needs the pad connectivity)
pcbnew.ZONE_FILLER(b).Fill(b.Zones())
for zn, ly in (('P12_F', F), ('GND_B', Bk)):
    z = [z for z in b.Zones() if z.GetZoneName() == zn][0]
    print(zn, 'pieces', z.GetFilledPolysList(ly).OutlineCount())
print('footprints', len(b.GetFootprints()), 'tracks+vias', len(b.GetTracks()), 'nets', b.GetNetCount())
pcbnew.SaveBoard(out_path, b)
print('saved', out_path)
