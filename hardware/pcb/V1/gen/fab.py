# Fabrication outputs of a V1 board, written to <project>/production/ with the file names the KiCad Fabrication Toolkit
# uses (the V1.0 files came from that plugin): <Board>.zip (gerbers and drill, kicad-cli), bom.csv, positions.csv,
# designators.csv, netlist.ipc. The tables are written by the code of the plugin itself (ftk.py), so the angles are the ones
# JLCPCB expects: its rotation table, plus the "FT Rotation Offset" field of the parts the table does not cover.
# usage: fab.py project_dir [plugin_dir]   (KiCad 10 python; plugin_dir when it is not in the KiCad 3rd party folder)
import sys, os, glob, json, shutil, subprocess, tempfile, zipfile
try:
    import wx; _quiet = wx.LogNull()     # or wxWidgets logs a line per image handler, loaded by pcbnew and by the plugin
except ImportError: pass
import pcbnew
from ftk import process_manager

proj = os.path.abspath(sys.argv[1])
board_path = glob.glob(os.path.join(proj, '*.kicad_pcb'))[0]
NAME = os.path.splitext(os.path.basename(board_path))[0]
KC = os.path.join('C:/Program Files/KiCad/10.0/bin', 'kicad-cli.exe')
out = os.path.join(proj, 'production')
os.makedirs(out, exist_ok=True)
tmp = tempfile.mkdtemp()

def run(args):
    r = subprocess.run([KC] + args, capture_output=True, text=True)
    if r.returncode != 0:
        print('kicad-cli failed:', ' '.join(args), '\n', r.stdout, r.stderr); sys.exit(1)

run(['pcb', 'export', 'gerbers', '-o', tmp + os.sep, '--layers', 'F.Cu,B.Cu,F.Paste,B.Paste,F.Mask,B.Mask,F.SilkS,B.SilkS,Edge.Cuts',
     '--subtract-soldermask', '--no-x2', '--use-drill-file-origin', board_path])        # the origin of the position file
run(['pcb', 'export', 'drill', '-o', tmp + os.sep, '--format', 'excellon', '--drill-origin', 'plot', '--excellon-units', 'mm', '--excellon-separate-th',
     '--generate-map', '--map-format', 'gerberx2', board_path])
zpath = os.path.join(out, NAME + '.zip')
with zipfile.ZipFile(zpath, 'w', zipfile.ZIP_DEFLATED) as z:
    for f in sorted(os.listdir(tmp)):
        if f.endswith('.gbrjob'): continue
        z.write(os.path.join(tmp, f), f)
shutil.rmtree(tmp)

opts = {'AUTO TRANSLATE': True}
try: opts.update(json.load(open(os.path.join(proj, 'fabrication-toolkit-options.json'), encoding='utf-8')))
except OSError: pass
if not opts['AUTO TRANSLATE']: sys.exit('AUTO TRANSLATE is off in fabrication-toolkit-options.json: JLCPCB would turn the parts')
pm = process_manager(sys.argv[2] if len(sys.argv) > 2 else None)(pcbnew.LoadBoard(board_path))
pm.generate_netlist(out)
pm.generate_tables(out, True, True)                       # rotations for JLCPCB, without the parts marked "do not populate"
in_bom = {d.strip() for line in pm.bom for d in line['Designator'].split(',')}
pm.components = [c for c in pm.components if c['Designator'] in in_bom]        # mounting holes are not parts to place
pm.generate_positions(out); pm.generate_bom(out)
not_placed = in_bom - {c['Designator'] for c in pm.components}
if not_placed: print('WARNING: in the BOM, not in the position file:', ' '.join(sorted(not_placed)))

nolcsc = [line['Designator'] for line in pm.bom if not line['LCSC Part #']]
print(NAME, ':', len(in_bom), 'parts in the BOM,', len(pm.bom), 'lines; without LCSC code:', nolcsc or 'none')
print(sorted(os.listdir(out)))
