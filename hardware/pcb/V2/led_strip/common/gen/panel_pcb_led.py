# Production panel of a pcb_led board for JLCPCB: X x (A, B, B, C) boards stacked on their long edge, V-cut between them,
# with the three connector populations of a LED bar on one panel. It writes the panel board and its production files
# (gerber archive, BOM, positions) with the code of the Fabrication Toolkit plugin itself, so the files have the format,
# the rotations and the plot settings of the single-board export.
#
#   A = first board of a bar   : OUT (J2) + FEED (J3), no IN
#   B = middle boards (two)    : IN (J1) + OUT (J2), no FEED
#   C = last board             : IN (J1) only, no OUT, no FEED
#
# usage (KiCad 10 python):
#   panel_pcb_led.py pcb_led_120/pixfrog_pcb_led_120.kicad_pcb [X]        X sets of the pattern, default 4 (16 boards)
#     --pattern ABBC     boards of one set, from the top of the panel
#     --rail 5           width of the two process rails in mm (top and bottom, with fiducials and tooling holes); 0 = none
#     --out DIR          output folder, default <project>/fab/panel_<X>x<pattern> (not versioned)
#     --no-vcut-text     no "V-CUT" label at the end of the V-cut lines (they sit outside the panel, on its right)
#     --no-paste-dnp     no solder paste on the pads of the connectors that are not fitted
#     --plugin DIR       folder of the Fabrication Toolkit plugin, when it is not in the KiCad 3rd party folder
#
# What the panel is:
#   - every board is a copy of the source board, zone fills included (refilled first when the plugin option says so);
#     board i is shifted by (i - 1) x board height, references become <ref>_<ii> and nets /b<ii>/<net>, so the panel
#     passes the DRC with nothing unconnected and JLCPCB gets one designator per part;
#   - a connector that is not fitted is marked "do not populate" and kept out of the BOM and of the position file;
#   - in the panel board Edge.Cuts is the outer rectangle only and the V-cut lines are on User.1, so KiCad still sees one
#     board (DRC, 3D view). JLCPCB reads V-cuts from the outline gerber only: for the plot they are moved to Edge.Cuts,
#     which draws them as outline objects (aperture function "Profile"), like the outline itself. The plugin option
#     "User.1 as V-cut layer", written to the options file next to the panel, also puts them in that gerber when the
#     panel is exported again from KiCad, but as plain graphics: the archive to send is the one written here;
#   - the origin of the files stays the top left corner of the first board, as on the single board.
# The source board is only read.
import sys, os, csv, json, shutil, tempfile, argparse, types, importlib

FITTED = {'A': ('J2', 'J3'), 'B': ('J1', 'J2'), 'C': ('J1',)}           # connectors fitted on each variant
OPTIONAL = sorted({r for refs in FITTED.values() for r in refs})        # the references the variants play with
PLUGIN = 'com_github_bennymeg_JLC-Plugin-for-KiCad'
FID_EDGE = 3.85          # fiducial centre to the panel edge (JLCPCB: clear of the conveyor rails)
FID_X, HOLE_X = 10.0, 5.0  # fiducials and tooling holes, from the left / right edge
VCUT_MAX, SMT_MAX, VCUT_LINES = 475.0, 250.0, 25   # JLCPCB: V-cut panel side, published assembly panel side, V-cut lines

ap = argparse.ArgumentParser(description='JLCPCB production panel of a pcb_led board: X x (A, B, B, C)')
ap.add_argument('board'); ap.add_argument('sets', nargs='?', type=int, default=4)
ap.add_argument('--pattern', default='ABBC'); ap.add_argument('--rail', type=float, default=5.0)
ap.add_argument('--out'); ap.add_argument('--plugin')
ap.add_argument('--no-vcut-text', action='store_true'); ap.add_argument('--no-paste-dnp', action='store_true')
args = ap.parse_args()
PATTERN = args.pattern.upper()
if args.sets < 1 or not PATTERN or any(v not in FITTED for v in PATTERN):
    sys.exit('pattern letters must be among %s, and X >= 1' % ''.join(sorted(FITTED)))
if args.rail and args.rail < FID_EDGE + 0.5 + 0.4:
    sys.exit('rail too narrow for a fiducial at %.2f mm from the edge and 0.4 mm from the V-cut: use 5 mm or more, or 0' % FID_EDGE)
SEQ = PATTERN * args.sets; N = len(SEQ)
if N > 99: sys.exit('more than 99 boards')

try:
    import wx; _quiet = wx.LogNull()     # or wxWidgets logs a line per image handler, loaded by pcbnew and by the plugin
except ImportError: pass
import pcbnew
MM, mm = pcbnew.FromMM, pcbnew.ToMM
P = lambda x, y: pcbnew.VECTOR2I(int(x), int(y))

# ---- the plugin: its modules are loaded without its __init__, which would register the KiCad action
def plugin_dir():
    ver = '.'.join(pcbnew.GetBuildVersion().split('.')[:2])
    cands = [args.plugin] if args.plugin else []
    for var in ('KICAD%s_3RD_PARTY' % ver.split('.')[0], 'KICAD_3RD_PARTY'):
        if os.environ.get(var): cands.append(os.path.join(os.environ[var], 'plugins', PLUGIN))
    docs = [os.path.join(os.path.expanduser('~'), 'Documents')]
    if os.name == 'nt':                                   # the Documents folder may be redirected (OneDrive)
        import ctypes
        buf = ctypes.create_unicode_buffer(260)
        if ctypes.windll.shell32.SHGetFolderPathW(None, 5, None, 0, buf) == 0: docs.insert(0, buf.value)
    cands += [os.path.join(d, 'KiCad', ver, '3rdparty', 'plugins', PLUGIN) for d in docs]
    cands.append(os.path.join(os.path.expanduser('~'), '.local', 'share', 'kicad', ver, '3rdparty', 'plugins', PLUGIN))
    for c in cands:
        if c and os.path.isfile(os.path.join(c, 'process.py')): return c
    sys.exit('Fabrication Toolkit plugin not found (give its folder with --plugin); looked in:\n  ' + '\n  '.join(c for c in cands if c))

pkg = types.ModuleType('ftk'); pkg.__path__ = [plugin_dir()]; sys.modules['ftk'] = pkg
ProcessManager = importlib.import_module('ftk.process').ProcessManager

# ---- source board, options of its single-board export
src_path = os.path.abspath(args.board)
src_dir, NAME = os.path.dirname(src_path), os.path.splitext(os.path.basename(src_path))[0]
BASE = '%s_panel_%dx%s' % (NAME, args.sets, PATTERN)
out = os.path.abspath(args.out) if args.out else os.path.join(src_dir, 'fab', 'panel_%dx%s' % (args.sets, PATTERN))
if os.path.normcase(out) == os.path.normcase(src_dir): sys.exit('the output folder must not be the project folder')
opts = {'AUTO TRANSLATE': True, 'AUTO FILL': True, 'EXTRA_LAYERS': '', 'ALL_ACTIVE_LAYERS': False}
try: opts.update(json.load(open(os.path.join(src_dir, 'fabrication-toolkit-options.json'), encoding='utf-8')))
except OSError: pass

board = pcbnew.LoadBoard(src_path)
single = ProcessManager(board)
if opts['AUTO FILL']: single.update_zone_fills()          # what the plugin does before it plots the single board
tmp = tempfile.mkdtemp()
single.generate_tables(tmp, opts['AUTO TRANSLATE'], True)  # the single-board positions: reference of the check at the end
ref_rows = {c['Designator']: c for c in single.components}
shutil.rmtree(tmp)

# ---- what is on the board
ref_key = lambda r: (r.rstrip('0123456789'), int(''.join(ch for ch in r if ch.isdigit()) or 0))
fps = sorted(board.GetFootprints(), key=lambda f: ref_key(f.GetReference()))
tracks, zones = list(board.GetTracks()), list(board.Zones())
edges = [d for d in board.GetDrawings() if d.GetLayer() == pcbnew.Edge_Cuts]
drawings = [d for d in board.GetDrawings() if d.GetLayer() != pcbnew.Edge_Cuts]
refs = [f.GetReference() for f in fps]
assert len(set(refs)) == len(refs), 'duplicate references on the source board'
assert all(r in refs for r in OPTIONAL), 'the board lacks one of %s' % OPTIONAL
assert not any(d.GetLayer() == pcbnew.User_1 for d in drawings), 'User.1 is the V-cut layer: it must be empty on the source board'
assert not any(g.GetLayer() == pcbnew.Edge_Cuts for f in fps for g in f.GraphicalItems()), 'a footprint draws on Edge.Cuts'
pts = [p for e in edges for p in (e.GetStart(), e.GetEnd())]
X0, X1, Y0, Y1 = min(p.x for p in pts), max(p.x for p in pts), min(p.y for p in pts), max(p.y for p in pts)
assert len(edges) == 4 and all(e.GetShape() == pcbnew.SHAPE_T_SEGMENT for e in edges) and \
    all(p.x in (X0, X1) and p.y in (Y0, Y1) for p in pts), 'the outline must be a plain rectangle of four lines'
W, H, RAIL = X1 - X0, Y1 - Y0, MM(args.rail)
TOP, BOT = Y0 - RAIL, Y0 + N * H + RAIL                    # panel outline, y

# ---- nets: board 1 keeps its net objects under a new name, the copies get their own
net_name = lambda i, name: '/b%02d/%s' % (i, name.lstrip('/'))
orig = {}
for code, net in list(board.GetNetInfo().NetsByNetcode().items()):
    if code > 0:
        orig[code] = net.GetNetname(); net.SetNetname(net_name(1, orig[code]))
made = {}
def net_of(i, code):
    if code not in orig: return None
    if (i, code) not in made:
        made[i, code] = pcbnew.NETINFO_ITEM(board, net_name(i, orig[code])); board.Add(made[i, code])
    return made[i, code]

def copy(item, i):                                         # copy of a board item on board i, on the nets of board i
    try: d = item.Duplicate(False)
    except TypeError: d = item.Duplicate()
    d = d.Cast()
    d.Move(P(0, (i - 1) * H))
    for c in (d.Pads() if isinstance(d, pcbnew.FOOTPRINT) else [d]):
        n = net_of(i, c.GetNetCode()) if hasattr(c, 'GetNetCode') else None
        if n: c.SetNet(n)
    board.Add(d)
    return d

# ---- the boards
on_board = {1: fps}
for i in range(2, N + 1):
    on_board[i] = [copy(f, i) for f in fps]
    for it in tracks + zones + drawings: copy(it, i)
unfitted = []
for i, variant in enumerate(SEQ, 1):
    for f in on_board[i]:
        ref = f.GetReference()
        f.SetReference('%s_%02d' % (ref, i))
        if ref in OPTIONAL and ref not in FITTED[variant]:
            f.SetDNP(True)
            f.SetAttributes(f.GetAttributes() | pcbnew.FP_EXCLUDE_FROM_POS_FILES | pcbnew.FP_EXCLUDE_FROM_BOM)
            if args.no_paste_dnp:
                for pad in f.Pads():
                    ls = pad.GetLayerSet(); ls.RemoveLayer(pcbnew.F_Paste); ls.RemoveLayer(pcbnew.B_Paste); pad.SetLayerSet(ls)
            unfitted.append(f.GetReference())

# ---- outline, V-cut lines, rails
for e in edges:                                            # the four lines of the board become the panel outline
    for get, put in ((e.GetStart, e.SetStart), (e.GetEnd, e.SetEnd)):
        p = get(); put(P(p.x, TOP if p.y == Y0 else BOT))
layers = board.GetEnabledLayers(); layers.AddLayer(pcbnew.User_1); board.SetEnabledLayers(layers)

def text(s, x, y, layer, size, left=False):
    t = pcbnew.PCB_TEXT(board); t.SetText(s); t.SetLayer(layer)
    t.SetTextSize(P(MM(size), MM(size))); t.SetTextThickness(MM(0.15))
    if left: t.SetHorizJustify(pcbnew.GR_TEXT_H_ALIGN_LEFT)
    t.SetPosition(P(x, y)); board.Add(t)

vcuts = [Y0 + k * H for k in range(0 if RAIL else 1, N + 1 if RAIL else N)]
for y in vcuts:
    s = pcbnew.PCB_SHAPE(board); s.SetShape(pcbnew.SHAPE_T_SEGMENT); s.SetLayer(pcbnew.User_1)
    s.SetStart(P(X0, y)); s.SetEnd(P(X1, y)); s.SetWidth(MM(0.1)); board.Add(s)
    if not args.no_vcut_text: text('V-CUT', X1 + MM(1), y, pcbnew.User_1, 1.0, left=True)

def rail_part(ref, value, x, y, back=False, hole=False):   # a fiducial (1 mm copper, 2 mm mask opening) or a 2 mm tooling hole
    fp = pcbnew.FOOTPRINT(board); fp.SetReference(ref); fp.SetValue(value)
    fp.Reference().SetVisible(False); fp.Value().SetVisible(False)
    fp.SetAttributes((0 if hole else pcbnew.FP_SMD) | pcbnew.FP_EXCLUDE_FROM_BOM | pcbnew.FP_EXCLUDE_FROM_POS_FILES | pcbnew.FP_BOARD_ONLY)
    pad = pcbnew.PAD(fp); pad.SetNumber('')
    cu = pcbnew.B_Cu if back else pcbnew.F_Cu
    d = MM(2.0 if hole else 1.0)
    pad.SetShape(pcbnew.F_Cu if hole else cu, pcbnew.PAD_SHAPE_CIRCLE); pad.SetSize(pcbnew.F_Cu if hole else cu, P(d, d))
    if hole:
        pad.SetAttribute(pcbnew.PAD_ATTRIB_NPTH); pad.SetDrillSize(P(d, d)); pad.SetLayerSet(pcbnew.PAD.UnplatedHoleMask())
    else:
        pad.SetAttribute(pcbnew.PAD_ATTRIB_SMD)
        ls = pcbnew.LSET(); ls.AddLayer(cu); ls.AddLayer(pcbnew.B_Mask if back else pcbnew.F_Mask); pad.SetLayerSet(ls)
        pad.SetLocalSolderMaskMargin(MM(0.5)); fp.SetLayer(cu)
    fp.Add(pad); fp.SetPosition(P(x, y)); board.Add(fp)

if RAIL:
    corners = [(X0, TOP, 1, 1), (X1, TOP, -1, 1), (X0, BOT, 1, -1), (X1, BOT, -1, -1)]   # corner, direction into the panel
    for k, (x, y, sx, sy) in enumerate(corners, 1):
        rail_part('TH%d' % k, 'tooling hole 2 mm', x + sx * MM(HOLE_X), y + sy * RAIL // 2, hole=True)
        if k < 4:                                          # three corners only: the panel cannot be read upside down
            for back in (False, True):
                rail_part('FID%d%s' % (k, 'B' if back else 'T'), 'fiducial 1 mm', x + sx * MM(FID_X), y + sy * MM(FID_EDGE), back=back)
    legend = '   '.join('%s: %s' % (v, ' '.join(FITTED[v])) for v in sorted(set(SEQ)))
    text('%s   %d x (%s) from this rail   %s' % (NAME, args.sets, ' '.join(PATTERN), legend),
         (X0 + X1) // 2, TOP + RAIL // 2, pcbnew.F_SilkS, 1.0)

# ---- panel board in the output folder, with the rules of the project and 3D model paths that still resolve
os.makedirs(out, exist_ok=True)
try: here = '${KIPRJMOD}/' + os.path.relpath(src_dir, out).replace(os.sep, '/')   # the project folder, seen from the panel
except ValueError: here = src_dir.replace(os.sep, '/')    # output on another drive
for f in board.GetFootprints():
    models = list(f.Models())                              # the python view of Models() hands out copies: rebuild the list
    f.Models().clear()
    for m in models:
        m.m_Filename = m.m_Filename.replace('${KIPRJMOD}', here); f.Models().push_back(m)
panel_path = os.path.join(out, BASE + '.kicad_pcb')
pcbnew.SaveBoard(panel_path, board)
if os.path.isfile(os.path.join(src_dir, NAME + '.kicad_pro')):
    shutil.copyfile(os.path.join(src_dir, NAME + '.kicad_pro'), os.path.join(out, BASE + '.kicad_pro'))
if os.path.isfile(os.path.join(src_dir, 'fp-lib-table')):
    table = open(os.path.join(src_dir, 'fp-lib-table'), encoding='utf-8').read()
    open(os.path.join(out, 'fp-lib-table'), 'w', encoding='utf-8', newline='\n').write(table.replace('${KIPRJMOD}', here))
gui = dict(opts, **{'EXTEND_EDGE_CUT': True, 'EXCLUDE DNP': True, 'ARCHIVE_NAME': BASE})
json.dump(gui, open(os.path.join(out, 'fabrication-toolkit-options.json'), 'w', encoding='utf-8'))

# ---- production files, by the plugin, from the panel as it was saved (zones are not refilled: they are the copies)
panel = pcbnew.LoadBoard(panel_path)
pm = ProcessManager(panel)
gerbers = tempfile.mkdtemp()
for d in panel.GetDrawings():                              # in memory only: the V-cut lines and their labels become outline objects
    if d.GetLayer() == pcbnew.User_1: d.SetLayer(pcbnew.Edge_Cuts)
pm.generate_gerber(gerbers, opts['EXTRA_LAYERS'], False, False, opts['ALL_ACTIVE_LAYERS'])
pm.generate_drills(gerbers)
tables = tempfile.mkdtemp()
pm.generate_netlist(tables)
pm.generate_tables(tables, opts['AUTO TRANSLATE'], True)
pm.generate_positions(tables); pm.generate_bom(tables)
files = {'zip': os.path.join(out, BASE + '.zip')}
if os.path.exists(files['zip']): os.remove(files['zip'])
shutil.make_archive(files['zip'][:-4], 'zip', gerbers)
for key, name in (('positions', 'positions.csv'), ('bom', 'bom.csv'), ('designators', 'designators.csv'), ('netlist', 'netlist.ipc')):
    files[key] = os.path.join(out, name if key == 'netlist' else '%s_%s' % (BASE, name))
    shutil.copyfile(os.path.join(tables, name), files[key])
shutil.rmtree(gerbers); shutil.rmtree(tables)

# ---- check: every placement is the single-board placement of its part, moved by the board pitch; the BOM lists the same parts
rows = list(csv.DictReader(open(files['positions'], newline='', encoding='utf-8-sig')))
expected = {'%s_%02d' % (r, i) for i, v in enumerate(SEQ, 1) for r in ref_rows if r not in OPTIONAL or r in FITTED[v]}
got = {r['Designator'] for r in rows}
assert got == expected and len(rows) == len(got), 'placements: %d missing, %d unexpected' % (len(expected - got), len(got - expected))
for r in rows:
    ref, i = r['Designator'].rsplit('_', 1); s = ref_rows[ref]
    assert abs(float(r['Mid X']) - s['Mid X']) < 1e-6 and abs(float(r['Mid Y']) - (s['Mid Y'] - (int(i) - 1) * mm(H))) < 1e-6 \
        and abs(float(r['Rotation']) - s['Rotation']) < 1e-6 and r['Layer'] == s['Layer'], 'placement of %s moved' % r['Designator']
bom = list(csv.DictReader(open(files['bom'], newline='', encoding='utf-8-sig')))
in_bom = [d.strip() for b in bom for d in b['Designator'].split(',')]
assert len(in_bom) == len(set(in_bom)) and set(in_bom) == expected, 'BOM and position file disagree'
assert all(int(b['Quantity']) == len(b['Designator'].split(',')) and b['LCSC Part #'] for b in bom), 'BOM line without quantity or part number'

# ---- report
pw, ph = mm(W), mm(BOT - TOP)
print('%s: %d boards, %d x (%s), panel %.2f x %.2f mm, %d V-cut lines%s' % (
    BASE, N, args.sets, ', '.join(PATTERN), pw, ph, len(vcuts), ', rails %g mm' % args.rail if RAIL else ', no rail'))
for v in sorted(set(SEQ)):
    print('  %s x %-2d fitted %s   boards %s' % (v, SEQ.count(v), ' '.join(FITTED[v]), ' '.join('%02d' % i for i, x in enumerate(SEQ, 1) if x == v)))
print('  %d placements = %d boards x %d parts - %d connectors not fitted; %d BOM lines; checked against the single board' % (
    len(rows), N, len(ref_rows), len(unfitted), len(bom)))
for limit, what in ((VCUT_MAX, 'the V-cut limit'), (SMT_MAX, 'the published assembly panel size, to confirm with JLCPCB')):
    if max(pw, ph) > limit: print('  WARNING: %.1f mm is over %g mm, %s' % (max(pw, ph), limit, what))
if min(pw, ph) < 70: print('  WARNING: a V-cut panel must be at least 70 x 70 mm')
if len(vcuts) > VCUT_LINES: print('  WARNING: %d V-cut lines, JLCPCB takes %d at most' % (len(vcuts), VCUT_LINES))
print('files in', out)
for f in [panel_path] + list(files.values()): print('  ' + os.path.basename(f))
