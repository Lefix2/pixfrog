# Schematic plan generator for the pixfrog lilypad family (hierarchical sheets, one per function block).
# usage: build.py <design.py> <board> [outdir]
# Reads the design module (components, nets, sheets per board) and writes plan_<board>.json: per sheet the
# symbols to place (with positions), the net labels (local or global), the power symbols and PWR_FLAGs,
# the no-connects, the fields and the text headers; plus sch_fields_<board>.json for the PCB field sync.
# The plan is applied to KiCad through the Konnect MCP tools (never by editing the .kicad_sch files).
import importlib.util, json, os, sys
G = os.path.dirname(os.path.abspath(__file__))
design_path, BOARD = sys.argv[1], sys.argv[2]
OUT = sys.argv[3] if len(sys.argv) > 3 else G
spec = importlib.util.spec_from_file_location('d', design_path)
d = importlib.util.module_from_spec(spec); spec.loader.exec_module(d)

def snap(v): return round(round(v / 1.27) * 1.27, 2)

# ---- symbol pin tables in library coordinates (y up); number -> (x, y).
LIB = {
 'Device:R': {'1': (0, 3.81), '2': (0, -3.81)}, 'Device:C': {'1': (0, 3.81), '2': (0, -3.81)}, 'Device:L': {'1': (0, 3.81), '2': (0, -3.81)},
 'Device:Fuse': {'1': (0, 3.81), '2': (0, -3.81)},
 'Device:C_Polarized': {'1': (0, 3.81), '2': (0, -3.81)}, 'Device:Thermistor_NTC': {'1': (0, 3.81), '2': (0, -3.81)},
 'Device:LED': {'1': (-3.81, 0), '2': (3.81, 0)}, 'Device:D_Zener': {'1': (-3.81, 0), '2': (3.81, 0)}, 'Device:D_Schottky': {'1': (-3.81, 0), '2': (3.81, 0)},
 'Switch:SW_Push': {'1': (-5.08, 0), '2': (5.08, 0)}, 'Connector:TestPoint': {'1': (0, 0)}, 'Mechanical:MountingHole_Pad': {'1': (0, -2.54)},
 'Jumper:Jumper_2_Open': {'1': (-5.08, 0), '2': (5.08, 0)},
 'Connector:Screw_Terminal_01x02': {'1': (-5.08, 0), '2': (-5.08, -2.54)}, 'Connector:Screw_Terminal_01x03': {'1': (-5.08, 2.54), '2': (-5.08, 0), '3': (-5.08, -2.54)},
 'Connector_Generic:Conn_01x01': {'1': (-5.08, 0)},
 'Connector_Generic:Conn_02x03_Odd_Even': {'1': (-5.08, 2.54), '2': (7.62, 2.54), '3': (-5.08, 0), '4': (7.62, 0), '5': (-5.08, -2.54), '6': (7.62, -2.54)},
 'pixfrog_lilypad:WS2815B': {'4': (-10.16, 2.54), '6': (-10.16, -2.54), '3': (10.16, 0), '1': (-2.54, 10.16), '2': (2.54, 10.16), '5': (0, -10.16)},
 'MCU_RaspberryPi:RP2040': {'1': (-2.54, 45.72), '2': (25.4, 38.1), '3': (25.4, 35.56), '4': (25.4, 33.02), '5': (25.4, 30.48), '6': (25.4, 27.94), '7': (25.4, 25.4), '8': (25.4, 22.86), '9': (25.4, 20.32), '10': (-2.54, 45.72), '11': (25.4, 17.78), '12': (25.4, 15.24), '13': (25.4, 12.7), '14': (25.4, 10.16), '15': (25.4, 7.62), '16': (25.4, 5.08), '17': (25.4, 2.54), '18': (25.4, 0.0), '19': (-25.4, 30.48), '20': (-25.4, -15.24), '21': (-25.4, -25.4), '22': (-2.54, 45.72), '23': (12.7, 45.72), '24': (-25.4, -33.02), '25': (-25.4, -35.56), '26': (-25.4, 22.86), '27': (25.4, -2.54), '28': (25.4, -5.08), '29': (25.4, -7.62), '30': (25.4, -10.16), '31': (25.4, -12.7), '32': (25.4, -15.24), '33': (-2.54, 45.72), '34': (25.4, -17.78), '35': (25.4, -20.32), '36': (25.4, -22.86), '37': (25.4, -25.4), '38': (25.4, -30.48), '39': (25.4, -33.02), '40': (25.4, -35.56), '41': (25.4, -38.1), '42': (-2.54, 45.72), '43': (-10.16, 45.72), '44': (2.54, 45.72), '45': (7.62, 45.72), '46': (-25.4, 15.24), '47': (-25.4, 12.7), '48': (-12.7, 45.72), '49': (-2.54, 45.72), '50': (12.7, 45.72), '51': (-25.4, -7.62), '52': (-25.4, 2.54), '53': (-25.4, 0.0), '54': (-25.4, -5.08), '55': (-25.4, -2.54), '56': (-25.4, 5.08), '57': (0.0, -45.72)},
 'Power_Management:LM5069MM-2': {'6': (12.7, -7.62), '1': (-2.54, 10.16), '2': (-7.62, 10.16), '3': (-12.7, -7.62), '4': (-12.7, -2.54), '5': (0, -12.7), '7': (12.7, -5.08), '8': (12.7, -2.54), '9': (7.62, 10.16), '10': (2.54, 10.16)},
 'Transistor_FET:CSD19532Q5B': {'1': (2.54, -5.08), '2': (2.54, -5.08), '3': (2.54, -5.08), '4': (-5.08, 0), '5': (2.54, 5.08)},
 'Transistor_FET:2N7002': {'1': (-5.08, 0), '2': (2.54, -5.08), '3': (2.54, 5.08)},
 'Amplifier_Current:INA281A2': {'1': (10.16, 0), '2': (0, -10.16), '3': (-5.08, 10.16), '4': (5.08, 10.16), '5': (-10.16, -5.08)},
 'Regulator_Switching:LM5164DDA': {'1': (-2.54, -12.7), '2': (-12.7, 7.62), '3': (-12.7, 2.54), '4': (-12.7, -5.08), '5': (12.7, -2.54), '6': (12.7, -5.08), '7': (12.7, 7.62), '8': (12.7, 2.54), '9': (2.54, -12.7)},
 'Regulator_Linear:AP2112K-3.3': {'1': (-7.62, 2.54), '2': (0, -7.62), '3': (-7.62, 0), '4': (5.08, 0), '5': (7.62, 2.54)},
 'Device:Crystal_GND24': {'1': (-3.81, 0), '2': (0, -5.08), '3': (3.81, 0), '4': (0, -5.08)},
 'Memory_Flash:W25Q16JVSS': {'1': (-10.16, 7.62), '2': (-10.16, 0), '3': (-10.16, -2.54), '4': (0, -12.7), '5': (-10.16, 2.54), '6': (-10.16, 5.08), '7': (-10.16, -5.08), '8': (0, 12.7)},
 'Connector:USB_C_Receptacle_USB2.0_16P': {'A1': (0, -22.86), 'A4': (15.24, 15.24), 'A5': (15.24, 10.16), 'A6': (15.24, -2.54), 'A7': (15.24, 2.54), 'A8': (15.24, -12.7), 'A9': (15.24, 15.24), 'A12': (0, -22.86), 'B1': (0, -22.86), 'B4': (15.24, 15.24), 'B5': (15.24, 7.62), 'B6': (15.24, -5.08), 'B7': (15.24, 0), 'B8': (15.24, -15.24), 'B9': (15.24, 15.24), 'B12': (0, -22.86), 'SH': (-7.62, -22.86)},
 'Power_Protection:USBLC6-2SC6': {'1': (-5.08, 0), '2': (0, -7.62), '3': (-5.08, -2.54), '4': (5.08, -2.54), '5': (0, 5.08), '6': (5.08, 0)},
 'Connector:Conn_ARM_SWD_TagConnect_TC2030-NL': {'1': (-2.54, 10.16), '2': (7.62, -2.54), '3': (7.62, 5.08), '4': (7.62, 0), '5': (-2.54, -10.16), '6': (7.62, -5.08)},
 'Interface_UART:THVD1450D': {'1': (-10.16, 5.08), '2': (-10.16, 2.54), '3': (-10.16, 0), '4': (-10.16, -5.08), '5': (0, -15.24), '6': (10.16, 7.62), '7': (10.16, 2.54), '8': (0, 15.24)},
 'Diode:SM712_SOT23': {'1': (-8.89, 0), '2': (8.89, 0), '3': (0, -3.81)},
 'pixfrog_lilypad:LM5148RGY': {'12': (-17.78, 12.7), '19': (-17.78, 7.62), '18': (-17.78, 5.08), '3': (-17.78, 0), '4': (-17.78, -2.54), '5': (-17.78, -5.08), '6': (-17.78, -7.62), '16': (-17.78, -12.7), '15': (17.78, 12.7), '13': (17.78, 10.16), '14': (17.78, 7.62), '11': (17.78, 2.54), '20': (17.78, -2.54), '21': (17.78, -5.08), '17': (17.78, -10.16), '9': (-5.08, 20.32), '8': (0, 20.32), '7': (-5.08, -20.32), '10': (-2.54, -20.32), '25': (0, -20.32), '1': (2.54, -20.32), '2': (5.08, -20.32), '22': (7.62, -20.32), '23': (10.16, -20.32), '24': (12.7, -20.32)},
 'pixfrog_lilypad:TPS70950DBV': {'1': (-10.16, 2.54), '3': (-10.16, 0), '5': (10.16, 2.54), '4': (10.16, 0), '2': (0, -7.62)},
 '74xGxx:74AHCT1G125': {'1': (0, 10.16), '2': (-15.24, 0), '3': (-5.08, -10.16), '4': (12.7, 0), '5': (-5.08, 10.16)},
}
LIB['Transistor_FET:CSD19534Q5A'] = LIB['Transistor_FET:CSD19532Q5B']
LIB.update(getattr(d, 'LIB', {}))

rot_v270 = set(getattr(d, 'ROT270', {'D1', 'D2', 'D4', 'D5', 'D6', 'D13', 'D14', 'SW1'}))   # K / pin 1 on top
rot_v90 = set(getattr(d, 'ROT90', {'D3', 'D7', 'D8', 'D9', 'D10'}))                          # LEDs: K (pin 1) at the bottom
COMPS = d.comps(BOARD)
COMP = {c['ref']: c for c in COMPS}
ROT = {r: (270 if r in rot_v270 else (90 if r in rot_v90 else 0)) for r in COMP}
NETS, _lone = d.nets(BOARD)
NCP = d.nc(BOARD)
SHEETS_ALL = d.SHEETS(BOARD)

def orient_lib(lib, pin):
    pts = LIB[lib]; x, y = pts[pin]
    xs = [p[0] for p in pts.values()]; ys = [p[1] for p in pts.values()]
    if len(pts) == 1: return 270 if lib != 'Connector_Generic:Conn_01x01' else 180
    if abs(y) >= abs(x):
        if y > 0 and y == max(ys): return 90
        if y < 0 and y == min(ys): return 270
    if x > 0 and x == max(xs): return 0
    if x < 0 and x == min(xs): return 180
    if y > 0: return 90
    if y < 0: return 270
    return 0 if x >= 0 else 180

def rotpt(px, py, r):
    r %= 360
    if r == 0: return px, py
    if r == 90: return -py, px
    if r == 180: return -px, -py
    return py, -px

def pinloc(ref, pin, POS):
    lib = COMP[ref]['lib']; px, py = LIB[lib][pin]; r = ROT[ref]
    qx, qy = rotpt(px, py, r)
    X, Y = POS[ref]; o = (orient_lib(lib, pin) + r) % 360
    return (round(X + qx, 3), round(Y - qy, 3), o)

# ---- sheets of this board: drop the refs that are not on it, then the empty groups and sheets
SHEETS = []
for key, f, title, groups in SHEETS_ALL:
    gs = []
    for h, refs in groups:
        keep = [r for r in refs if r in COMP]
        if keep: gs.append((h, keep))
    if gs: SHEETS.append((key, f, title, gs))

PIN_NET = {}
for net, pins in NETS.items():
    for rp in pins: PIN_NET[rp] = net
SHEET_OF = {}
for key, f, title, groups in SHEETS:
    for h, refs in groups:
        for r in refs: SHEET_OF[r] = key
missing = [r for r in COMP if r not in SHEET_OF]
if missing: print('NOT IN ANY SHEET:', missing); sys.exit(1)
for lib in {c['lib'] for c in COMPS}:
    if lib not in LIB: print('NO PIN TABLE FOR', lib); sys.exit(1)
NET_SHEETS = {}
for (ref, pin), net in PIN_NET.items():
    NET_SHEETS.setdefault(net, set()).add(SHEET_OF[ref])

def cell(ref):
    lib = COMP[ref]['lib']; r = ROT[ref]
    pts = LIB[lib]
    hw = max(abs(rotpt(x, y, r)[0]) for x, y in pts.values()) + 2.54
    hh = max(abs(rotpt(x, y, r)[1]) for x, y in pts.values()) + 2.54
    lw = lh = 0
    for p in pts:
        o = (orient_lib(lib, p) + r) % 360
        n = PIN_NET.get((ref, p), '')
        Lg = 1.0 * len(n) + 2.5
        if n in d.POWER: Lg = 5.0
        if o in (0, 180): lw = max(lw, Lg)
        else: lh = max(lh, Lg)
    return hw + lw + 1.27, hh + lh + 1.27

X0, GW = 22.0, 185.0
XMAX = float(getattr(d, 'XMAX', 400.0))
plan = {}
fields_out = {}
FLAG_OF = {}   # net -> (ref, pin): the first FLAGS entry whose part exists on this board carries the PWR_FLAG
for _net, (_ref, _pin) in d.FLAGS:
    if _ref in COMP and _net not in FLAG_OF: FLAG_OF[_net] = (_ref, _pin)
for key, f, title, groups in SHEETS:
    POS = {}
    texts = [dict(text=title, x=20.0, y=12.0, size=3.0, bold=True)]
    blocks = []
    for header, refs in groups:
        cells = [(ref,) + cell(ref) for ref in refs]
        gw = max(GW, max(2 * w2 for _, w2, _ in cells) + 2.54)
        rel = {}; x = 0.0; row_y = 0.0; rowh = 0.0
        for ref, w2, h2 in cells:
            if x + 2 * w2 > gw and x > 0:
                row_y += 2 * rowh + 3.0; x = 0.0; rowh = 0.0
            rel[ref] = (x + w2, row_y + h2); x += 2 * w2 + 2.54; rowh = max(rowh, h2)
        bw = max(min(gw, max(rx + cell(r)[0] for r, (rx, ry) in rel.items())), 1.0 * len(header) + 4)
        bh = row_y + 2 * rowh
        blocks.append((header, rel, bw, bh))
    x = X0; y = 24.0; line_h = 0.0
    for header, rel, bw, bh in blocks:
        if x + bw > XMAX and x > X0:
            y += line_h + 12.0; x = X0; line_h = 0.0
        texts.append(dict(text=header, x=x, y=y + 3.0, size=1.6, bold=True))
        for ref, (rx, ry) in rel.items():
            POS[ref] = (snap(x + rx), snap(y + 6.0 + ry))
        x += bw + 12.0; line_h = max(line_h, bh + 6.0)
    y += line_h + 10.0
    height = y
    paper = 'A3' if (height <= 285 and XMAX <= 400) else ('A1' if (height > 410 or XMAX > 580) else 'A2')
    if height > 410: print('WARNING: sheet', key, 'taller than A2:', round(height, 1))
    comps = []
    for header, refs in groups:
        for ref in refs:
            c = COMP[ref]
            comps.append(dict(lib_id=c['lib'], reference=ref, value=c['val'], footprint=c['fp'], x=POS[ref][0], y=POS[ref][1], rotation=ROT[ref]))
    gnd_rot = {270: 0, 90: 180, 180: 270, 0: 90}
    v_rot = {90: 0, 270: 180, 180: 90, 0: 270}
    power = []; seen = set()
    for net, lib in d.POWER.items():
        rm = gnd_rot if net == 'GND' else v_rot
        for ref, pin in NETS.get(net, []):
            if SHEET_OF[ref] != key: continue
            px, py, o = pinloc(ref, pin, POS)
            if (px, py) in seen: continue
            seen.add((px, py))
            power.append(dict(lib_id=lib, x=px, y=py, rotation=rm[o]))
    for net, (ref, pin) in FLAG_OF.items():
        if SHEET_OF[ref] != key or net not in NETS: continue
        px, py, o = pinloc(ref, pin, POS)
        power.append(dict(lib_id='power:PWR_FLAG', x=px, y=py, rotation={90: 0, 270: 180, 180: 90, 0: 270}[o]))
    nets = {}
    for net, pins in NETS.items():
        if net in d.POWER: continue
        mine = [dict(reference=r, pin_number=p) for r, p in pins if SHEET_OF[r] == key]
        if not mine: continue
        uniq = []; pos = set()
        for e in mine:
            px, py, o = pinloc(e['reference'], e['pin_number'], POS)
            if (px, py) in pos: continue
            pos.add((px, py)); uniq.append(e)
        nets[net] = dict(label_type='global_label' if len(NET_SHEETS[net]) > 1 else 'net_label', pins=uniq)
    nc = []
    for ref, pin in NCP:
        if SHEET_OF[ref] != key: continue
        px, py, o = pinloc(ref, pin, POS); nc.append(dict(x=px, y=py, ref=ref, pin=pin))
    fields = []
    for header, refs in groups:
        for ref in refs:
            c = COMP[ref]; fl = {}
            if c['lcsc']: fl['LCSC'] = c['lcsc']
            if c.get('pop'): fl['POP'] = c['pop']
            if c.get('ftrot'): fl['FT Rotation Offset'] = c['ftrot']
            if c.get('dnp'): fl['DNP'] = 'DNP'
            if fl: fields.append(dict(reference=ref, fields=fl))
            fields_out[ref] = dict(fl)
    plan[key] = dict(file=f, title=title, paper=paper, height=round(height, 1), texts=texts, components=comps,
                     power=power, nets=nets, nc=nc, fields=fields)
    print(key, f, paper, 'height', round(height, 1), 'comps', len(comps), 'power', len(power), 'nets', len(nets),
          'labels', sum(len(v['pins']) for v in nets.values()), 'nc', len(nc))
# root sheet: sheet blocks on A3, 4 per row
root = []
for i, (key, f, title, groups) in enumerate(SHEETS):
    root.append(dict(key=key, file=f, name=title, x=20 + 100 * (i % 4), y=30 + 80 * (i // 4), width=90, height=60))
plan['root'] = dict(sheets=root, texts=d.ROOT(BOARD), name=d.NAME[BOARD])
json.dump(plan, open(os.path.join(OUT, 'plan_%s.json' % BOARD), 'w'), indent=0)
json.dump(fields_out, open(os.path.join(OUT, 'sch_fields_%s.json' % BOARD), 'w'), indent=0)
print('nets:', len(NETS), 'no-connects:', len(NCP), 'lone pins made NC:', _lone)
print('global nets:', sorted(n for n, s in NET_SHEETS.items() if len(s) > 1 and n not in d.POWER))
