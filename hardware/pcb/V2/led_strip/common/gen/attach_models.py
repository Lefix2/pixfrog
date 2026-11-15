# Give every footprint of a board a 3D model (KiCad 10 python, no GUI):
#  1. the JLCPCB / EasyEDA model of the exact LCSC part (common/lib/easyeda.3dshapes/<LCSC>.step,
#     fetched by fetch_easyeda_models.py) when the part has an LCSC field and the model was found;
#     the model is placed by matching the EasyEDA footprint pads with our KiCad footprint pads
#     (rotation 0/90/180/270 + translation), then applying EasyEDA's own model placement
#     (c_origin, z, c_rotation) and the model's bounding box (EasyEDA centres the model in XY and
#     puts its bottom at z before placing it);
#  2. otherwise the model of the KiCad library footprint (restored: the generated boards had none).
# usage: attach_models.py board.kicad_pcb out.kicad_pcb [report.json]
import sys, os, json, math
import pcbnew

src, out = sys.argv[1], sys.argv[2]
report_path = sys.argv[3] if len(sys.argv) > 3 else None
HERE = os.path.dirname(os.path.abspath(__file__))
KSHARE = r"C:\Program Files\KiCad\10.0\share\kicad\footprints"
OURLIB = os.path.normpath(os.path.join(HERE, '..', 'lib', 'pixfrog_lilypad.pretty'))
MODELDIR = os.path.normpath(os.path.join(HERE, '..', 'lib', 'easyeda.3dshapes'))
MODELREF = '${KIPRJMOD}/../common/lib/easyeda.3dshapes/'
index = json.load(open(os.path.join(MODELDIR, 'index.json'), encoding='utf-8'))
NM = 1e6

def rot(p, deg):
    x, y = p
    if deg == 0: return (x, y)
    if deg == 90: return (y, -x)          # KiCad: +90 = counter-clockwise on the (y down) screen
    if deg == 180: return (-x, -y)
    return (-y, x)

import glob
_byname = None
def lib_footprint(fpid):
    global _byname
    lib, name = fpid.split(':', 1) if ':' in fpid else ('', fpid)
    if lib:
        path = OURLIB if lib == 'pixfrog_lilypad' else os.path.join(KSHARE, lib + '.pretty')
        try:
            fp = pcbnew.FootprintLoad(path, name)
            if fp is not None: return fp
        except Exception:
            pass
    if _byname is None:                      # footprints placed without a library nickname: find them by name
        _byname = {}
        for f in glob.glob(os.path.join(KSHARE, '*.pretty', '*.kicad_mod')) + glob.glob(os.path.join(OURLIB, '*.kicad_mod')):
            _byname.setdefault(os.path.splitext(os.path.basename(f))[0], os.path.dirname(f))
    path = _byname.get(name)
    if not path: return None
    try:
        return pcbnew.FootprintLoad(path, name)
    except Exception:
        return None

import re
def svg_path_points(path):
    """End points of the M / L / A commands of an EasyEDA SVG path (arc radii and flags skipped)."""
    toks = re.findall(r'[MLAZmlaz]|-?\d+\.?\d*(?:e-?\d+)?', path)
    pts, i, cmd = [], 0, None
    while i < len(toks):
        t = toks[i]
        if t.upper() in 'MLAZ':
            cmd = t.upper(); i += 1; continue
        try:
            if cmd in ('M', 'L'):
                pts.append((float(toks[i]), float(toks[i + 1]))); i += 2
            elif cmd == 'A':
                pts.append((float(toks[i + 5]), float(toks[i + 6]))); i += 7
            else:
                i += 1
        except (IndexError, ValueError):
            break
    return pts
_gcache = {}
def easyeda_graphics_bbox(lcsc):
    """bbox centre (mm, footprint frame, y down) of the EasyEDA footprint drawings (silkscreen, outline, regions; pads excluded)."""
    if lcsc in _gcache: return _gcache[lcsc]
    out = None
    try:
        d = json.load(open(os.path.join(MODELDIR, lcsc + '.json'), encoding='utf-8'))
        pdt = ((d.get('result') or {}).get('packageDetail') or {}).get('dataStr') or {}
        head = pdt.get('head', {}); ox, oy = float(head.get('x', 0)), float(head.get('y', 0))
        U = 0.254
        xs, ys = [], []
        for s in pdt.get('shape', []):
            f = s.split('~')
            try:
                if f[0] == 'TRACK':
                    nums = [float(v) for v in f[4].split()]
                    xs += nums[0::2]; ys += nums[1::2]
                elif f[0] == 'CIRCLE':
                    cx, cy, r = float(f[1]), float(f[2]), float(f[3]); xs += [cx - r, cx + r]; ys += [cy - r, cy + r]
                elif f[0] == 'RECT':
                    x, y, w, h = float(f[1]), float(f[2]), float(f[3]), float(f[4]); xs += [x, x + w]; ys += [y, y + h]
                elif f[0] in ('ARC', 'SOLIDREGION'):
                    path = f[3] if f[0] == 'SOLIDREGION' else f[4]
                    for px, py in svg_path_points(path):
                        xs.append(px); ys.append(py)
            except Exception:
                continue
        if xs:
            out = (((min(xs) + max(xs)) / 2 - ox) * U, ((min(ys) + max(ys)) / 2 - oy) * U, (max(xs) - min(xs)) * U, (max(ys) - min(ys)) * U)
    except Exception:
        out = None
    _gcache[lcsc] = out
    return out

def kicad_graphics_bbox(fp):
    """bbox centre of the footprint's F.Fab (else F.SilkS, else F.CrtYd) drawings in its own frame."""
    for layer in (pcbnew.F_Fab, pcbnew.F_SilkS, pcbnew.F_CrtYd):
        bb = None
        for g in fp.GraphicalItems():
            if g.GetLayer() != layer or g.GetClass() == 'PCB_TEXT': continue
            b = g.GetBoundingBox()
            if bb is None: bb = pcbnew.BOX2I(b.GetPosition(), b.GetSize())
            else: bb.Merge(b)
        if bb is not None:
            return (bb.GetCenter().x / NM, bb.GetCenter().y / NM, bb.GetWidth() / NM, bb.GetHeight() / NM)
    return None

def kicad_pads(fp):
    """pad number -> (x, y) in the footprint's own frame (y down), for an unplaced library footprint."""
    out = {}
    for p in fp.Pads():
        q = p.GetPosition()
        out.setdefault(p.GetNumber(), (q.x / NM, q.y / NM))
    return out

def match(epads, kpads, eg=None, kg=None):
    """Best rotation r and translation t such that rot(E, r) + t ~ K. Returns (r, t, err, how). When several rotations fit the
    pads equally (symmetric patterns: 2xN headers, switches, 2-pad parts), the footprint drawings (body outline) decide."""
    E = {p['num']: (p['x'], p['y']) for p in epads if p['num']}
    common = [n for n in E if n in kpads]
    def body_err(r, t):
        if eg is None or kg is None: return 0.0
        gx, gy = rot((eg[0], eg[1]), r); gx += t[0]; gy += t[1]
        return math.hypot(gx - kg[0], gy - kg[1])
    cands = []
    if len(common) >= 2:
        for r in (0, 90, 180, 270):
            dx = [kpads[n][0] - rot(E[n], r)[0] for n in common]
            dy = [kpads[n][1] - rot(E[n], r)[1] for n in common]
            tx, ty = sum(dx) / len(dx), sum(dy) / len(dy)
            err = max(math.hypot(kpads[n][0] - rot(E[n], r)[0] - tx, kpads[n][1] - rot(E[n], r)[1] - ty) for n in common)
            cands.append((r, (tx, ty), err, 'pins'))
        good = [c for c in cands if c[2] < 0.35]
        if good:
            emin = min(c[2] for c in good)
            tied = [c for c in good if c[2] < emin + 0.05]
            return min(tied, key=lambda c: body_err(c[0], c[1])) if len(tied) > 1 else tied[0]
    # geometry only: centroids and the best rotation by nearest-pad distance, ties broken by the drawings
    if not E or not kpads:
        return (0, (0.0, 0.0), 9.9, 'none')
    ec = (sum(v[0] for v in E.values()) / len(E), sum(v[1] for v in E.values()) / len(E))
    kc = (sum(v[0] for v in kpads.values()) / len(kpads), sum(v[1] for v in kpads.values()) / len(kpads))
    cands = []
    for r in (0, 90, 180, 270):
        rc = rot(ec, r); t = (kc[0] - rc[0], kc[1] - rc[1])
        pts = [(rot(v, r)[0] + t[0], rot(v, r)[1] + t[1]) for v in E.values()]
        err = max(min(math.hypot(px - kx, py - ky) for (kx, ky) in kpads.values()) for (px, py) in pts)
        cands.append((r, t, err, 'shape'))
    emin = min(c[2] for c in cands)
    tied = [c for c in cands if c[2] < emin + 0.05]
    return min(tied, key=lambda c: body_err(c[0], c[1])) if len(tied) > 1 else tied[0]

b = pcbnew.LoadBoard(src)
report = []
n_easy = n_lib = n_none = 0
for fp in b.GetFootprints():
    ref = fp.GetReference(); fpid = fp.GetFPIDAsString()
    lcsc = fp.GetFieldText('LCSC') if fp.HasField('LCSC') else ''
    lf = lib_footprint(fpid)
    rec = dict(ref=ref, fpid=fpid, lcsc=lcsc, source='none')
    done = False
    ix = index.get(lcsc) if lcsc else None
    if ix and ix.get('step_bytes') and ix.get('model') and lf is not None:
        kp = kicad_pads(lf)
        eg, kg = easyeda_graphics_bbox(lcsc), kicad_graphics_bbox(lf)
        r, t, err, how = match(ix.get('pads', []), kp, eg, kg)
        m = ix['model']; bb = ix.get('bbox_obj') or [0, 0, 0, 0, 0, 0]
        cx, cy, zmin = (bb[0] + bb[3]) / 2, (bb[1] + bb[4]) / 2, bb[2]
        o = tuple(m['origin_mm']); origin_from = 'c_origin'
        if eg is not None and math.hypot(o[0] - eg[0], o[1] - eg[1]) > 1.0:            # EasyEDA's c_origin off the drawn body: centre the model on the drawings
            o = (eg[0], eg[1]); origin_from = 'drawings'
        if math.hypot(o[0], o[1]) > 20:                                           # c_origin left in another frame by EasyEDA: centre the model on the pads
            E = [(p['x'], p['y']) for p in ix.get('pads', [])]
            o = (sum(v[0] for v in E) / len(E), sum(v[1] for v in E) / len(E)) if E else (0.0, 0.0)
        ox, oy = rot(o, r); ox += t[0]; oy += t[1]                                 # model centre in our footprint frame (y down)
        kc = (sum(v[0] for v in kp.values()) / len(kp), sum(v[1] for v in kp.values()) / len(kp)) if kp else (0, 0)
        snapped = False
        if math.hypot(ox - kc[0], oy - kc[1]) < 0.6 and abs(cx) < 0.3 and abs(cy) < 0.3 and len(kp) <= 3:
            ox, oy = kc; snapped = True                                             # chip parts: EasyEDA's origin is sometimes off by a fraction of a mm
        theta = (r - m['rotation'][2]) % 360
        th = math.radians(theta)
        # offset = model centre (y up) - R(theta) * bbox centre (y up); EasyEDA centres the model before placing it
        ccx, ccy = cx * math.cos(th) - cy * math.sin(th), cx * math.sin(th) + cy * math.cos(th)
        off = (ox - ccx, -oy - ccy, m['z_mm'] - zmin)
        model = pcbnew.FP_3DMODEL()
        model.m_Filename = MODELREF + lcsc + '.step'
        model.m_Offset = pcbnew.VECTOR3D(off[0], off[1], off[2])
        model.m_Rotation = pcbnew.VECTOR3D((-m['rotation'][0]) % 360, (-m['rotation'][1]) % 360, theta)
        model.m_Scale = pcbnew.VECTOR3D(1, 1, 1)
        fp.Models().clear(); fp.Models().push_back(model)
        bodyerr = None
        if eg and kg:
            gx, gy = rot((eg[0], eg[1]), r); bodyerr = round(math.hypot(gx + t[0] - kg[0], gy + t[1] - kg[1]), 2)
        rec.update(source='easyeda', model=m.get('title'), rot=r, err=round(err, 3), how=how, snapped=snapped, body_err=bodyerr, origin_from=origin_from,
                   offset=[round(v, 3) for v in off], theta=theta)
        n_easy += 1; done = True
    if not done and lf is not None and lf.Models().size() > 0:
        fp.Models().clear()
        for m in lf.Models():
            fp.Models().push_back(m)
        rec.update(source='kicad', model=lf.Models()[0].m_Filename); n_lib += 1; done = True
    if not done:
        n_none += 1
    report.append(rec)
pcbnew.SaveBoard(out, b)
print('models: easyeda %d, kicad %d, none %d' % (n_easy, n_lib, n_none))
weak = [r for r in report if r['source'] == 'easyeda' and (r['err'] > 0.35 or r['how'] != 'pins' or (r.get('body_err') or 0) > 1.0)]
print('weak matches (check in the 3D view):', [(r['ref'], r['lcsc'], r['how'], r['err'], r.get('body_err')) for r in weak])
print('no model:', [r['ref'] for r in report if r['source'] == 'none'])
if report_path:
    json.dump(report, open(report_path, 'w', encoding='utf-8'), indent=1)
print('saved', out)
