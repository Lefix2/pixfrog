# Shared helpers of the V1 board scripts (KiCad 10 python, no GUI): bring a board in line with the netlist exported from
# its schematic (footprints, values, fields, symbol paths, pad nets), then place parts and draw copper by coordinates.
# The schematic stays the reference: nothing here edits it. Netlist: kicad-cli sch export netlist --format kicadxml.
import os
import xml.etree.ElementTree as ET
import pcbnew

KSHARE = os.path.join('C:/Program Files/KiCad/10.0/share/kicad', 'footprints')
mm = pcbnew.FromMM
NM = 1e6
F, Bk = pcbnew.F_Cu, pcbnew.B_Cu
V2 = lambda x, y: pcbnew.VECTOR2I(mm(x), mm(y))


def read_netlist(path):
    root = ET.parse(path).getroot()
    pin_net = {}
    for net in root.find('nets'):
        for node in net.findall('node'):
            pin_net[(node.get('ref'), node.get('pin'))] = net.get('name')
    comps = {}
    for c in root.find('components'):
        sp = c.find('sheetpath'); ts = c.findtext('tstamps')
        fields = {f.get('name'): (f.text or '') for f in c.find('fields')} if c.find('fields') is not None else {}
        props = {p.get('name'): (p.get('value') or '') for p in c.findall('property')}
        comps[c.get('ref')] = dict(path=(sp.get('tstamps') if sp is not None else '/') + ts, value=c.findtext('value') or '',
                                   footprint=c.findtext('footprint') or '', fields=fields, props=props,
                                   sheetname=sp.get('names') if sp is not None else '/',
                                   description=c.findtext('description') or '', datasheet=c.findtext('datasheet') or '')
    return comps, pin_net


def fpid(fp):
    i = fp.GetFPID()
    return '%s:%s' % (i.GetLibNickname(), i.GetLibItemName())


def strip(src, netlist, dst, keep_tracks=False):
    """Pass 1: remove the copper (tracks, vias) and every footprint the netlist no longer has or has with another
    footprint. Saved to dst: pcbnew does not like a board being read again after removals."""
    comps, _ = read_netlist(netlist)
    b = pcbnew.LoadBoard(src)
    gone = [f for f in b.GetFootprints() if f.GetReference() not in comps or comps[f.GetReference()]['footprint'] != fpid(f)]
    tracks = [] if keep_tracks else list(b.GetTracks())
    names = sorted(f.GetReference() for f in gone)
    for f in gone: b.Remove(f)
    for t in tracks: b.Remove(t)
    pcbnew.SaveBoard(dst, b)
    return names, len(tracks)


class Board:
    """Pass 2: the stripped board plus the netlist."""

    def __init__(self, path, netlist, sheetfile, libdirs=()):
        """libdirs: folders that hold footprint libraries of the project (name.pretty), looked up before KiCad's own."""
        self.b = pcbnew.LoadBoard(path)
        self.comps, self.pin_net = read_netlist(netlist)
        self.sheetfile = sheetfile
        self.libdirs = tuple(libdirs) + (KSHARE,)
        self.io = pcbnew.PCB_IO_KICAD_SEXPR()
        self.fp = {f.GetReference(): f for f in self.b.GetFootprints()}
        for name in sorted(set(self.pin_net.values())):
            self.net(name)

    def net(self, name):
        n = self.b.FindNet(name)
        if n is None:
            n = pcbnew.NETINFO_ITEM(self.b, name); self.b.Add(n)
        return n

    def nn(self, ref, pin):
        return self.pin_net[(ref, pin)]

    def place(self, ref, x=None, y=None, rot=None, back=False, show_ref=False):
        """Footprint of ref: the one on the board when it is still the right one, else loaded from the KiCad library.
        Position and angle are applied when given."""
        c = self.comps[ref]
        fp = self.fp.get(ref)
        if fp is None:
            lib, name = c['footprint'].split(':')
            where = next((d for d in self.libdirs if os.path.isdir(os.path.join(d, lib + '.pretty'))), KSHARE)
            fp = self.io.FootprintLoad(os.path.join(where, lib + '.pretty'), name)
            if fp is None: raise SystemExit('footprint not found: ' + c['footprint'])
            fp.SetFPID(pcbnew.LIB_ID(lib, name))
            self.b.Add(fp)
            assert x is not None, 'new footprint %s needs a position' % ref
            fp.SetPosition(V2(x, y))
            if back: fp.Flip(fp.GetPosition(), pcbnew.FLIP_DIRECTION_TOP_BOTTOM)
            fp.SetOrientationDegrees(rot or 0)
            fp.Reference().SetVisible(show_ref)
            fp.Value().SetVisible(False)
            self.fp[ref] = fp
        elif x is not None:
            fp.SetPosition(V2(x, y))
            if rot is not None: fp.SetOrientationDegrees(rot)
        fp.SetReference(ref); fp.SetValue(c['value'])
        fp.SetPath(pcbnew.KIID_PATH(c['path']))
        fp.SetSheetname(c['sheetname']); fp.SetSheetfile(self.sheetfile)
        fp.SetDNP('dnp' in c['props'])
        fp.SetExcludedFromBOM('exclude_from_bom' in c['props'])
        for k, v in c['fields'].items():
            if k in ('Footprint', 'Reference', 'Value'): continue
            if v or fp.HasField(k):
                fp.SetField(k, v)
                for f in fp.GetFields():
                    if f.GetName() == k: f.SetVisible(False)
        for pad in fp.Pads():
            n = self.pin_net.get((ref, pad.GetNumber()))
            pad.SetNet(self.net(n)) if n else pad.SetNetCode(0)
        return fp

    def sync(self, placement):
        """Every component of the netlist, with the positions of `placement` {ref: (x, y, rot)} where given."""
        for ref in sorted(self.comps):
            self.place(ref, *placement.get(ref, ()))
        extra = sorted(set(self.fp) - set(self.comps))
        assert not extra, 'footprints left on the board that the netlist does not have: %s' % extra

    def pad(self, ref, num):
        for p in self.fp[ref].Pads():
            if p.GetNumber() == num:
                q = p.GetPosition(); return q.x / NM, q.y / NM
        raise KeyError((ref, num))

    def pads(self, ref):
        return {p.GetNumber(): (p.GetPosition().x / NM, p.GetPosition().y / NM) for p in self.fp[ref].Pads()}

    def track(self, net, pts, w=0.25, layer=F):
        for (x1, y1), (x2, y2) in zip(pts, pts[1:]):
            t = pcbnew.PCB_TRACK(self.b); t.SetLayer(layer); t.SetStart(V2(x1, y1)); t.SetEnd(V2(x2, y2))
            t.SetWidth(mm(w)); t.SetNet(self.net(net)); self.b.Add(t)

    def via(self, net, x, y, d=0.6, drill=0.3):
        v = pcbnew.PCB_VIA(self.b); v.SetPosition(V2(x, y)); v.SetWidth(mm(d)); v.SetDrill(mm(drill))
        v.SetViaType(pcbnew.VIATYPE_THROUGH); v.SetLayerPair(F, Bk); v.SetNet(self.net(net)); self.b.Add(v)
        return v

    def stub_via(self, ref, num, x, y, w=0.3, d=0.6, drill=0.3):
        """A via next to a pad, on the pad's net, with the short track that joins them."""
        net = self.nn(ref, num)
        self.track(net, [self.pad(ref, num), (x, y)], w); self.via(net, x, y, d, drill)

    def text(self, s, x, y, size=0.8, layer=pcbnew.F_SilkS, rot=0, thick=None):
        t = pcbnew.PCB_TEXT(self.b); t.SetText(s); t.SetPosition(V2(x, y)); t.SetLayer(layer)
        t.SetTextSize(pcbnew.VECTOR2I(mm(size), mm(size))); t.SetTextThickness(mm(thick or size * 0.15))
        t.SetTextAngleDegrees(rot)
        if layer == pcbnew.B_SilkS: t.SetMirrored(True)
        self.b.Add(t); return t

    def zone(self, layer, net, pts, name, clearance=0.3, min_w=0.25, solid=False, gap=0.5, spoke=0.8, prio=0):
        z = pcbnew.ZONE(self.b); z.SetLayer(layer); z.SetNet(self.net(net)); z.SetZoneName(name)
        z.SetAssignedPriority(prio); z.SetLocalClearance(mm(clearance)); z.SetMinThickness(mm(min_w))
        z.SetPadConnection(pcbnew.ZONE_CONNECTION_FULL if solid else pcbnew.ZONE_CONNECTION_THERMAL)
        z.SetThermalReliefGap(mm(gap)); z.SetThermalReliefSpokeWidth(mm(spoke))
        z.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
        o = z.Outline(); o.NewOutline()
        for x, y in pts: o.Append(mm(x), mm(y))
        self.b.Add(z); return z

    def title(self, title, rev, date, company=''):
        tb = self.b.GetTitleBlock(); tb.SetTitle(title); tb.SetRevision(rev); tb.SetDate(date); tb.SetCompany(company)

    def save(self, out, fill=True):
        if fill: pcbnew.ZONE_FILLER(self.b).Fill(self.b.Zones())
        pcbnew.SaveBoard(out, self.b)
