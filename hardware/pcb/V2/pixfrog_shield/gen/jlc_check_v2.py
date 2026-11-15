# pixfrog shield V2: will JLCPCB put the parts the way the board expects them? Each footprint of the JLCPCB library
# is put where the position file says (centre, angle, side) and its pads are compared, number by number, with the pads
# of the board. It is the check the placement viewer of JLCPCB allows by eye, done on every pad.
#
# usage (python of KiCad 10): jlc_check_v2.py board.kicad_pcb positions.csv easyeda_dir
#   positions.csv: the position file of the Fabrication Toolkit plugin (production/positions.csv)
#   easyeda_dir:   one file <LCSC code>.json per part, the footprint of the JLCPCB library as their editor serves it:
#                  curl -A "Mozilla/5.0 (footprint fetch)" -o C12624.json \
#                       "https://easyeda.com/api/products/C12624/components?version=6.4.19.5"
#                  (the server refuses a bare "Mozilla/5.0"). A part without its file is not checked, and is listed.
#
# How JLCPCB reads the file, as their viewer showed on this board: angles turn counter-clockwise seen from above; a
# part of the bottom side is turned in its own view, then mirrored left to right.
# Exit code 1 when a pad of a part misses every pad of the board by more than 0.45 mm. Pads that land on a pad of
# another number are listed too: that is wrong for a part with a pin 1, harmless for a part that is the same turned
# half a turn (resistor array, plain header).
import sys, os, json, math, csv, collections
import pcbnew
NM = 1e6
board, pos, eedir = sys.argv[1:4]
b = pcbnew.LoadBoard(board); aux = b.GetDesignSettings().GetAuxOrigin()
fps = {f.GetReference().upper(): f for f in b.GetFootprints()}


def rot(x, y, deg):                                             # counter-clockwise on screen, y down
    t = math.radians(deg); c, s = math.cos(t), math.sin(t)
    return x * c + y * s, -x * s + y * c


def jlc_pads(lcsc, cache={}):
    """[(number, x, y)] in mm about the origin of the JLCPCB footprint, y down; None without the file"""
    if lcsc not in cache:
        path = os.path.join(eedir, lcsc + '.json'); cache[lcsc] = None
        if os.path.isfile(path) and os.path.getsize(path) > 2000:
            ds = json.load(open(path, encoding='utf-8'))['result']['packageDetail']['dataStr']
            ox, oy = float(ds['head']['x']), float(ds['head']['y'])          # unit: 10 mil
            cache[lcsc] = [(f[8], (float(f[2]) - ox) * 0.254, (float(f[3]) - oy) * 0.254)
                           for f in (s.split('~') for s in ds['shape']) if f[0] == 'PAD']
    return cache[lcsc]


res = collections.OrderedDict(); nodata = collections.defaultdict(list)
for row in sorted(csv.DictReader(open(pos, encoding='utf-8-sig')), key=lambda r: r['Designator']):
    fp = fps[row['Designator']]; lcsc = fp.GetField('LCSC PN').GetText() if fp.HasField('LCSC PN') else ''
    ep = jlc_pads(lcsc)
    if not ep: nodata[lcsc or '(no code)'].append(row['Designator']); continue
    cx, cy, a = float(row['Mid X']) + aux.x / NM, -float(row['Mid Y']) + aux.y / NM, float(row['Rotation'])
    pads = [(p.GetNumber(), p.GetPosition().x / NM, p.GetPosition().y / NM) for p in fp.Pads()]
    worst = 0.0; other = 0
    for n, x, y in ep:
        x, y = rot(x, y, a)
        if row['Layer'] == 'bottom': x = -x
        x += cx; y += cy
        kn, kx, ky = min(pads, key=lambda k: math.hypot(k[1] - x, k[2] - y)); worst = max(worst, math.hypot(kx - x, ky - y))
        if n.isdigit() and n != '0' and kn != n: other += 1
    key = (str(fp.GetFPID().GetLibItemName()), lcsc, row['Layer'])
    res.setdefault(key, []).append((row['Designator'], worst, other))
bad = 0
for (name, lcsc, layer), rs in sorted(res.items()):
    off = [r[0] for r in rs if r[1] > 0.45]; num = [r[0] for r in rs if r[1] <= 0.45 and r[2]]
    bad += len(off)
    print('%-48s %-10s %-6s %2d parts, worst pad %.2f mm%s%s' % (name[:48], lcsc, layer, len(rs), max(r[1] for r in rs),
          ('  OFF THE PADS: ' + ' '.join(off)) if off else '', ('  other pad numbers: ' + ' '.join(num)) if num else ''))
for lcsc, refs in sorted(nodata.items()): print('not checked, no file %s.json: %s' % (lcsc, ' '.join(refs)))
print('%d parts checked, %d off their pads' % (sum(len(v) for v in res.values()), bad))
sys.exit(1 if bad else 0)
