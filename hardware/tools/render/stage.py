"""The whole system on a stage: blender -b -P stage.py -- <shot> <out.png> <scale> <samples>

y = 0 is the truss, the public is towards -y. The rack stands at the desk, in front of the stage.
"""
import math
import sys

sys.path.insert(0, __file__.rsplit('\\', 1)[0].rsplit('/', 1)[0])
import bpy
from mathutils import Matrix, Vector

import lib
from lib import MM, link

shot, out, scale, samples = sys.argv[sys.argv.index('--') + 1:][:4]
scale, samples = float(scale), int(samples)
lib.clear()

# ---------------------------------------------------------------- the stage
FLOOR = 0.0
CHORD = 1.55                     # height of the lower front tube of the truss
L = 1000                         # bars of 1 m
M1 = 660                         # first mount; the second one is a truss side higher
M2 = M1 + 240
N = 16
GROUP = 4                        # bars on one satellite
PITCH = 0.31
XS = [(i - (N - 1) / 2) * PITCH for i in range(N)]

GREEN, TEAL, BLUE, VIOLET = (lib.srgb(c) for c in ('#35e01e', '#08c7b0', '#1457ff', '#8a2bff'))


def colours(i):
    """A wave that runs along the bars and from one bar to the next, as an effect of pixfrog would."""
    a = 0.5 + 0.38 * math.sin(i * 0.9)
    dim = lambda c, k: tuple(x * k for x in c)
    return [(0.0, dim(VIOLET, 0.25)), (max(0.08, a - 0.30), BLUE), (a, TEAL), (min(0.9, a + 0.22), GREEN), (1.0, dim(GREEN, 0.3))]


def floor():
    m = lib.material('floor', (0.016, 0.016, 0.018), 0, 0.33)
    nt = m.node_tree
    n = nt.nodes.new('ShaderNodeTexNoise')
    n.inputs['Scale'].default_value = 3.0
    n.inputs['Detail'].default_value = 8
    r = nt.nodes.new('ShaderNodeMapRange')
    r.inputs['To Min'].default_value, r.inputs['To Max'].default_value = 0.10, 0.34
    tc = nt.nodes.new('ShaderNodeTexCoord')
    nt.links.new(tc.outputs['Object'], n.inputs['Vector'])
    nt.links.new(n.outputs['Fac'], r.inputs['Value'])
    nt.links.new(r.outputs['Result'], nt.nodes['Principled BSDF'].inputs['Roughness'])
    link(lib.box('stage', (-7.6, -1.75, -0.30), (7.6, 2.6, 0.0), m, 0.006))
    link(lib.box('ground', (-9, -9, -0.42), (9, 4, -0.40), lib.material('ground', (0.02, 0.02, 0.02), 0, 0.6)))
    link(lib.box('skirt', (-7.58, -1.73, -0.40), (7.58, 2.5, -0.30), lib.material('skirt', (0.006, 0.006, 0.006), 0, 0.9)))


def drape():
    """Black cloth at the back, in folds."""
    m = lib.material('drape', (0.022, 0.022, 0.026), 0, 0.95)
    nx = 1400
    v, f = [], []
    for i in range(nx):
        x = -9 + 18 * i / (nx - 1)
        y = 2.3 + 0.07 * math.sin(x * 21 + 0.8 * math.sin(x * 3.1)) + 0.02 * math.sin(x * 47)
        v += [(x, y, -0.3), (x, y, 5.5)]
    for i in range(nx - 1):
        f.append((2 * i, 2 * i + 2, 2 * i + 3, 2 * i + 1))
    me = bpy.data.meshes.new('drape')
    me.from_pydata(v, [], f)
    me.materials.append(m)
    me.shade_smooth()
    link(bpy.data.objects.new('drape', me))


def haze(density, y0=-2.3):
    me = lib.box('haze', (-9, y0, -0.39), (9, 2.25, 5.0), bpy.data.materials.new('haze'))
    m = me.data.materials[0]
    m.use_nodes = True
    nt = m.node_tree
    nt.nodes.clear()
    o = nt.nodes.new('ShaderNodeOutputMaterial')
    v = nt.nodes.new('ShaderNodeVolumeScatter')
    v.inputs['Density'].default_value = density
    v.inputs['Anisotropy'].default_value = 0.35
    nt.links.new(v.outputs[0], o.inputs['Volume'])
    link(me)


def bars(strength, throw):
    for i, x in enumerate(XS):
        d = lib.diffuser_material(f'd{i}', colours(i), strength, L, throw)
        lib.bar(L, [M1, M2], lib.vertical(x, 0.0, CHORD, M1), d)


BOTTOM = CHORD - (M1 + lib.HOOK_U) * MM          # lower end of the bars
BACK = -lib.HOOK_Z * MM                          # the back of the profile


def satellite(x, y, turn=0.0):
    """On the floor, signal and mains in on one side, the bar on the other. Returns world points."""
    M = Matrix.Translation((x, y, FLOOR)) @ Matrix.Rotation(turn, 4, 'Z')
    lib.put('satellite', M)
    w = lambda a, b, c: M @ Vector((a * MM, b * MM, c * MM))
    d = lambda s: (M.to_3x3() @ Vector((s, 0, 0)))
    return {'in': (w(-117, 35, 17.5), d(-1)), 'mains': (w(-117, -35, 17.5), d(-1)),
            'out': (w(120, 0, 17.5), d(1)), 'mains_out': (w(120, -35, 17.5), d(1))}


def bar_cable(x, end, hang=0.0):
    """From a satellite's output to the lower end of the bar at x."""
    p, d = end
    s = lib.xlr_plug(p, d)
    z = FLOOR + 0.004
    top = Vector((x, BACK - 0.012, BOTTOM + 0.02))
    lib.cable([s, s + d * 0.05, s + d * 0.12 + Vector((0, 0, -0.012)), Vector((s.x + d.x * 0.26, s.y + d.y * 0.2 + .03, z)),
               Vector((x - 0.10, BACK - 0.10, z)), Vector((x - 0.03, BACK - 0.03, z + 0.05)),
               Vector((x + 0.01, BACK, BOTTOM * 0.45)), Vector((x - 0.006, BACK - 0.01, BOTTOM - 0.10)), top])


def bridge(x0, x1):
    """Between the lower ends of two bars: one output feeds the group."""
    a, b = Vector((x0, BACK - .02, BOTTOM + .02)), Vector((x1, BACK - .02, BOTTOM + .02))
    lib.cable([a, a - Vector((0, 0, .08)), a + Vector((.05, .01, -.14)), (a + b) / 2 + Vector((0, .02, -.17)),
               b + Vector((-.05, .01, -.14)), b - Vector((0, 0, .08)), b])


SATX = [(XS[k] + XS[k + GROUP - 1]) / 2 for k in range(0, N, GROUP)]
SATY = -1.05


def satellites():
    """Four boxes, one for four bars: the rig of the V1 bars, 12 V tape fed by satellites.

    Their lettering faces the public, so the signal and the mains come in on the right.
    """
    ends = []
    for k, x in enumerate(SATX):
        e = satellite(x + 0.06, SATY - 0.05 * (k % 2), math.pi + 0.10 * (-1) ** k)
        g = XS[GROUP * k:GROUP * (k + 1)]
        bar_cable(g[0], e['out'])
        for a, b in zip(g, g[1:]):
            bridge(a, b)
        ends.append(e)
    z = FLOOR + 0.006
    for k, e in enumerate(ends):           # the mains goes from box to box
        p, d = e['mains']
        s = lib.powercon_plug(p, d, 'powercon_blue')
        if k < len(ends) - 1:
            q, g = ends[k + 1]['mains_out']
            t = lib.powercon_plug(q, g, 'powercon_grey')
            lib.cable([t, t + g * .06, Vector((t.x - .16, t.y + .03, z)), Vector(((s.x + t.x) / 2, (s.y + t.y) / 2 + .16, z)),
                       Vector((s.x + .16, s.y + .04, z)), s + d * .06, s], 0.0048)
        else:
            lib.cable([s, s + d * .06, Vector((s.x + .18, s.y + .02, z)), Vector((3.0, SATY + .1, z)), Vector((4.3, .5, z))], 0.0048)
    return ends


# ---------------------------------------------------------------- the desk
DX, DY, DZ = -0.36, -3.35, 0.40       # front of the rack, bottom of its case


def flightcase():
    """A 3U case. The rack is in the upper unit, two blank panels below."""
    blk = lib.material('ply', (0.013, 0.013, 0.014), 0, 0.55)
    al, st = lib.MAT['alu'](), lib.MAT['steel']()
    U = 0.04445
    w, h, d = 0.525, 3 * U + 0.034, 0.36
    x0, x1, y0, y1, z0 = DX - w / 2, DX + w / 2, DY - 0.035, DY - 0.035 + d, DZ
    t = 0.011
    for lo, hi in (((x0, y0, z0), (x1, y1, z0 + t)), ((x0, y0, z0 + h - t), (x1, y1, z0 + h)),
                   ((x0, y0, z0), (x0 + t, y1, z0 + h)), ((x1 - t, y0, z0), (x1, y1, z0 + h)),
                   ((x0, y1 - t, z0), (x1, y1, z0 + h))):
        link(lib.box('ply', lo, hi, blk, 0.001))
    e = 0.013                              # aluminium edges
    for x in (x0, x1):
        for z in (z0, z0 + h):
            link(lib.box('edge', (x - e * .25 if x == x0 else x - e * .75, y0 - .002, z - e * .25 if z == z0 else z - e * .75),
                         (x + e * .75 if x == x0 else x + e * .25, y1, z + e * .75 if z == z0 else z + e * .25), al, 0.0015))
    for z in (z0, z0 + h):
        link(lib.box('edge', (x0, y0 - .003, z - e * .25 if z == z0 else z - e * .75), (x1, y0 + .012, z + e * .75 if z == z0 else z + e * .25), al, 0.0015))
    for x in (x0, x1):
        link(lib.box('edge', (x - e * .25 if x == x0 else x - e * .75, y0 - .003, z0), (x + e * .75 if x == x0 else x + e * .25, y0 + .012, z0 + h), al, 0.0015))
    for x in (x0, x1):                     # ball corners
        for z in (z0, z0 + h):
            import bmesh
            bm = bmesh.new()
            bmesh.ops.create_uvsphere(bm, u_segments=32, v_segments=16, radius=0.016)
            me = bpy.data.meshes.new('ball')
            bm.to_mesh(me)
            bm.free()
            me.materials.append(st)
            o = link(bpy.data.objects.new('ball', me))
            o.location = (x, y0 + .012, z)
            lib.finish(o)
    zb = z0 + 0.017                        # bottom of the lowest unit
    lib.put('rack', Matrix.Translation((DX, DY, zb + 2 * U)))
    pan = lib.material('panel', (0.014, 0.014, 0.015), 0.3, 0.5)
    for k in range(2):
        link(lib.box('blank', (DX - .2413, DY - .0015, zb + k * U + .0004), (DX + .2413, DY + .0015, zb + (k + 1) * U - .0004), pan, 0.0006))
        for i in range(34):                # slots
            x = DX - .165 + i * .010
            link(lib.box('slot', (x, DY - .0018, zb + k * U + .010), (x + .005, DY + .001, zb + (k + 1) * U - .010), lib.material('hole', (0, 0, 0), 0, 1)))
    for k in range(3):                     # the rack screws
        for x in (-.2325, .2325):
            for z in (.0063, .0381):
                link(lib.cylinder('screw', (DX + x, DY - .0055, zb + k * U + z), (DX + x, DY, zb + k * U + z), .0045, st, 24))
    return zb + 2 * U


def desk():
    """A table with a black cloth, top at DZ."""
    m = lib.material('desk', (0.02, 0.02, 0.021), 0, 0.8)
    link(lib.box('desk', (-1.3, DY - .17, DZ - .035), (1.3, DY + .40, DZ), m, 0.004))
    link(lib.box('deskcloth', (-1.28, DY - .15, -0.4), (1.28, DY + .38, DZ - .035), lib.material('skirt', (0.006, 0.006, 0.006), 0, 0.9)))


def rack_cables(z, ends, n=4):
    """One XLR per satellite, from the front of the rack, over the desk, then to the boxes."""
    for k in range(n):
        x = DX + (-41.7 + 30 * k) * MM
        s = lib.xlr_plug((x, DY - .004, z + 22.9 * MM), (0, -1, 0))
        side = DX + 0.37 + 0.030 * k
        top = DZ + .0045
        pts = [s, s + Vector((0, -.022, -.003)), s + Vector((.01, -.052 - .006 * k, -.045)), Vector((x + .05, DY - .118 - .007 * k, top + .03)),
               Vector((x + .16, DY - .118 - .007 * k, top)), Vector((side - .05, DY - .08, top)), Vector((side, DY + .1, top)),
               Vector((side + .01, DY + .32, top)), Vector((side + .02, DY + .405, DZ - .01)), Vector((side + .03, DY + .43, -.1)),
               Vector((side + .05, DY + .6, -.395)), Vector((side + .2, -2.25, -.395)), Vector((side + .22, -1.81, -.34)),
               Vector((side + .22, -1.765, -.1)), Vector((side + .22, -1.73, .006)), Vector((side + .1, -1.55, .005))]
        if ends:
            p, d = ends[k]['in']
            e = lib.xlr_plug(p, d)
            pts += [Vector(((side + e.x) / 2, -1.25 + .05 * k, .005)), Vector((e.x + .22, e.y - .14, .005)), Vector((e.x + .16, e.y - .01, .005)), e + d * .05, e]
        lib.cable(pts, 0.0032)


def legs():
    """The truss stands on two legs of the same truss, on steel plates."""
    for x in (-3.12, 3.12):
        before = set(bpy.data.objects)
        lib.truss(0, CHORD + 0.24, 0.0, 0.0, pitch=(CHORD + 0.24) / 4)
        root = lib.empty('leg', Matrix.Translation((x + 0.12, 0, 0)) @ Matrix.Rotation(-math.pi / 2, 4, 'Y'))
        for o in set(bpy.data.objects) - before - {root}:
            if o.parent is None:
                o.parent = root
        link(lib.box('plate', (x - .3, -.18, 0), (x + .3, .42, .008), lib.MAT['steel'](), .002))


def common(strength, density, throw=None):
    floor()
    drape()
    lib.truss(-3.0, 3.0, 0.0, CHORD, first=1)
    legs()
    bars(strength, throw)
    if density:
        haze(density)
    lib.world((0.4, 0.5, 0.7), 0.02)


if shot == 'hero':
    s = lib.setup(int(1920 * scale), int(1080 * scale), samples, exposure=0.35, view='Filmic', look='High Contrast')
    common(4.0, 0.034, 60)
    ends = satellites()
    desk()
    z = flightcase()
    rack_cables(z, ends)
    # a desk lamp on the rack, a cold wash over the stage, a little light on the cloth
    lib.area((-0.95, DY - 1.1, 0.95), (DX, DY, .5), 0.45, 34, (1, 0.9, 0.78))
    lib.area((0.5, DY - 1.0, 0.75), (DX, DY, .5), 0.3, 7, (0.75, 0.85, 1))
    lib.area((0.0, -2.2, 4.2), (0, -0.6, 0), 3.0, 45, (0.62, 0.74, 1), 0.5)
    lib.area((0.0, 1.0, 4.4), (0, 2.3, 1.0), 4.0, 22, (0.35, 0.5, 1), 0.3)
    for x in SATX:                         # a pin spot on each box
        lib.spot((x - .1, SATY - .5, 3.6), (x, SATY, 0), 420, 11, (1, 0.9, 0.78))
    lib.camera((0.06, DY - 1.28, 0.94), (0.06, 0, 0.74), 24, 8, (DX, DY + .1, .5))
    lib.glare(-0.62, 1.0, 9)

if shot == 'satellite':
    s = lib.setup(int(1600 * scale), int(1000 * scale), samples, exposure=0.35, view='Filmic', look='High Contrast')
    common(4.0, 0.034, 60)
    ends = satellites()
    X = SATX[2] + .06
    rack_cables(0.6, ends)
    lib.area((X - .7, SATY - .9, .9), (X, SATY, .03), 0.35, 34, (1, 0.9, 0.78))
    lib.area((X + .7, SATY - .2, .7), (X, SATY, .03), 0.25, 5, (0.7, 0.82, 1))
    lib.area((0.0, 1.0, 4.4), (0, 2.3, 1.0), 4.0, 22, (0.35, 0.5, 1), 0.3)
    lib.camera((X + .26, SATY - .66, .34), (X - .03, SATY + .42, .25), 22, 8, (X, SATY - .03, .05))
    lib.glare(-0.62, 1.0, 9)

if shot == 'hook':
    s = lib.setup(int(1600 * scale), int(1000 * scale), samples, exposure=0.35, view='Filmic', look='High Contrast')
    common(3.0, 0, 40)                     # no haze this close
    X = XS[0]
    lib.area((X - .5, .3, CHORD + .6), (X, -.04, CHORD), 0.25, 8, (1, 0.9, 0.78))
    lib.area((X - .5, -.5, CHORD + .1), (X, -.04, CHORD), 0.2, 3, (0.8, 0.88, 1))
    lib.area((0.0, 1.0, 4.4), (0, 2.3, 1.0), 4.0, 22, (0.35, 0.5, 1), 0.3)
    lib.camera((X - .285, -.022, CHORD + .135), (X + .012, -.047, CHORD + .004), 40, 8, (X, -.045, CHORD))
    lib.glare(-0.72, 1.0, 9)

lib.render(out)
