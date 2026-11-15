# ERC + DRC (zones refilled, schematic parity) of the V2 shield on a scratch copy of the project, and a short summary.
# usage: check_v2.py project_dir work_dir [board.kicad_pcb to check instead of the project's own]   (system python 3)
# The whole project folder is copied, lib/ included: the DC/DC footprint is in the project library.
import sys, os, shutil, subprocess, json, collections, glob

proj, work = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
alt = sys.argv[3] if len(sys.argv) > 3 else None
KC = os.path.join('C:/Program Files/KiCad/10.0/bin', 'kicad-cli.exe')
if os.path.isdir(work): shutil.rmtree(work)
shutil.copytree(proj, work, ignore=shutil.ignore_patterns('.history', '*.lck', '*.png', 'chk*', '*-backups', 'gen'))
sch = glob.glob(os.path.join(work, '*.kicad_pro'))[0][:-10] + '.kicad_sch'
pcb = sch[:-10] + '.kicad_pcb'
if alt: shutil.copy(alt, pcb)
subprocess.run([KC, 'sch', 'erc', '--severity-all', '--format', 'json', '-o', os.path.join(work, 'erc.json'), sch], capture_output=True)
subprocess.run([KC, 'pcb', 'drc', '--refill-zones', '--save-board', '--schematic-parity', '--severity-all', '--format', 'json',
                '-o', os.path.join(work, 'drc.json'), pcb], capture_output=True)
e = json.load(open(os.path.join(work, 'erc.json'), encoding='utf-8'))
c = collections.Counter((v['severity'], v['type']) for s in e.get('sheets', []) for v in s.get('violations', []))
print('ERC', dict(c) or 0)
d = json.load(open(os.path.join(work, 'drc.json'), encoding='utf-8'))
for k in ('violations', 'unconnected_items', 'schematic_parity'):
    vs = d.get(k, [])
    print(k, len(vs), dict(collections.Counter((v['severity'], v['type']) for v in vs)))
    shown = collections.Counter()
    for v in vs:
        key = (v['severity'], v['type']); shown[key] += 1
        if shown[key] > int(os.environ.get('MAXV', '6')): continue
        its = ' ; '.join('%s @(%.2f,%.2f)' % (i['description'][:60], i['pos']['x'], i['pos']['y']) for i in v.get('items', []))
        print('   ', v['severity'][:4], v['type'], '|', v['description'][:70], '|', its)
