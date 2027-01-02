"""Writes the open Fusion design as plain triangles, for pack.py.

In Fusion 360: open the design, then Utilities > Scripts and Add-Ins > run this file.
The result is work/<design>.bin and .json, next to this script. The design is only read.
"""
import array
import json
import os

import adsk.core
import adsk.fusion

WORK = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'work')
# Parts whose faces are not looked at one by one: thousands of them, hidden in the case.
PLAIN = ('captive', 'assembly (')


def colour(appearance):
    for p in appearance.appearanceProperties:
        if p.objectType.endswith('ColorProperty') and p.value:
            return [p.value.red, p.value.green, p.value.blue]
    return [128, 128, 128]


class Writer:
    def __init__(self, path):
        self.path, self.index, self.at, self.colours = path, [], 0, {}
        self.file = open(path + '.bin', 'wb')

    def add(self, entity, appearance, path, name):
        mesh = entity.meshManager.displayMeshes.bestMesh
        if not mesh or not mesh.triangleCount:
            return
        xyz = array.array('f', mesh.nodeCoordinatesAsFloat)
        tri = array.array('i', mesh.nodeIndices)
        key = appearance.name if appearance else ''
        if key not in self.colours:
            self.colours[key] = colour(appearance) if appearance else [128, 128, 128]
        self.file.write(xyz.tobytes())
        self.file.write(tri.tobytes())
        self.index.append({'path': path, 'name': name, 'nv': len(xyz) // 3, 'nt': len(tri) // 3, 'at': self.at,
                           'look': key, 'colour': self.colours[key]})
        self.at += 4 * (len(xyz) + len(tri))

    def close(self):
        self.file.close()
        with open(self.path + '.json', 'w', encoding='utf-8') as f:
            json.dump(self.index, f, ensure_ascii=False)


def run(_context):
    app = adsk.core.Application.get()
    design = adsk.fusion.Design.cast(app.activeProduct)
    os.makedirs(WORK, exist_ok=True)
    name = app.activeDocument.name.split(' v')[0]
    out = Writer(os.path.join(WORK, name))
    root = design.rootComponent
    for path, bodies in [('', root.bRepBodies)] + [(o.fullPathName, o.bRepBodies) for o in root.allOccurrences if o.isVisible]:
        for body in bodies:
            if not body.isVisible:
                continue
            out.add(body, body.appearance, path, body.name)
            if any(p in path for p in PLAIN) or not body.appearance:
                continue
            for face in body.faces:        # lettering and screens are faces with a look of their own
                if face.appearance and face.appearance.name != body.appearance.name:
                    out.add(face, face.appearance, path, body.name + ':face')
    out.close()
    print(name, len(out.index), 'meshes', sum(i['nt'] for i in out.index), 'triangles')
