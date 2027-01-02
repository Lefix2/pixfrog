# The pictures of the hardware

The rack, the satellite and the LED bars, drawn by Blender (4.1) from the real models.

| Script | |
|---|---|
| `fusion_export.py` | run inside Fusion 360 on `pixfrog_rack`, `pixfrog_satellite`, then on the `assembly` of the bar: writes their triangles in `work/` |
| `pack.py` | sorts them by material, adds the [parts of the mount](../../meca/pixfrog_led_bar/README.md) |
| `studio.py` | the mount, the exploded view, the open bar |
| `stage.py` | the whole rig on a stage, the satellite, the hook on the truss |
| `publish.py` | numbers, crop and JPEG, to `docs/img` |

```bash
pip install numpy trimesh cascadio ezdxf shapely networkx pillow
python pack.py
blender -b --factory-startup -P studio.py -- mount "$PWD/work/mount.png" 1 300      # mount, exploded, open
blender -b --factory-startup -P stage.py -- hero "$PWD/work/hero.png" 1 600         # hero, satellite, hook
python publish.py work ../../../docs/img
```

The two numbers are the scale and the samples: `0.5 64` gives a draft in a few seconds.
The `assembly` of the bar, with its cards, is not in this repository.

**Real**: the rack, the satellite, the cards, the profile, the diffuser, the mount.
**Scenery**: the truss, the top of the hook, the flight case, the cables and their plugs, the black
ends of the bars.
