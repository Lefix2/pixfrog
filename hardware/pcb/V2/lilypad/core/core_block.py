# The block every lilypad card has in common, placed and routed once: the logic supply (48 V to 3.3 V, LM5164), the
# RP2040 with its flash, quartz and decoupling, the USB-C port and the debug pads (KiCad 10 python, no GUI).
#
# core_block.kicad_pcb holds it: the footprints, the tracks and vias of the nets that stay inside the block, the 3.3 V
# and ground copper that joins its pads, the 3.3 V zone of the solder side, the legend of the debug pads. It is a
# fragment, not a card: no outline, no rules. A card puts it somewhere with an offset, and routes the rest.
#
#   python core_block.py extract card.kicad_pcb netlist.xml     the block as it is on its reference card (the LED
#                                                               line card) -> core_block.kicad_pcb, next to this file
#   python core_block.py check card.kicad_pcb [dx dy]           is the block on this card what the fragment says?
#
# From a card's scripts:  blk = core_block.Block();  blk.place(B, dx, dy)  then  blk.copper(B, dx, dy)
# with B a boardlib.Board of the card. Nothing is taken from another card: only from the fragment.
import os, sys, math, collections
import xml.etree.ElementTree as ET
import pcbnew

HERE = os.path.dirname(os.path.abspath(__file__))
FRAGMENT = os.path.join(HERE, 'core_block.kicad_pcb')
NM = 1e6
SHEETS = ('C', 'D')                      # logic supply, microcontroller
X0, X1 = 116.0, 189.5                    # where the block is on the reference card
# Drawn on those sheets but not the same on every card: identification straps, status LEDs, what a card measures.
CARD_SPECIFIC = {'R35', 'R36', 'R37', 'R38', 'R39', 'R40', 'D8', 'D9', 'R32', 'R33', 'C37', 'R42', 'R43', 'RT1', 'TP4'}
RAILS = ('+3V3', 'GND')                  # nets that go everywhere: only their copper inside the block is kept
ZONES = ('3V3_MCU',)
TEXTS = ('DEBUG',)
mm = pcbnew.FromMM


def _fpid(fp):
    i = fp.GetFPID(); return '%s:%s' % (i.GetLibNickname(), i.GetLibItemName())


def _xy(p):
    return p.x / NM, p.y / NM


def _pads_by_net(netlist):
    by = collections.defaultdict(set)
    for net in ET.parse(netlist).getroot().find('nets'):
        for node in net.findall('node'): by[net.get('name')].add((node.get('ref'), node.get('pin')))
    return by


def _seg_dist(px, py, ax, ay, bx, by):
    dx, dy = bx - ax, by - ay; L2 = dx * dx + dy * dy
    t = 0.0 if L2 == 0 else max(0.0, min(1.0, ((px - ax) * dx + (py - ay) * dy) / L2))
    return math.hypot(px - ax - t * dx, py - ay - t * dy)


def _is_via(t):
    return t.GetClass() == 'PCB_VIA'


def _along(px, py, ax, ay, bx, by):
    dx, dy = bx - ax, by - ay; L2 = dx * dx + dy * dy
    return 0.0 if L2 == 0 else ((px - ax) * dx + (py - ay) * dy) / L2


def _trim(t, tracks, vias, pads):
    """A track of a rail that leaves the block (a trunk that runs the whole card): cut back to the part between the
    first and the last thing of the block that sits on it. False when fewer than two things do."""
    (ax, ay), (bx, by) = _xy(t.GetStart()), _xy(t.GetEnd()); hw = t.GetWidth() / NM / 2; on = []
    for v in vias:
        x, y = _xy(v.GetPosition())
        if _seg_dist(x, y, ax, ay, bx, by) <= max(hw, v.GetWidth(pcbnew.F_Cu) / NM / 2): on.append(_along(x, y, ax, ay, bx, by))
    for o in tracks:
        if o.GetLayer() != t.GetLayer(): continue
        for end in (o.GetStart(), o.GetEnd()):
            x, y = _xy(end)
            if _seg_dist(x, y, ax, ay, bx, by) <= max(hw, o.GetWidth() / NM / 2): on.append(_along(x, y, ax, ay, bx, by))
    for q in pads:
        x, y = _xy(q.GetPosition())
        if q.IsOnLayer(t.GetLayer()) and _seg_dist(x, y, ax, ay, bx, by) <= hw: on.append(_along(x, y, ax, ay, bx, by))
    on = [min(1.0, max(0.0, k)) for k in on]
    if len(on) < 2 or max(on) - min(on) < 1e-9: return False
    k0, k1 = min(on), max(on)
    P = lambda k: pcbnew.VECTOR2I(int(round((ax + (bx - ax) * k) * NM)), int(round((ay + (by - ay) * k) * NM)))
    t.SetStart(P(k0)); t.SetEnd(P(k1))
    return True


def _prune(tracks, vias, pads, zones):
    """Tracks of one rail, less those that end on nothing: a track stays when each of its ends is on a pad of the
    block, in a via, or on another track that stays. A via stays when it joins copper of the block on two layers
    (a track or a pad on one side; a track, a pad or a zone of the block on the other). Returns (tracks, vias)."""
    keep = list(tracks); vkeep = list(vias)

    def in_zone(v, layer):
        return any(z.GetLayer() == layer and z.Outline().Contains(v.GetPosition()) for z in zones)
    while True:
        gone = []
        for t in keep:
            held = []                                         # what each end sits on
            for end in (t.GetStart(), t.GetEnd()):
                x, y = _xy(end); on = set()
                for q in pads:
                    if q.IsOnLayer(t.GetLayer()) and q.HitTest(end): on.add('pad')
                for v in vkeep:
                    if math.hypot(x - v.GetPosition().x / NM, y - v.GetPosition().y / NM) <= v.GetWidth(pcbnew.F_Cu) / NM / 2: on.add('via')
                for o in keep:
                    if o is t or o.GetLayer() != t.GetLayer(): continue
                    (ax, ay), (bx, by) = _xy(o.GetStart()), _xy(o.GetEnd())
                    if _seg_dist(x, y, ax, ay, bx, by) <= o.GetWidth() / NM / 2: on.add(id(o))
                held.append(on)
            if not held[0] or not held[1] or (held[0] == held[1] and len(held[0]) == 1 and 'pad' not in held[0] and 'via' not in held[0]):
                gone.append(t)                                # a free end, or a spur: both ends on one and the same track
        ids = {id(t) for t in gone}; keep = [t for t in keep if id(t) not in ids]
        vgone = []
        for v in vkeep:
            x, y = _xy(v.GetPosition()); r = v.GetWidth(pcbnew.F_Cu) / NM / 2; layers = set()
            for t in keep:
                (ax, ay), (bx, by) = _xy(t.GetStart()), _xy(t.GetEnd())
                if _seg_dist(x, y, ax, ay, bx, by) <= max(r, t.GetWidth() / NM / 2): layers.add(t.GetLayer())
            for q in pads:
                if q.HitTest(v.GetPosition()): layers |= {l for l in (pcbnew.F_Cu, pcbnew.B_Cu) if q.IsOnLayer(l)}
            for l in (pcbnew.F_Cu, pcbnew.B_Cu):
                if in_zone(v, l): layers.add(l)
            if len(layers) < 2: vgone.append(v)
        ids = {id(v) for v in vgone}; vkeep = [v for v in vkeep if id(v) not in ids]
        if not gone and not vgone: break
    return keep, vkeep


def extract(card, netlist, out=FRAGMENT):
    b = pcbnew.LoadBoard(card)
    core = {}
    for f in b.GetFootprints():
        x = f.GetPosition().x / NM
        if f.GetSheetname().strip('/') in SHEETS and X0 <= x <= X1 and f.GetReference() not in CARD_SPECIFIC and not f.IsFlipped():
            core[f.GetReference()] = f
    by = _pads_by_net(netlist)
    inner = {n for n, pads in by.items() if pads and all(r in core for r, _ in pads) and not n.startswith('unconnected-')}
    assert not (inner & set(RAILS))
    inrange = lambda t: (X0 <= t.GetPosition().x / NM <= X1) if _is_via(t) else (X0 <= t.GetStart().x / NM <= X1 and X0 <= t.GetEnd().x / NM <= X1)
    keep = set()
    for t in b.GetTracks():
        if t.GetNetname() in inner:
            assert inrange(t), 'copper of %s outside the block' % t.GetNetname()
            keep.add(t.m_Uuid.AsString())
    zones = [z for z in b.Zones() if z.GetZoneName() in ZONES]
    for rail in RAILS:
        pads = [p for f in core.values() for p in f.Pads() if p.GetNetname() == rail]
        mine = [t for t in b.GetTracks() if t.GetNetname() == rail]
        tr = [t for t in mine if not _is_via(t) and inrange(t)]
        vi = [t for t in mine if _is_via(t) and inrange(t)]
        partly = [t for t in mine if not _is_via(t) and not inrange(t)
                  and min(t.GetStart().x, t.GetEnd().x) / NM <= X1 and max(t.GetStart().x, t.GetEnd().x) / NM >= X0]
        tr += [t for t in partly if _trim(t, tr, vi, pads)]
        tr, used = _prune(tr, vi, pads, [z for z in zones if z.GetNetname() == rail])
        for t in tr + (vi if rail == 'GND' else used): keep.add(t.m_Uuid.AsString())      # a ground via alone still ties the planes
    drop = [f for f in b.GetFootprints() if f.GetReference() not in core]
    drop += [t for t in b.GetTracks() if t.m_Uuid.AsString() not in keep]
    drop += [z for z in b.Zones() if z.GetZoneName() not in ZONES]
    drop += [d for d in b.GetDrawings() if not (d.GetClass() == 'PCB_TEXT' and d.GetText() in TEXTS)]
    for g in list(b.Groups()): drop.append(g)
    n_tr = sum(1 for t in b.GetTracks() if t.m_Uuid.AsString() in keep and not _is_via(t)); n_vi = len(keep) - n_tr
    for it in drop: b.Remove(it)                              # removals last: the board is not read again after them
    tb = b.GetTitleBlock(); tb.SetTitle('lilypad core block'); tb.SetRevision(''); tb.SetComment(0, 'fragment: see core_block.py')
    pcbnew.SaveBoard(out, b)
    for ext in ('.kicad_pro', '.kicad_prl'):                  # written along with it: a fragment has no project
        p = out[:-len('.kicad_pcb')] + ext
        if os.path.exists(p): os.remove(p)
    print('core block: %d parts, %d nets of its own, %d tracks, %d vias -> %s' % (len(core), len(inner), n_tr, n_vi, os.path.basename(out)))


class Block:
    def __init__(self, path=FRAGMENT):
        self.b = pcbnew.LoadBoard(path)
        self.fps = sorted(self.b.GetFootprints(), key=lambda f: f.GetReference())
        self.refs = [f.GetReference() for f in self.fps]

    def box(self, dx=0.0, dy=0.0):
        xs, ys = [], []
        for f in self.fps:
            bb = f.GetBoundingBox(False); xs += [bb.GetLeft() / NM, bb.GetRight() / NM]; ys += [bb.GetTop() / NM, bb.GetBottom() / NM]
        return min(xs) + dx, min(ys) + dy, max(xs) + dx, max(ys) + dy

    def place(self, B, dx, dy):
        """Every part of the block on the card B (a boardlib.Board), moved by (dx, dy), with the texts the fragment
        shows for it. Returns their references."""
        off = pcbnew.VECTOR2I(mm(dx), mm(dy))
        for f in self.fps:
            ref = f.GetReference(); c = B.comps.get(ref)
            assert c is not None, 'the card has no %s' % ref
            assert c['footprint'] == _fpid(f) and c['value'] == f.GetValue() and c['sheetname'].strip('/') == f.GetSheetname().strip('/'), \
                '%s is not the same part on the card and in the core block' % ref
            x, y = _xy(f.GetPosition())
            fp = B.place(ref, x + dx, y + dy, f.GetOrientationDegrees())
            for src, dst in ((f.Reference(), fp.Reference()), (f.Value(), fp.Value())):
                dst.SetVisible(src.IsVisible()); dst.SetLayer(src.GetLayer()); dst.SetTextSize(src.GetTextSize())
                dst.SetTextThickness(src.GetTextThickness()); dst.SetTextAngle(src.GetTextAngle())
                dst.SetHorizJustify(src.GetHorizJustify()); dst.SetVertJustify(src.GetVertJustify()); dst.SetKeepUpright(src.IsKeepUpright())
                dst.SetPosition(src.GetPosition() + off)
        for d in self.b.GetDrawings():
            if d.GetClass() == 'PCB_TEXT':
                x, y = _xy(d.GetPosition())
                t = B.text(d.GetText(), x + dx, y + dy, d.GetTextSize().x / NM, d.GetLayer(), d.GetTextAngleDegrees())
                t.SetTextThickness(d.GetTextThickness())
        return list(self.refs)

    def netmap(self, B):
        """Net of the fragment -> net of the card, through the pads: the names need not be the same."""
        m = {}
        for f in self.fps:
            for p in f.Pads():
                n = p.GetNetname()
                if not n: continue
                cn = B.pin_net.get((f.GetReference(), p.GetNumber()))
                assert cn is not None, 'pad %s.%s has no net on the card' % (f.GetReference(), p.GetNumber())
                assert m.setdefault(n, cn) == cn, 'net %s of the core block is split on the card: %s and %s' % (n, m[n], cn)
        return m

    def copper(self, B, dx, dy):
        """The tracks, vias and zone of the block on the card B, moved by (dx, dy). Returns (tracks, vias)."""
        b = B.b; m = self.netmap(B); nt = nv = 0
        P = lambda p: pcbnew.VECTOR2I(p.x + mm(dx), p.y + mm(dy))
        for t in self.b.GetTracks():
            net = B.net(m[t.GetNetname()])
            if _is_via(t):
                v = pcbnew.PCB_VIA(b); v.SetPosition(P(t.GetPosition())); v.SetViaType(pcbnew.VIATYPE_THROUGH)
                v.SetLayerPair(pcbnew.F_Cu, pcbnew.B_Cu); v.SetWidth(pcbnew.F_Cu, t.GetWidth(pcbnew.F_Cu)); v.SetDrill(t.GetDrill()); v.SetNet(net); b.Add(v); nv += 1
            else:
                s = pcbnew.PCB_TRACK(b); s.SetLayer(t.GetLayer()); s.SetStart(P(t.GetStart())); s.SetEnd(P(t.GetEnd()))
                s.SetWidth(t.GetWidth()); s.SetNet(net); b.Add(s); nt += 1
        for z in self.b.Zones():
            n = pcbnew.ZONE(b); n.SetLayer(z.GetLayer()); n.SetNet(B.net(m[z.GetNetname()])); n.SetZoneName(z.GetZoneName())
            n.SetAssignedPriority(z.GetAssignedPriority()); n.SetLocalClearance(z.GetLocalClearance()); n.SetMinThickness(z.GetMinThickness())
            n.SetPadConnection(z.GetPadConnection()); n.SetThermalReliefGap(z.GetThermalReliefGap()); n.SetThermalReliefSpokeWidth(z.GetThermalReliefSpokeWidth())
            n.SetIslandRemovalMode(z.GetIslandRemovalMode())
            o = z.Outline(); no = n.Outline(); no.NewOutline()
            for i in range(o.TotalVertices()): no.Append(o.CVertex(i).x + mm(dx), o.CVertex(i).y + mm(dy))
            b.Add(n)
        return nt, nv

    def zone_boxes(self, dx=0.0, dy=0.0):
        out = []
        for z in self.b.Zones():
            bb = z.GetBoundingBox(); out.append((z.GetZoneName(), bb.GetLeft() / NM + dx, bb.GetTop() / NM + dy, bb.GetRight() / NM + dx, bb.GetBottom() / NM + dy))
        return out


def check(card, dx=0.0, dy=0.0):
    blk = Block(); b = pcbnew.LoadBoard(card); fp = {f.GetReference(): f for f in b.GetFootprints()}; bad = []
    for f in blk.fps:
        g = fp.get(f.GetReference())
        if g is None: bad.append('%s missing' % f.GetReference()); continue
        (x, y), (gx, gy) = _xy(f.GetPosition()), _xy(g.GetPosition())
        if abs(x + dx - gx) > 0.001 or abs(y + dy - gy) > 0.001 or abs((f.GetOrientationDegrees() - g.GetOrientationDegrees() + 180) % 360 - 180) > 0.01 or _fpid(f) != _fpid(g):
            bad.append('%s moved: block (%.3f, %.3f, %.0f), card (%.3f, %.3f, %.0f)' % (f.GetReference(), x + dx, y + dy, f.GetOrientationDegrees(), gx, gy, g.GetOrientationDegrees()))
    q = lambda v: int(round(v * 1000))
    vias = {(q(t.GetPosition().x / NM), q(t.GetPosition().y / NM), q(t.GetWidth(pcbnew.F_Cu) / NM)) for t in b.GetTracks() if _is_via(t)}
    segs = [(t.GetLayer(), _xy(t.GetStart()), _xy(t.GetEnd()), q(t.GetWidth() / NM)) for t in b.GetTracks() if not _is_via(t)]

    def found(t):                                             # a track of the fragment may be a piece of a longer one of the card
        if _is_via(t): return (q(t.GetPosition().x / NM + dx), q(t.GetPosition().y / NM + dy), q(t.GetWidth(pcbnew.F_Cu) / NM)) in vias
        (ax, ay), (bx, by) = _xy(t.GetStart()), _xy(t.GetEnd())
        return any(l == t.GetLayer() and w == q(t.GetWidth() / NM) and _seg_dist(ax + dx, ay + dy, *a, *c) < 0.002
                   and _seg_dist(bx + dx, by + dy, *a, *c) < 0.002 for l, a, c, w in segs)
    lost = [t for t in blk.b.GetTracks() if not found(t)]
    print('%s: %d parts of the core block, %d moved or missing; %d of its %d tracks and vias not found' % (os.path.basename(card), len(blk.fps), len(bad), len(lost), len(blk.b.GetTracks())))
    for m_ in bad[:20]: print('  ', m_)
    return not bad and not lost


if __name__ == '__main__':
    a = sys.argv[1:]
    if a and a[0] == 'extract': extract(a[1], a[2])
    elif a and a[0] == 'check': sys.exit(0 if check(a[1], *(float(v) for v in a[2:4])) else 1)
    else: sys.exit(__doc__ or 'usage: core_block.py extract card.kicad_pcb netlist.xml | check card.kicad_pcb [dx dy]')
