# Fetch the JLCPCB / EasyEDA (LCSC) footprint data and 3D models (STEP + OBJ) of a list of LCSC
# part numbers, for the 3D view of the boards. Source: JLCEDA/EasyEDA Official Library
# (https://lceda.cn/, https://easyeda.com) - the models stay the property of JLCEDA/EasyEDA.
# Writes <out>/<LCSC>.step, <out>/<LCSC>.obj, <out>/<LCSC>.json (raw API answer) and
# <out>/index.json: per part the EasyEDA footprint pads (mm, relative to the footprint origin,
# y down), the 3D model placement (c_origin -> offset, z, rotation) and the model bounding boxes
# (from the OBJ and from the STEP point cloud) so that attach_models.py can place the STEP on our
# own KiCad footprints. usage: fetch_easyeda_models.py out_dir C1234 C5678 ...  (or a file of ids)
import sys, os, json, re, time, urllib.request
out = sys.argv[1]; os.makedirs(out, exist_ok=True)
ids = []
for a in sys.argv[2:]:
    if os.path.isfile(a): ids += [l.strip() for l in open(a) if l.strip()]
    else: ids.append(a)
API = "https://easyeda.com/api/products/%s/components?version=6.4.19.5"
OBJ = "https://modules.easyeda.com/3dmodel/%s"
STEP = "https://modules.easyeda.com/qAxj6KHrDKw4blvCG8QJPs7Y/%s"
U = 0.254   # one EasyEDA canvas unit = 10 mil

def get(url, binary=False):
    req = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0 (pixfrog lilypad model fetch)"})
    with urllib.request.urlopen(req, timeout=60) as r:
        data = r.read()
    return data if binary else data.decode("utf-8", "replace")

def bbox_obj(txt):
    xs, ys, zs = [], [], []
    for line in txt.splitlines():
        if line.startswith("v "):
            p = line.split()
            xs.append(float(p[1])); ys.append(float(p[2])); zs.append(float(p[3]))
    if not xs: return None
    return [min(xs), min(ys), min(zs), max(xs), max(ys), max(zs)]

def bbox_step(txt):
    xs, ys, zs = [], [], []
    for m in re.finditer(r"CARTESIAN_POINT\s*\(\s*'[^']*'\s*,\s*\(\s*([-+0-9.Ee]+)\s*,\s*([-+0-9.Ee]+)\s*,\s*([-+0-9.Ee]+)\s*\)", txt):
        xs.append(float(m.group(1))); ys.append(float(m.group(2))); zs.append(float(m.group(3)))
    if not xs: return None
    return [min(xs), min(ys), min(zs), max(xs), max(ys), max(zs)]

index = {}
if os.path.exists(os.path.join(out, "index.json")):
    index = json.load(open(os.path.join(out, "index.json"), encoding="utf-8"))
for lcsc in ids:
    if lcsc in index and index[lcsc].get("step_bytes"):
        print(lcsc, "cached"); continue
    rec = dict(lcsc=lcsc)
    try:
        js = get(API % lcsc)
        open(os.path.join(out, lcsc + ".json"), "w", encoding="utf-8").write(js)
        d = json.loads(js)
        res = d.get("result") or {}
        rec["title"] = res.get("title"); rec["package"] = (res.get("dataStr") or {}).get("head", {}).get("c_para", {}).get("package")
        pdt = (res.get("packageDetail") or {}).get("dataStr") or {}
        head = pdt.get("head", {})
        ox, oy = float(head.get("x", 0)), float(head.get("y", 0))
        rec["fp_title"] = (res.get("packageDetail") or {}).get("title")
        pads = []; model = None
        for s in pdt.get("shape", []):
            if s.startswith("PAD~"):
                f = s.split("~")
                shape, cx, cy, w, h, layer, net, num, hole_r = f[1], float(f[2]), float(f[3]), float(f[4]), float(f[5]), f[6], f[7], f[8], f[9]
                rot = float(f[11]) if len(f) > 11 and f[11] not in ("",) else 0.0
                pads.append(dict(num=num, x=round((cx - ox) * U, 4), y=round((cy - oy) * U, 4), w=round(w * U, 3), h=round(h * U, 3),
                                 shape=shape, layer=layer, hole_d=round(2 * float(hole_r or 0) * U, 3), rot=rot))
            elif s.startswith("SVGNODE~"):
                try:
                    a = json.loads(s.split("~", 1)[1]).get("attrs", {})
                except Exception:
                    continue
                if a.get("uuid") and a.get("c_etype") == "outline3D":
                    co = [float(v) for v in a.get("c_origin", "%s,%s" % (ox, oy)).split(",")]
                    cr = [float(v) for v in a.get("c_rotation", "0,0,0").split(",")]
                    model = dict(uuid=a["uuid"], title=a.get("title"), origin_mm=[round((co[0] - ox) * U, 4), round((co[1] - oy) * U, 4)],
                                 z_mm=round(float(a.get("z", 0) or 0) * U, 4), rotation=cr)
        rec["pads"] = pads; rec["model"] = model
        if model:
            try:
                stp = get(STEP % model["uuid"], binary=True)
                if stp[:9] == b"ISO-10303":
                    open(os.path.join(out, lcsc + ".step"), "wb").write(stp)
                    rec["step_bytes"] = len(stp); rec["bbox_step"] = bbox_step(stp.decode("utf-8", "replace"))
                else:
                    rec["step_error"] = "not a STEP file (%d bytes)" % len(stp)
            except Exception as e:
                rec["step_error"] = str(e)
            try:
                obj = get(OBJ % model["uuid"])
                if obj.lstrip().startswith(("v ", "#", "mtllib", "newmtl", "o ", "g ")):
                    open(os.path.join(out, lcsc + ".obj"), "w", encoding="utf-8").write(obj)
                    rec["obj_bytes"] = len(obj); rec["bbox_obj"] = bbox_obj(obj)
                else:
                    rec["obj_error"] = "not an OBJ (%d bytes)" % len(obj)
            except Exception as e:
                rec["obj_error"] = str(e)
        print(lcsc, rec.get("title"), "| fp", rec.get("fp_title"), "| pads", len(pads), "| model", (model or {}).get("title"),
              "| step", rec.get("step_bytes", rec.get("step_error")), "| obj", rec.get("obj_bytes", rec.get("obj_error")))
    except Exception as e:
        rec["error"] = str(e); print(lcsc, "ERROR", e)
    index[lcsc] = rec
    json.dump(index, open(os.path.join(out, "index.json"), "w", encoding="utf-8"), indent=1)
    time.sleep(float(os.environ.get("SLEEP", "2.5")))
print("done", len(ids))
