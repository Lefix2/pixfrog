"""Studio pictures of the bar: blender -b -P studio.py -- <shot> <out.png> <scale> <samples>"""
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

GREEN, TEAL, VIOLET = lib.srgb('#4fd02a'), lib.srgb('#12b9c9'), lib.srgb('#7a3cf0')


def backdrop(c=(0.30, 0.31, 0.32), z=0.0, y=0.9):
    """A floor that turns into a wall, without an edge."""
    pts = [(-2.5, z)] + [(y - 0.4 + 0.4 * math.sin(a), z + 0.4 - 0.4 * math.cos(a))
                         for a in [i * math.pi / 2 / 24 for i in range(25)]] + [(y, z + 3)]
    v = [(x, p, q) for p, q in pts for x in (-5, 5)]
    f = [(2 * i, 2 * i + 1, 2 * i + 3, 2 * i + 2) for i in range(len(pts) - 1)]
    me = bpy.data.meshes.new('backdrop')
    me.from_pydata(v, [], f)
    me.materials.append(lib.material('backdrop', c, 0, 0.75))
    ob = link(bpy.data.objects.new('backdrop', me))
    me.shade_smooth()
    return ob


def lights(k=1.0):
    lib.world((0.55, 0.6, 0.68), 0.25)
    lib.area((-0.7, -0.8, 1.1), (0.1, 0, 0.05), 0.7, 14 * k, (1, 0.97, 0.93))
    lib.area((1.0, -0.5, 0.6), (0.1, 0, 0.05), 0.5, 5 * k, (0.85, 0.92, 1))
    lib.area((0.3, 0.75, 0.9), (0.1, 0, 0.06), 0.6, 9 * k)


def mix(a, b):
    return lambda f: tuple(p + (q - p) * f for p, q in zip(a, b))


FLIP = Matrix.Rotation(math.pi, 4, 'X')        # the light upwards

if shot == 'mount':
    lib.setup(int(1600 * scale), int(1000 * scale), samples, exposure=0.15)
    backdrop()
    lights(0.8)
    L, X = 300, 95
    d = lib.diffuser_material('diff', [(0, GREEN), (1, TEAL)], 1.0, L)
    z = 40.6 * MM
    lib.bar(L, [X], Matrix.Translation((-L * MM / 2, 0, z)), d, ends=False)
    lib.camera((0.225, -0.37, 0.26), (0.002, 0, 0.070), 44, 11, (-0.02, -0.01, 0.07))

if shot == 'exploded':
    lib.setup(int(1600 * scale), int(1400 * scale), samples, exposure=0.15)
    backdrop(z=-0.03, y=1.1)
    lib.world((0.55, 0.6, 0.68), 0.35)
    lib.area((-0.8, -0.9, 1.1), (0, 0, 0.2), 0.8, 18, (1, 0.97, 0.93))
    lib.area((1.0, -0.6, 0.5), (0, 0, 0.2), 0.6, 8, (0.85, 0.92, 1))
    lib.area((0.2, 0.8, 1.0), (0, 0, 0.2), 0.6, 9)
    L, X = 300, 95
    at = lambda z: Matrix.Translation((-L * MM / 2, 0, z)) @ FLIP
    root = lib.empty('top', at(0.335))
    link(lib.diffuser(L, lib.diffuser_material('diff', [], 0, L, dark=True)), root)
    lib.put('led_card', at(0.290) @ Matrix.Translation((8 * MM, 0, 0)))
    lib.put('lilypad', at(0.255))
    root = lib.empty('prof', at(0.205))
    link(lib.profile(L), root)
    parts = lib.load('mount')
    z = {'corps': 0.160, 'levier': 0.135, 'adaptateur_crochet': 0.118, 'vis_m10': 0.118, 'rondelle_m10': 0.118, 'tige_m10': 0.118,
         'crochet_schema': 0.083, 'ecrou_m10': 0.068}
    dx = {'levier': 10, 'rondelle_m10': -48, 'vis_m10': -48, 'tige_m10': 0, 'crochet_schema': -48, 'ecrou_m10': -48}
    dy = {'tige_m10': 26}
    for n, me in parts.items():
        k = n.rsplit('_', 1)[0]
        o = link(bpy.data.objects.new(n, me), lib.empty(k, at(z[k]) @ Matrix.Translation(((X + dx.get(k, 0)) * MM, dy.get(k, 0) * MM, 0))))
    cam = lib.camera((0.50, -0.78, 0.56), (-0.005, 0, 0.196), 78)
    import json
    from bpy_extras.object_utils import world_to_camera_view
    bpy.context.view_layer.update()
    # where the marks go: an end of each part, in fractions of the picture
    marks = {'diffuser': (0, 0, -33, 0.335), 'led_card': (2, 0, -19, 0.290), 'lilypad': (50, 0, -8, 0.255), 'profile': (0, 0, -12, 0.205),
             'corps': (X, 0, 2, z['corps']), 'levier': (X + 77 + 10, 0, 10, z['levier']), 'adaptateur': (X + 37, 0, 20, z['adaptateur_crochet']),
             'bolt': (X + 7 - 48, 0, 30, z['vis_m10'])}
    res = {}
    for n, (a, b, c, h) in marks.items():
        q = world_to_camera_view(bpy.context.scene, cam, at(h) @ Vector((a * MM, b * MM, c * MM)))
        res[n] = (q.x, 1 - q.y)
    json.dump(res, open(out + '.json', 'w'))

if shot == 'open':
    lib.setup(int(1600 * scale), int(900 * scale), samples, exposure=0.3, view='Filmic', look='High Contrast')
    backdrop((0.10, 0.10, 0.11))
    lights(0.5)
    L = 750
    M = Matrix.Translation((-0.16, 0, 0)) @ FLIP
    root = lib.empty('bar', M)
    link(lib.profile(L), root)
    for k in range(3):
        lib.put('led_card', M @ Matrix.Translation((k * 0.25, 0, 0)))
        g = mix(GREEN, TEAL) if k == 0 else mix(TEAL, VIOLET)
        for i in range(30):
            c = g(i / 29 if k < 2 else 1)
            m = lib.material(f'led{k}_{i}', (0, 0, 0), 0, 0.5, c, 9)
            for y in (-4, 4):
                x = k * 250 + 4.17 + 8.3333 * i
                link(lib.cylinder('led', (x * MM, y * MM, -22.72 * MM), (x * MM, y * MM, -22.80 * MM), 0.0016, m, 20), root)
    d = lib.diffuser_material('diff', [(0, lib.srgb('#31c8a0')), (0.5, TEAL), (1, VIOLET)], 2.2, L, throw=14)
    o = link(lib.diffuser(L, d), root)
    o.location = (0.17, 0, 0)
    lib.camera((-0.20, -0.27, 0.22), (0.030, 0.0, 0.022), 42, 11, (0.0, 0, 0.03))
    lib.glare(-0.8, 1.0, 7)

lib.render(out)
