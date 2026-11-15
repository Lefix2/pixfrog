# Fabrication outputs of a V1 board, written to <project>/production/ with the file names the KiCad Fabrication Toolkit
# uses (the V1.0 files came from that plugin): <Board>.zip (gerbers and drill), bom.csv, positions.csv, designators.csv,
# netlist.ipc. Rotations are KiCad's own: the plugin's JLCPCB rotation table is not applied, so check the placement
# preview of the assembler before ordering. usage: fab.py project_dir   (KiCad 10 python)
import sys, os, csv, glob, shutil, subprocess, tempfile, zipfile, re, collections
import pcbnew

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
     '--subtract-soldermask', '--no-x2', board_path])
run(['pcb', 'export', 'drill', '-o', tmp + os.sep, '--format', 'excellon', '--excellon-units', 'mm', '--excellon-separate-th',
     '--generate-map', '--map-format', 'gerberx2', board_path])
zpath = os.path.join(out, NAME + '.zip')
with zipfile.ZipFile(zpath, 'w', zipfile.ZIP_DEFLATED) as z:
    for f in sorted(os.listdir(tmp)):
        if f.endswith('.gbrjob'): continue
        z.write(os.path.join(tmp, f), f)
run(['pcb', 'export', 'ipcd356', '-o', os.path.join(out, 'netlist.ipc'), board_path])

b = pcbnew.LoadBoard(board_path)
mm = pcbnew.ToMM
key = lambda r: (re.sub(r'\d+$', '', r), int(re.search(r'(\d+)$', r).group(1)) if re.search(r'(\d+)$', r) else 0)
def lcsc(fp):
    for f in fp.GetFields():
        if f.GetName().lower() in ('lcsc pn', 'lcsc', 'lcsc part #', 'lcsc part', 'jlcpcb part #'): return f.GetText()
    return ''
def short(fp):
    n = str(fp.GetFPID().GetLibItemName())
    m = re.match(r'^[RCL]_(\d{4})_\d+Metric$', n)
    return m.group(1) if m else n
fps = sorted(b.GetFootprints(), key=lambda f: key(f.GetReference()))
groups = collections.OrderedDict()
for fp in fps:
    if fp.IsExcludedFromBOM() or fp.IsDNP(): continue
    groups.setdefault((short(fp), fp.GetValue(), lcsc(fp)), []).append(fp.GetReference())
with open(os.path.join(out, 'bom.csv'), 'w', newline='', encoding='utf-8-sig') as f:
    w = csv.writer(f); w.writerow(['Designator', 'Footprint', 'Quantity', 'Value', 'LCSC Part #'])
    for (fpn, val, code), refs in sorted(groups.items(), key=lambda kv: key(kv[1][0])):
        w.writerow([', '.join(refs), fpn, len(refs), val, code])
with open(os.path.join(out, 'positions.csv'), 'w', newline='', encoding='utf-8-sig') as f:
    w = csv.writer(f); w.writerow(['Designator', 'Mid X', 'Mid Y', 'Rotation', 'Layer'])
    for fp in fps:
        if fp.IsExcludedFromPosFiles() or fp.IsDNP() or fp.IsExcludedFromBOM(): continue
        xs = [p.GetPosition().x for p in fp.Pads()]; ys = [p.GetPosition().y for p in fp.Pads()]
        x, y = (min(xs) + max(xs)) / 2, (min(ys) + max(ys)) / 2            # middle of the pads, as the plugin gives it
        w.writerow([fp.GetReference(), round(mm(x), 4), round(-mm(y), 4), round(fp.GetOrientationDegrees() % 360, 1),
                    'top' if fp.GetLayer() == pcbnew.F_Cu else 'bottom'])
with open(os.path.join(out, 'designators.csv'), 'w', newline='', encoding='utf-8-sig') as f:
    for fp in fps: f.write('%s:1\n' % fp.GetReference())
shutil.rmtree(tmp)
nolcsc = [r for (fpn, val, code), refs in groups.items() if not code for r in refs]
print(NAME, ':', sum(len(r) for r in groups.values()), 'parts in the BOM,', len(groups), 'lines; without LCSC code:', nolcsc or 'none')
print(sorted(os.listdir(out)))
