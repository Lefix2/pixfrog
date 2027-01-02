"""What the scenes share: materials, parts, cables, the truss, the render settings.

Lengths are in millimetres in the data and in metres in Blender.
"""
import json
import math
import os

import bpy
import numpy as np
from mathutils import Matrix, Vector

HERE = os.path.dirname(os.path.abspath(__file__))
WORK = os.path.join(HERE, 'work')         # written by pack.py
UI = os.path.join(HERE, '..', '..', '..', 'docs', 'img', 'ui-nv3007-home.png')
MM = 0.001


# ------------------------------------------------------------------ materials
def material(name, color=(0.5, 0.5, 0.5), metallic=0.0, rough=0.5, emit=None, strength=0.0, coat=0.0, sss=0.0):
    m = bpy.data.materials.get(name)
    if m:
        return m
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    b = m.node_tree.nodes['Principled BSDF']
    b.inputs['Base Color'].default_value = (*color, 1)
    b.inputs['Metallic'].default_value = metallic
    b.inputs['Roughness'].default_value = rough
    b.inputs['Coat Weight'].default_value = coat
    b.inputs['Subsurface Weight'].default_value = sss
    if emit:
        b.inputs['Emission Color'].default_value = (*emit, 1)
        b.inputs['Emission Strength'].default_value = strength
    return m


def srgb(h):
    c = [int(h[i:i + 2], 16) / 255 for i in (1, 3, 5)]
    return tuple(x / 12.92 if x <= 0.04045 else ((x + 0.055) / 1.055) ** 2.4 for x in c)


def printed(name, h):
    """A printed part: satin, with its 0.2 mm layers along x (they are printed standing on one end)."""
    m = bpy.data.materials.get(name)
    if m:
        return m
    m = material(name, srgb(h), rough=0.48)
    nt = m.node_tree
    tc = nt.nodes.new('ShaderNodeTexCoord')
    w = nt.nodes.new('ShaderNodeTexWave')
    w.bands_direction = 'X'
    w.inputs['Scale'].default_value = 2 * math.pi / (20 * 0.0002) / (2 * math.pi) * 0.5
    b = nt.nodes.new('ShaderNodeBump')
    b.inputs['Strength'].default_value = 0.10
    b.inputs['Distance'].default_value = 0.0001
    nt.links.new(tc.outputs['Object'], w.inputs['Vector'])
    nt.links.new(w.outputs['Fac'], b.inputs['Height'])
    nt.links.new(b.outputs['Normal'], nt.nodes['Principled BSDF'].inputs['Normal'])
    return m


MAT = {
    'case': lambda: material('case', (0.012, 0.012, 0.013), 0.3, 0.42),
    'marking': lambda: material('marking', (0.8, 0.8, 0.8), 0.0, 0.5, (1, 1, 1), 0.05),
    'knob': lambda: material('knob', (0.01, 0.01, 0.01), 0, 0.5),
    'knob_led': lambda: material('knob_led', (0.0, 0.05, 0.01), 0, 0.4, srgb('#3ee06a'), 6.0),
    'tft': lambda: material('tft', (0.01, 0.01, 0.012), 0, 0.1),
    'xlr_black': lambda: material('xlr_black', (0.012, 0.012, 0.012), 0, 0.4),
    'xlr_metal': lambda: material('xlr_metal', (0.56, 0.56, 0.58), 1, 0.32),
    'xlr_steel': lambda: material('xlr_steel', (0.7, 0.7, 0.72), 1, 0.2),
    'power_inlet': lambda: material('xlr_black'),
    'powercon_blue': lambda: material('powercon_blue', srgb('#2b5be2'), 0, 0.35),
    'powercon_grey': lambda: material('powercon_grey', srgb('#b9bbb8'), 0, 0.35),
    'text_white': lambda: material('text_white', (0.85, 0.85, 0.85), 0, 0.5),
    'text_green': lambda: material('text_green', srgb('#51a823'), 0, 0.45),
    'alu': lambda: material('alu', (0.62, 0.63, 0.65), 1, 0.34),
    'truss': lambda: material('truss', (0.5, 0.51, 0.53), 1, 0.38),
    'steel': lambda: material('steel', (0.6, 0.6, 0.62), 1, 0.25),
    'hook': lambda: material('hook', (0.45, 0.46, 0.48), 1, 0.42),
    'cable': lambda: material('cable', (0.014, 0.014, 0.015), 0, 0.5),
    'corps': lambda: printed('corps', '#3b6fb6'),
    'levier': lambda: printed('levier', '#d0402f'),
    'adaptateur_crochet': lambda: printed('adaptateur', '#e0a030'),
    'rondelle_m10': lambda: MAT['steel'](),
    'vis_m10': lambda: MAT['steel'](),
    'ecrou_m10': lambda: MAT['steel'](),
    'tige_m10': lambda: material('tige', (0.15, 0.15, 0.16), 1, 0.35),
    'crochet_schema': lambda: MAT['hook'](),
}
BOARD = {
    (128, 64, 0): lambda: material('ivory', srgb('#e6d6a4'), 0, 0.35),
    (128, 64, 64): lambda: material('brown', (0.16, 0.10, 0.07), 0, 0.45),
    (202, 209, 238): lambda: material('tin', (0.7, 0.71, 0.74), 1, 0.3),
    (232, 113, 8): lambda: material('tan', srgb('#b98a55'), 0, 0.5),
    (255, 255, 255): lambda: material('white_part', (0.8, 0.8, 0.78), 0, 0.4),
    (192, 192, 192): lambda: material('silver', (0.6, 0.6, 0.6), 1, 0.35),
    (160, 160, 160): lambda: material('silver', (0.6, 0.6, 0.6), 1, 0.35),
    (80, 124, 105): lambda: material('board', (0.012, 0.05, 0.03), 0, 0.35),
}


# ------------------------------------------------------------------ meshes
def finish(ob, angle=32):
    me = ob.data
    me.shade_smooth()
    me.set_sharp_from_angle(angle=math.radians(angle))
    return ob


def mesh(name, v, t, mat):
    me = bpy.data.meshes.new(name)
    me.vertices.add(len(v))
    me.vertices.foreach_set('co', (np.asarray(v, np.float32) * MM).ravel())
    t = np.asarray(t, np.int32)
    me.loops.add(3 * len(t))
    me.loops.foreach_set('vertex_index', t.ravel())
    me.polygons.add(len(t))
    me.polygons.foreach_set('loop_start', np.arange(0, 3 * len(t), 3, dtype=np.int32))
    me.update(calc_edges=True)
    me.validate()
    me.materials.append(mat)
    ob = bpy.data.objects.new(name, me)
    return finish(ob)


def link(ob, parent=None, col=None):
    (col or bpy.context.scene.collection).objects.link(ob)
    if parent:
        ob.parent = parent
    return ob


def empty(name, mat=Matrix()):
    e = bpy.data.objects.new(name, None)
    bpy.context.scene.collection.objects.link(e)
    e.matrix_world = mat
    return e


CACHE = {}


def load(name, skip=()):
    """Objects of a set, as meshes kept once: each call links new objects on the same data."""
    if name not in CACHE:
        z = np.load(f'{WORK}/{name}.npz')
        CACHE[name] = []
        for k, g in enumerate(json.load(open(f'{WORK}/{name}.json'))):
            n, c = g['group'], tuple(g['color'])
            if n == 'screen':
                m = screen_material()
            elif n == 'board':
                m = BOARD[c]()
            else:
                m = MAT[n]()
            ob = mesh(f'{name}_{n}_{k}', z[f'v{k}'], z[f't{k}'], m)
            if n == 'screen':
                screen_uv(ob.data)
            CACHE[name].append((n, ob.data))
    return {f'{n}_{i}': d for i, (n, d) in enumerate(CACHE[name]) if n not in skip}


def put(name, mat, skip=()):
    root = empty(name, mat)
    for n, d in load(name, skip).items():
        link(bpy.data.objects.new(n, d), root)
    return root


def screen_material():
    m = bpy.data.materials.new('screen')
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    im = nt.nodes.new('ShaderNodeTexImage')
    im.image = bpy.data.images.load(os.path.abspath(UI))
    im.interpolation = 'Cubic'
    b.inputs['Base Color'].default_value = (0.005, 0.005, 0.005, 1)
    b.inputs['Roughness'].default_value = 0.12
    nt.links.new(im.outputs['Color'], b.inputs['Emission Color'])
    b.inputs['Emission Strength'].default_value = 1.6
    return m


def screen_uv(me):
    co = np.array([v.co for v in me.vertices])
    lo, hi = co.min(0), co.max(0)
    uv = me.uv_layers.new(name='UV')
    for l in me.loops:
        c = me.vertices[l.vertex_index].co
        uv.data[l.index].uv = ((c.x - lo[0]) / (hi[0] - lo[0]), (c.z - lo[2]) / (hi[2] - lo[2]))


def extrude(name, outline, x0, x1, mat):
    """A section (y, z) pushed along x. The caps are single faces, Blender cuts them itself."""
    n = len(outline)
    v = [(x0, y, z) for y, z in outline] + [(x1, y, z) for y, z in outline]
    f = [(i, (i + 1) % n, n + (i + 1) % n, n + i) for i in range(n)] + [tuple(range(n))[::-1], tuple(range(n, 2 * n))]
    me = bpy.data.meshes.new(name)
    me.from_pydata([(a * MM, b * MM, c * MM) for a, b, c in v], [], f)
    me.materials.append(mat)
    me.update()
    import bmesh
    bm = bmesh.new()
    bm.from_mesh(me)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    bm.to_mesh(me)
    bm.free()
    return finish(bpy.data.objects.new(name, me), 25)


def cylinder(name, a, b, r, mat, seg=40, r2=None):
    """From point a to point b, in metres."""
    a, b = Vector(a), Vector(b)
    d = b - a
    import bmesh
    bm = bmesh.new()
    bmesh.ops.create_cone(bm, cap_ends=True, segments=seg, radius1=r, radius2=r if r2 is None else r2, depth=d.length)
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    bm.free()
    me.materials.append(mat)
    ob = bpy.data.objects.new(name, me)
    ob.matrix_world = Matrix.Translation((a + b) / 2) @ d.to_track_quat('Z', 'Y').to_matrix().to_4x4()
    return finish(ob)


def box(name, lo, hi, mat, bevel=0.0):
    import bmesh
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1)
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    bm.free()
    me.materials.append(mat)
    ob = bpy.data.objects.new(name, me)
    lo, hi = Vector(lo), Vector(hi)
    ob.location = (lo + hi) / 2
    ob.scale = hi - lo
    if bevel:
        me.transform(Matrix.Diagonal((*ob.scale, 1)))
        ob.scale = (1, 1, 1)
        md = ob.modifiers.new('bevel', 'BEVEL')
        md.width = bevel
        md.segments = 3
        md.limit_method = 'ANGLE'
    return finish(ob)


def cable(points, r=0.0035, mat=None, name='cable'):
    cu = bpy.data.curves.new(name, 'CURVE')
    cu.dimensions = '3D'
    cu.bevel_depth = r
    cu.bevel_resolution = 5
    cu.resolution_u = 24
    sp = cu.splines.new('NURBS')
    sp.points.add(len(points) - 1)
    for p, c in zip(sp.points, points):
        p.co = (*c, 1)
    sp.use_endpoint_u = True
    sp.order_u = 4
    cu.materials.append(mat or MAT['cable']())
    return link(bpy.data.objects.new(name, cu))


def xlr_plug(at, d, out=0.02):
    """A cable XLR on a socket at `at`, its cable leaving along d. Returns where the cable starts."""
    at, d = Vector(at), Vector(d).normalized()
    met, blk = MAT['xlr_metal'](), MAT['xlr_black']()
    link(cylinder('plug', at, at + d * 0.040, 0.0093, met))
    link(cylinder('plug_ring', at + d * 0.040, at + d * 0.043, 0.0097, blk))
    link(cylinder('boot', at + d * 0.043, at + d * 0.068, 0.0088, blk, r2=0.0045))
    return at + d * 0.064


def powercon_plug(at, d, color):
    at, d = Vector(at), Vector(d).normalized()
    blk = MAT['xlr_black']()
    link(cylinder('pc', at, at + d * 0.022, 0.0135, MAT[color]()))
    link(cylinder('pc2', at + d * 0.022, at + d * 0.052, 0.0125, blk))
    link(cylinder('pc3', at + d * 0.052, at + d * 0.066, 0.0118, blk, r2=0.007))
    return at + d * 0.062


# ------------------------------------------------------------------ the bar and its hook
SEC = json.load(open(f'{WORK}/sections.json'))


def diffuser_material(name, stops, strength, length, throw=None, dark=False):
    """PMMA lit from inside: the colour follows the bar, one ramp over its length."""
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    b.inputs['Base Color'].default_value = (0.78, 0.78, 0.76, 1) if dark else (0.15, 0.15, 0.15, 1)
    b.inputs['Roughness'].default_value = 0.35
    b.inputs['Transmission Weight'].default_value = 0.0
    if dark:
        b.inputs['Subsurface Weight'].default_value = 0.3
        b.inputs['Subsurface Radius'].default_value = (0.003, 0.003, 0.003)
        return m
    tc = nt.nodes.new('ShaderNodeTexCoord')
    sx = nt.nodes.new('ShaderNodeSeparateXYZ')
    mp = nt.nodes.new('ShaderNodeMapRange')
    mp.inputs['From Max'].default_value = length * MM
    rp = nt.nodes.new('ShaderNodeValToRGB')
    rp.color_ramp.interpolation = 'B_SPLINE' if len(stops) > 2 else 'LINEAR'
    el = rp.color_ramp.elements
    while len(el) < len(stops):
        el.new(0.5)
    for e, (p, c) in zip(el, stops):
        e.position, e.color = p, (*c, 1)
    nt.links.new(tc.outputs['Object'], sx.inputs[0])
    nt.links.new(sx.outputs['X'], mp.inputs['Value'])
    nt.links.new(mp.outputs['Result'], rp.inputs['Fac'])
    nt.links.new(rp.outputs['Color'], b.inputs['Emission Color'])
    b.inputs['Emission Strength'].default_value = strength
    if throw:
        lp = nt.nodes.new('ShaderNodeLightPath')
        mx = nt.nodes.new('ShaderNodeMapRange')
        mx.inputs['To Min'].default_value, mx.inputs['To Max'].default_value = throw, strength
        nt.links.new(lp.outputs['Is Camera Ray'], mx.inputs['Value'])
        nt.links.new(mx.outputs['Result'], b.inputs['Emission Strength'])
    return m


def profile(length, x0=0.0):
    return extrude('profile', SEC['linea20'], x0, x0 + length, MAT['alu']())


def diffuser(length, mat, x0=0.0):
    return extrude('diffuser', SEC['diffuseur_e7'], x0, x0 + length, mat)


def end_cap(x0, x1):
    """A plain plate the size of the section. Scenery: the real end is not drawn yet."""
    o = [(-11.5, 0), (11.5, 0), (11.5, -40.6), (-11.5, -40.6)]
    return extrude('end_cap', o, x0, x1, material('endcap', (0.02, 0.02, 0.02), 0, 0.5))


HOOK_U, HOOK_Z = 30.0, 77.0              # centre of the 50 mm tube, in the axes of the mount


def hook():
    """A plain lighting hook on the base plate of the model. Scenery, like the tube it holds."""
    w, th, R = 14.0, 3.85, 25.5 + 3.85
    path = [(0.0, 31.7)]
    path += [(x, 31.7) for x in np.linspace(3, 30, 8)]
    th0 = math.radians(152)
    p0, p3 = np.array([30.0, 31.7]), np.array([HOOK_U + R * math.sin(th0), HOOK_Z + R * math.cos(th0)])
    t0, t3 = np.array([1.0, 0.0]), np.array([-math.cos(th0), math.sin(th0)])
    p1, p2 = p0 + 9 * t0, p3 - 9 * t3
    for s in np.linspace(0, 1, 14)[1:]:
        path.append(tuple((1 - s) ** 3 * p0 + 3 * s * (1 - s) ** 2 * p1 + 3 * s * s * (1 - s) * p2 + s ** 3 * p3))
    for a in np.linspace(152, -38, 48)[1:]:
        a = math.radians(a)
        path.append((HOOK_U + R * math.sin(a), HOOK_Z + R * math.cos(a)))
    p = np.array(path)
    d = np.gradient(p, axis=0)
    d /= np.linalg.norm(d, axis=1)[:, None]
    nrm = np.stack([-d[:, 1], d[:, 0]], 1)
    a, b = p + th * nrm, p - th * nrm
    ring = np.concatenate([a, b[::-1]])
    n = len(ring)
    v = [(x, -w, z) for x, z in ring] + [(x, w, z) for x, z in ring]
    f = [(i, (i + 1) % n, n + (i + 1) % n, n + i) for i in range(n)]
    m = len(a)
    for i in range(m - 1):                # the two flanks, quad by quad
        q = (i, i + 1, n - 2 - i, n - 1 - i)
        f += [q[::-1], tuple(k + n for k in q)]
    me = bpy.data.meshes.new('hook')
    me.from_pydata([tuple(c * MM for c in q) for q in v], [], f)
    me.materials.append(MAT['hook']())
    import bmesh
    bm = bmesh.new()
    bm.from_mesh(me)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    bm.to_mesh(me)
    bm.free()
    ob = bpy.data.objects.new('hook', me)
    md = ob.modifiers.new('bevel', 'BEVEL')
    md.width, md.segments, md.limit_method = 0.0012, 3, 'ANGLE'
    md.angle_limit = math.radians(50)
    return finish(ob, 40)


def wing_screw(root):
    a = math.radians(-20)
    c = Vector((HOOK_U * MM, 0, HOOK_Z * MM))
    d = Vector((math.sin(a), 0, math.cos(a)))
    st = MAT['steel']()
    for o in (cylinder('screw', c + d * 0.0245, c + d * 0.058, 0.005, st),
              cylinder('boss', c + d * 0.032, c + d * 0.040, 0.0095, MAT['hook']()),
              cylinder('wing', c + d * 0.058 - Vector((0, 0.019, 0)), c + d * 0.058 + Vector((0, 0.019, 0)), 0.0045, st)):
        link(o, root)


def bar(length, mounts, mat, diff, hooks=True, ends=True):
    """A bar in its own axes, placed by mat. mounts: position of each body along the bar, in mm."""
    root = empty('bar', mat)
    link(profile(length), root)
    link(diffuser(length, diff), root)
    if ends:
        link(end_cap(-2.0, 0.0), root)
        link(end_cap(length, length + 2.0), root)
    for x in mounts:
        e = empty('mount', Matrix())
        e.parent = root
        e.location = (x * MM, 0, 0)
        for n, d in load('mount', skip=('tige_m10',) + (('crochet_schema',) if hooks else ())).items():
            link(bpy.data.objects.new(n, d), e)
        if hooks:
            link(hook(), e)
            wing_screw(e)
    return root


def vertical(x, chord_y, chord_z, mount_x):
    """Places a bar upright, its mount at mount_x hooked on a tube along x, the light towards -y."""
    R = Matrix(((0, 1, 0, 0), (0, 0, 1, 0), (1, 0, 0, 0), (0, 0, 0, 1)))
    return Matrix.Translation((x, chord_y - HOOK_Z * MM, chord_z - (mount_x + HOOK_U) * MM)) @ R


def truss(x0, x1, y, z, side=0.24, r=0.025, rb=0.010, pitch=0.5, first=0):
    """A square truss along x; (y, z) is its lower front tube."""
    m = MAT['truss']()
    c = [(y, z), (y + side, z), (y + side, z + side), (y, z + side)]
    for yy, zz in c:
        link(cylinder('chord', (x0, yy, zz), (x1, yy, zz), r, m, 48))
    n = int(round((x1 - x0) / pitch))
    for k in range(4):
        a, b = c[k], c[(k + 1) % 4]
        for i in range(n):
            xa, xb = x0 + i * pitch, x0 + (i + 1) * pitch
            p, q = (a, b) if i % 2 == first else (b, a)
            link(cylinder('brace', (xa + .03, *p), (xb - .03, *q), rb, m, 20))


# ------------------------------------------------------------------ render
def setup(w, h, samples, view='AgX', look='AgX - Medium High Contrast', exposure=0.0):
    s = bpy.context.scene
    s.render.engine = 'CYCLES'
    pr = bpy.context.preferences.addons['cycles'].preferences
    dev = 'CPU'
    for kind in ('OPTIX', 'CUDA'):
        try:
            pr.compute_device_type = kind
            pr.get_devices()
            gpus = [d for d in pr.devices if d.type == kind]
            if gpus:
                for d in pr.devices:
                    d.use = d.type == kind
                dev = 'GPU'
                break
        except TypeError:
            pass
    s.cycles.device = dev
    print('device', dev, pr.compute_device_type)
    s.cycles.samples = samples
    s.cycles.use_adaptive_sampling = True
    s.cycles.adaptive_threshold = 0.02
    s.cycles.use_denoising = True
    s.cycles.denoiser = 'OPENIMAGEDENOISE'
    s.cycles.max_bounces = 8
    s.cycles.sample_clamp_indirect = 6
    s.cycles.caustics_reflective = s.cycles.caustics_refractive = False
    s.render.resolution_x, s.render.resolution_y = w, h
    s.render.resolution_percentage = 100
    s.view_settings.view_transform = view
    s.view_settings.look = look
    s.view_settings.exposure = exposure
    s.render.image_settings.file_format = 'PNG'
    return s


def world(color, strength):
    w = bpy.data.worlds.new('w')
    bpy.context.scene.world = w
    w.use_nodes = True
    b = w.node_tree.nodes['Background']
    b.inputs[0].default_value = (*color, 1)
    b.inputs[1].default_value = strength


def area(loc, target, size, power, color=(1, 1, 1), size_y=None):
    l = bpy.data.lights.new('area', 'AREA')
    l.energy, l.color, l.size = power, color, size
    if size_y:
        l.shape, l.size_y = 'RECTANGLE', size_y
    o = bpy.data.objects.new('area', l)
    o.location = loc
    o.rotation_euler = (Vector(target) - Vector(loc)).to_track_quat('-Z', 'Y').to_euler()
    return link(o)


def spot(loc, target, power, angle, color=(1, 1, 1), blend=0.4, r=0.03):
    l = bpy.data.lights.new('spot', 'SPOT')
    l.energy, l.color, l.spot_size, l.spot_blend, l.shadow_soft_size = power, color, math.radians(angle), blend, r
    o = bpy.data.objects.new('spot', l)
    o.location = loc
    o.rotation_euler = (Vector(target) - Vector(loc)).to_track_quat('-Z', 'Y').to_euler()
    return link(o)


def camera(loc, target, lens, fstop=None, focus=None, ortho=None):
    c = bpy.data.cameras.new('cam')
    c.lens = lens
    c.clip_start = 0.01
    if ortho:
        c.type, c.ortho_scale = 'ORTHO', ortho
    o = bpy.data.objects.new('cam', c)
    o.location = loc
    o.rotation_euler = (Vector(target) - Vector(loc)).to_track_quat('-Z', 'Y').to_euler()
    if fstop:
        c.dof.use_dof = True
        c.dof.aperture_fstop = fstop
        c.dof.focus_distance = (Vector(focus or target) - Vector(loc)).length
    link(o)
    bpy.context.scene.camera = o
    return o


def glare(mix=-0.85, threshold=1.0, size=8):
    s = bpy.context.scene
    s.use_nodes = True
    nt = s.node_tree
    rl, co = nt.nodes['Render Layers'], nt.nodes['Composite']
    g = nt.nodes.new('CompositorNodeGlare')
    g.glare_type, g.quality, g.threshold, g.size, g.mix = 'FOG_GLOW', 'HIGH', threshold, size, mix
    nt.links.new(rl.outputs['Image'], g.inputs['Image'])
    nt.links.new(g.outputs['Image'], co.inputs['Image'])


def clear():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.preferences.addon_enable(module='cycles')


def render(path):
    bpy.context.scene.render.filepath = path
    bpy.ops.render.render(write_still=True)
    print('written', path)
