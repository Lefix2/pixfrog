# Fabrication outputs of pcb_led_120 / pcb_led_60 (rev A): gerbers, drill, JLCPCB style position file and BOM.
# Every part is fitted (no populations any more); the board (120 or 60) is read from the file name.
# The positions come from the code of the Fabrication Toolkit plugin (V1/gen/ftk.py): angles as JLCPCB expects them.
# usage: fab_pcb_led.py pcb_led_120/pixfrog_pcb_led_120.kicad_pcb pcb_led_120/fab   (KiCad 10 python)
import sys, os, csv, subprocess, tempfile, importlib.util
try:
    import wx; _quiet = wx.LogNull()     # or wxWidgets logs a line per image handler, loaded by pcbnew and by the plugin
except ImportError: pass
import pcbnew
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', '..', 'V1', 'gen'))   # ftk.py
from ftk import process_manager

board_path, out = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
HERE = os.path.dirname(os.path.abspath(__file__))
KC = r"C:\Program Files\KiCad\10.0\bin\kicad-cli.exe"
NAME = os.path.splitext(os.path.basename(board_path))[0]
BOARD = NAME.rsplit('_', 1)[-1]
os.makedirs(out, exist_ok=True)

spec = importlib.util.spec_from_file_location('design', os.path.join(HERE, 'design_pcb_led.py'))
design = importlib.util.module_from_spec(spec); spec.loader.exec_module(design)
assert BOARD in design.BOARDS, NAME
comps = design.comps(BOARD)

def run(args):
    r = subprocess.run([KC] + args, capture_output=True, text=True)
    if r.returncode != 0:
        print('kicad-cli failed:', ' '.join(args), '\n', r.stdout, r.stderr); sys.exit(1)

# ---- gerbers, drill, positions
LAYERS = 'F.Cu,B.Cu,F.Paste,B.Paste,F.Mask,B.Mask,F.SilkS,B.SilkS,Edge.Cuts'
for f in os.listdir(out):
    if f.startswith(NAME + '-') or f.endswith('.drl'):
        os.remove(os.path.join(out, f))
run(['pcb', 'export', 'gerbers', '-o', out + os.sep, '--layers', LAYERS, '--subtract-soldermask', '--use-drill-file-origin', board_path])
run(['pcb', 'export', 'drill', '-o', out + os.sep, '--format', 'excellon', '--drill-origin', 'plot', '--excellon-units', 'mm',
     '--excellon-separate-th', '--generate-map', '--map-format', 'gerberx2', board_path])

# ---- JLCPCB position file and BOM
pm = process_manager()(pcbnew.LoadBoard(board_path))
with tempfile.TemporaryDirectory() as tmp: pm.generate_tables(tmp, True, True)
rows = pm.components
refs = {c['ref'] for c in comps}
assert {r['Designator'] for r in rows} == refs, 'board and design_pcb_led.py disagree'
with open(os.path.join(out, NAME + '-pos.csv'), 'w', newline='', encoding='utf-8') as f:
    part = {c['ref']: (c['val'], c['fp'].split(':')[-1]) for c in comps}
    w = csv.writer(f); w.writerow(['Designator', 'Val', 'Package', 'Mid X', 'Mid Y', 'Rotation', 'Layer'])
    for r in rows:
        w.writerow([r['Designator'], *part[r['Designator']], r['Mid X'], r['Mid Y'], r['Rotation'], r['Layer'].capitalize()])
groups = {}
for c in comps:
    groups.setdefault((c['val'], c['fp'].split(':')[-1], c['lcsc'] or ''), []).append(c['ref'])
key = lambda r: (r.rstrip('0123456789'), int(''.join(ch for ch in r if ch.isdigit()) or 0))
with open(os.path.join(out, NAME + '-bom.csv'), 'w', newline='', encoding='utf-8') as f:
    w = csv.writer(f); w.writerow(['Comment', 'Designator', 'Footprint', 'LCSC Part #', 'Qty'])
    for (val, fp, lcsc), rs in sorted(groups.items(), key=lambda kv: (kv[0][1], kv[0][0])):
        w.writerow([val, ','.join(sorted(rs, key=key)), fp, lcsc, len(rs)])
print('%s: %d parts' % (NAME, len(refs)))
print('fab files in', out)
print(sorted(os.listdir(out)))
