# pixfrog V2 boards: will JLCPCB put the parts the way the board expects them? Each footprint of the JLCPCB library
# is put where the position file says (centre, angle, side) and its pads are compared, number by number, with the pads
# of the board. It is the check the placement viewer of JLCPCB allows by eye, done on every pad.
# Written for the shield V2; it works on any board whose footprints carry their LCSC code (lilypad LED card).
#
# usage (python of KiCad 10): jlc_check_v2.py board.kicad_pcb positions.csv easyeda_dir
#   positions.csv: the position file of the Fabrication Toolkit plugin (production/positions.csv)
#   easyeda_dir:   one file <LCSC code>.json per part, the footprint of the JLCPCB library as their editor serves it:
#                  curl -A "Mozilla/5.0 (footprint fetch)" -o C12624.json \
#                       "https://easyeda.com/api/products/C12624/components?version=6.4.19.5"
#                  (the server refuses a bare "Mozilla/5.0", and a burst of requests: a few per minute).
#                  A part without its file is not checked, and is listed.
#
# How JLCPCB reads the file, as their viewer showed on the shield: angles turn counter-clockwise seen from above; a
# part of the bottom side is turned in its own view, then mirrored left to right.
# Exit code 1 when a pad of a part misses every pad of the board by more than 0.45 mm. Pads that land on a pad of
# another number are listed with the pin name JLCPCB gives them and the net of the board pad: that is wrong for a part
# with a pin 1, harmless when only the numbering differs (an LED whose pin 1 is the anode at JLCPCB and the cathode
# in KiCad, the pads of one drain or one shell, mounting pads) or when the part is the same turned half a turn
# (resistor array, plain header).
import sys, os, json, math, csv, collections
import pcbnew
NM = 1e6
board, pos, eedir = sys.argv[1:4]
b = pcbnew.LoadBoard(board); aux = b.GetDesignSettings().GetAuxOrigin()
fps = {f.GetReference().upper(): f for f in b.GetFootprints()}
CODE_FIELDS = ('LCSC PN', 'LCSC', 'LCSC Part #', 'LCSC Part', 'JLCPCB Part #')        # as the plugin looks for it


def rot(x, y, deg):                                             # counter-clockwise on screen, y down
    t = math.radians(deg); c, s = math.cos(t), math.sin(t)
    return x * c + y * s, -x * s + y * c


def code_of(fp):
    for k in CODE_FIELDS:
        if fp.HasField(k) and fp.GetField(k).GetText(): return fp.GetField(k).GetText()
    return ''


def jlc_part(lcsc, cache={}):
    """([(pad number, x, y)] in mm about the origin of the JLCPCB footprint, y down, {pad number: pin name}); None without the file"""
    if lcsc not in cache:
        path = os.path.join(eedir, lcsc + '.json'); cache[lcsc] = None
        if os.path.isfile(path) and os.path.getsize(path) > 2000:
            r = json.load(open(path, encoding='utf-8'))['result']; ds = r['packageDetail']['dataStr']
            ox, oy = float(ds['head']['x']), float(ds['head']['y'])          # unit: 10 mil
            pads = [(f[8], (float(f[2]) - ox) * 0.254, (float(f[3]) - oy) * 0.254) for f in (s.split('~') for s in ds['shape']) if f[0] == 'PAD']
            pins = {}
            for sh in r['dataStr']['shape']:                                 # pins of the symbol: P~...^^...^^...^^name^^number
                seg = sh.split('^^')
                if sh.startswith('P~') and len(seg) > 4:
                    try: pins[seg[4].split('~')[4]] = seg[3].split('~')[4]
                    except IndexError: pass
            cache[lcsc] = (pads, pins)
    return cache[lcsc]


res = collections.OrderedDict(); nodata = collections.defaultdict(list)
for row in sorted(csv.DictReader(open(pos, encoding='utf-8-sig')), key=lambda r: r['Designator']):
    fp = fps[row['Designator']]; lcsc = code_of(fp)
    part = jlc_part(lcsc)
    if not part: nodata[lcsc or '(no code)'].append(row['Designator']); continue
    ep, pins = part
    cx, cy, a = float(row['Mid X']) + aux.x / NM, -float(row['Mid Y']) + aux.y / NM, float(row['Rotation'])
    pads = [(p.GetNumber(), p.GetPosition().x / NM, p.GetPosition().y / NM, p.GetNetname().split('/')[-1]) for p in fp.Pads()]
    worst = 0.0; other = []
    for n, x, y in ep:
        x, y = rot(x, y, a)
        if row['Layer'] == 'bottom': x = -x
        x += cx; y += cy
        kn, kx, ky, net = min(pads, key=lambda k: math.hypot(k[1] - x, k[2] - y)); worst = max(worst, math.hypot(kx - x, ky - y))
        if n.isdigit() and n != '0' and kn != n:
            other.append('%s%s on %s[%s]' % (n, ('(' + pins[n] + ')') if pins.get(n, n) != n else '', kn, net))
    key = (str(fp.GetFPID().GetLibItemName()), lcsc, row['Layer'])
    res.setdefault(key, []).append((row['Designator'], worst, other))
bad = 0
for (name, lcsc, layer), rs in sorted(res.items()):
    off = [r[0] for r in rs if r[1] > 0.45]; num = [r for r in rs if r[1] <= 0.45 and r[2]]
    bad += len(off)
    print('%-48s %-10s %-6s %2d parts, worst pad %.2f mm%s%s' % (name[:48], lcsc, layer, len(rs), max(r[1] for r in rs),
          ('  OFF THE PADS: ' + ' '.join(off)) if off else '', ('  other pad numbers: ' + ' '.join(r[0] for r in num)) if num else ''))
    if num: print('      %s: JLCPCB pad%s %s%s' % (num[0][0], '' if len(num[0][2]) == 1 else 's', ', '.join(num[0][2][:6]), ' ...' if len(num[0][2]) > 6 else ''))
for lcsc, refs in sorted(nodata.items()): print('not checked, no file %s.json: %s' % (lcsc, ' '.join(refs)))
print('%d parts checked, %d off their pads' % (sum(len(v) for v in res.values()), bad))
sys.exit(1 if bad else 0)
