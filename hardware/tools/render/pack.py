"""Gathers the parts for Blender, in millimetres, one mesh per material.

    python pack.py            # needs numpy, trimesh, cascadio, ezdxf, shapely

Reads work/*.bin, written by fusion_export.py from three designs (pixfrog_rack,
pixfrog_satellite, and the `assembly` of the bar with its cards), and the files of
../../meca/pixfrog_led_bar/model. Writes work/<set>.npz, work/<set>.json and work/sections.json.
"""
import json
import os

import cascadio
import ezdxf
import numpy as np
import trimesh
from ezdxf import path as dxfpath
from shapely.geometry import LineString, Polygon
from shapely.ops import linemerge, polygonize

HERE = os.path.dirname(os.path.abspath(__file__))
WORK = os.path.join(HERE, 'work')
MODEL = os.path.join(HERE, '..', '..', 'meca', 'pixfrog_led_bar', 'model')
LEVER = '5'                                # of the six levers of the file, the one kept


def weld(v, t):
    """Merge the vertices that share a place: Blender then computes its own normals."""
    u, inv = np.unique(np.round(v, 4), axis=0, return_inverse=True)
    t = inv.reshape(-1)[t]
    ok = (t[:, 0] != t[:, 1]) & (t[:, 1] != t[:, 2]) & (t[:, 0] != t[:, 2])
    return u.astype(np.float32), t[ok].astype(np.int32)


def read(design):
    """The meshes of a design, in mm."""
    buf = np.fromfile(f'{WORK}/{design}.bin', dtype=np.uint8)
    for i in json.load(open(f'{WORK}/{design}.json', encoding='utf-8')):
        o, n = i['at'], 12 * i['nv']
        yield (i, buf[o:o + n].view('<f4').reshape(-1, 3).astype(np.float64) * 10.0,
               buf[o + n:o + n + 12 * i['nt']].view('<i4').reshape(-1, 3))


def save(name, groups):
    arrays, meta = {}, []
    for k, (g, parts) in enumerate(sorted(groups.items())):
        vs, ts, off = [], [], 0
        for v, t in parts:
            v, t = weld(v, t)
            vs.append(v)
            ts.append(t + off)
            off += len(v)
        arrays[f'v{k}'], arrays[f't{k}'] = np.concatenate(vs), np.concatenate(ts)
        meta.append({'group': g[0], 'color': g[1]})
    np.savez_compressed(f'{WORK}/{name}.npz', **arrays)
    json.dump(meta, open(f'{WORK}/{name}.json', 'w'))
    v = np.concatenate([arrays[f'v{k}'] for k in range(len(meta))])
    print(f'{name}: {len(meta)} materials, {sum(len(arrays[f"t{k}"]) for k in range(len(meta)))} triangles,',
          v.min(0).round(1).tolist(), v.max(0).round(1).tolist())


def pick(name, design, group, move, keep=lambda i: True):
    groups = {}
    for i, v, t in read(design):
        g = group(i) if keep(i) else None
        if g:
            groups.setdefault((g, tuple(i['colour'])), []).append((move(v), t))
    save(name, groups)


# ------------------------------------------------ Fusion is Y up. Here x is right, z up.
def rack_move(v):                          # front at y = 0
    return np.stack([v[:, 0], -v[:, 2], v[:, 1]], 1) + np.array([-212.5, 203.1, 0.8])


def rack_group(i):
    p, look = i['path'], i['look']
    if any(s in p for s in ('captive', 'assembly (', 'S-15-5', 'seesaw', 'UI_holder')):
        return None                        # inside the closed case
    if i['name'].endswith(':face'):
        return {'Aluminium - gravure': 'marking', 'Affichage - pixfrog': 'screen', 'Aluminium - Poli': 'xlr_steel'}.get(look)
    if p.startswith('rack_1U'):
        return 'case'
    if p.startswith('knob'):
        return 'knob_led' if 'LED' in look else 'knob'
    if 'XLR' in p:
        return 'xlr_black' if max(i['colour']) < 60 else 'xlr_metal'
    return 'tft' if 'tft' in p else 'power_inlet'


def satellite_move(v):                     # centred, on its feet, the signal coming in at -x
    return np.stack([v[:, 0] - 103.4, -v[:, 2] + 24.5, v[:, 1] + 30.3], 1)


def satellite_group(i):
    p, look = i['path'], i['look']
    if 'S-300W' in p or 'pixfrog_satellite_v1' in p:
        return None                        # inside the closed case
    if i['name'].endswith(':face'):
        return 'text_green' if look == 'ABS (vert)' else 'xlr_black' if 'noir' in look else 'xlr_metal'
    if p.startswith(('cover', 'base')):
        return {'ABS (blanc)': 'text_white', 'ABS (vert)': 'text_green'}.get(look, 'case')
    return 'powercon_blue' if 'NAC3MPXXA' in p else 'powercon_grey' if 'NAC3MPXXB' in p else 'xlr_metal'


def bar_move(v):                           # the axes of the mount: x along the bar, z = 0 at the back of the profile
    return np.stack([-v[:, 2], v[:, 0] - 11.5, -25.2 - v[:, 1]], 1)


def printed_parts():
    groups = {}
    for n in ('corps', 'leviers_1_a_6', 'adaptateur_crochet', 'vis_m10', 'rondelle_m10', 'tige_m10', 'ecrou_m10', 'crochet_schema'):
        glb = f'{WORK}/{n}.glb'
        cascadio.step_to_glb(f'{MODEL}/{n}.step', glb, tol_linear=0.02, tol_angular=0.15)
        s = trimesh.load(glb)
        if n.startswith('leviers'):
            n = 'levier'
            T, key = s.graph[LEVER]
            g = s.geometry[key].copy()
            g.apply_transform(T)
        else:
            g = s.to_geometry()
        groups[(n, (128, 128, 128))] = [(np.asarray(g.vertices) * 1000.0, np.asarray(g.faces))]
    save('mount', groups)


def sections():
    out = {}
    for n in ('linea20', 'diffuseur_e7'):
        lines = [[(round(v.x, 3), round(v.y, 3)) for v in dxfpath.make_path(e).flattening(0.01)]
                 for e in ezdxf.readfile(f'{MODEL}/{n}.dxf').modelspace()]
        m = linemerge([LineString(p) for p in lines]) if len(lines) > 1 else None
        s = Polygon(lines[0]) if m is None else max(polygonize([m] if m.geom_type == 'LineString' else m), key=lambda q: q.area)
        assert s.is_valid and not s.interiors
        out[n] = list(s.exterior.coords)[:-1]
        print(f'{n}: section {s.area:.1f} mm2')
    json.dump(out, open(f'{WORK}/sections.json', 'w'))


if __name__ == '__main__':
    pick('rack', 'pixfrog_rack', rack_group, rack_move)
    pick('satellite', 'pixfrog_satellite', satellite_group, satellite_move)
    pick('led_card', 'assembly', lambda i: 'board', bar_move, lambda i: i['path'].startswith('pixfrog_pcb_led_120:1'))
    pick('lilypad', 'assembly', lambda i: 'board', bar_move, lambda i: i['path'].startswith('pixfrog_lilypad_led'))
    printed_parts()
    sections()
