# Second plan of the shield V1.1 schematic edits: each buffer now serves four channels, data and clock (U1: CH5 to CH8,
# U2: CH1 to CH4), in the order that lets the 16 outputs reach their connectors on one copper layer without crossing.
# Only labels change: the lines keep their place on the sheet. usage: plan_shield_sch2.py sch plan.json
import sys, json, subprocess, os

sch, out = sys.argv[1], sys.argv[2]
HERE = os.path.dirname(os.path.abspath(__file__))
dump = subprocess.run([sys.executable, os.path.join(HERE, 'schdump.py'), sch, 'label', 'text'], capture_output=True, text=True, encoding='utf-8').stdout
labels, texts, sect = [], [], None
for line in dump.splitlines():
    if line.startswith('=='): sect = line.split()[1].rstrip(':'); continue
    p = line.split()
    if sect == 'labels': labels.append((p[1], float(p[2]), float(p[3]), p[5]))
    elif sect == 'texts': texts.append((float(p[0]), float(p[1]), p[2], line.split(None, 3)[3]))
near = lambda a, b: abs(a - b) < 0.02
ROW = [113.03 + 2.54 * k for k in range(8)]
GPIO = {'CH1_DATA': 2, 'CH1_CLK': 3, 'CH2_DATA': 4, 'CH2_CLK': 5, 'CH3_DATA': 22, 'CH3_CLK': 23, 'CH4_DATA': 24, 'CH4_CLK': 25,
        'CH5_DATA': 26, 'CH5_CLK': 46, 'CH6_DATA': 32, 'CH6_CLK': 33, 'CH7_DATA': 47, 'CH7_CLK': 48, 'CH8_DATA': 53, 'CH8_CLK': 54}
# B0 .. B7 of each buffer, left to right on the board = connectors left to right, clock then data
ORDER = {'U1': ['CH8_CLK', 'CH8_DATA', 'CH7_CLK', 'CH7_DATA', 'CH6_CLK', 'CH6_DATA', 'CH5_CLK', 'CH5_DATA'],
         'U2': ['CH4_CLK', 'CH4_DATA', 'CH3_CLK', 'CH3_DATA', 'CH2_CLK', 'CH2_DATA', 'CH1_CLK', 'CH1_DATA']}
XA, XB = {'U1': 38.10, 'U2': 187.96}, {'U1': 147.32, 'U2': 295.91}
RN = {'RN1': (30.48, 'U1', 0), 'RN2': (55.88, 'U1', 4), 'RN3': (181.61, 'U2', 0), 'RN4': (207.01, 'U2', 4)}
RNY = 205.74 - 5.08
want = {}                                            # (x, y) -> (net, rotation)
for u in ('U1', 'U2'):
    for k, sig in enumerate(ORDER[u]):
        want[(XA[u], ROW[k])] = ('%s_GPIO%d' % (sig, GPIO[sig]), 180)
        want[(XB[u], ROW[k])] = (sig + '_OUT', 0)
for r, (cx, u, k0) in RN.items():
    for i, dx in enumerate((-5.08, -2.54, 0, 2.54)):
        sig = ORDER[u][k0 + i]
        want[(round(cx + dx, 2), RNY)] = ('%s_GPIO%d' % (sig, GPIO[sig]), 90)
kill, add = [], []
for (x, y), (net, rot) in want.items():
    here = [l for l in labels if near(l[1], x) and near(l[2], y)]
    assert len(here) == 1, ((x, y), here)
    if here[0][0] != net:
        kill.append(here[0][3]); add.append(dict(net=net, label_type='global_label', x=x, y=round(y, 2), rotation=rot))
old = [u for x, y, u, t in texts if 'DATA buffer' in t or 'CLOCK buffer' in t]
# The 74HC245 library symbol that replaced the project's own 74HCT245 copy has its DIR, CE, VCC and GND pins elsewhere:
# the old wires to those four pins go, new ones come.
wdump = subprocess.run([sys.executable, os.path.join(HERE, 'schdump.py'), sch, 'wire'], capture_output=True, text=True, encoding='utf-8').stdout
W = [(float(p[0]), float(p[1]), float(p[2]), float(p[3]), p[4]) for p in (l.split() for l in wdump.splitlines() if l.startswith('  '))]
def wire_uuid(x1, y1, x2, y2):
    for a, b, c, d, u in W:
        if (near(a, x1) and near(b, y1) and near(c, x2) and near(d, y2)) or (near(a, x2) and near(b, y2) and near(c, x1) and near(d, y1)): return u
    raise SystemExit('wire not found: %s' % ((x1, y1, x2, y2),))
dead, new = [], []
for dx in (0.0, 151.13):
    dead += [wire_uuid(40.64 + dx, 100.33, 40.64 + dx, 107.95), wire_uuid(16.51 + dx, 110.49, 40.64 + dx, 110.49),
             wire_uuid(16.51 + dx, 110.49, 16.51 + dx, 154.94)]
    new += [(53.34 + dx, 100.33, 53.34 + dx, 105.41), (53.34 + dx, 146.05, 53.34 + dx, 153.67),              # VCC, GND
            (40.64 + dx, 135.89, 38.10 + dx, 135.89),                                                           # DIR to +5V
            (40.64 + dx, 138.43, 35.56 + dx, 138.43), (35.56 + dx, 138.43, 35.56 + dx, 154.94)]              # CE to ground
S = [dict(op='batch_delete', uuids=dead),
     dict(op='batch_add_wire', wires=[dict(x1=round(a, 2), y1=b, x2=round(c, 2), y2=d) for a, b, c, d in new]),
     dict(op='add_power_symbol', power_net='+5V', x=38.10, y=135.89), dict(op='add_power_symbol', power_net='+5V', x=189.23, y=135.89),
     dict(op='update_symbols_from_library', note='every symbol of the sheet; do not allow pin moves'),
     dict(op='batch_delete', uuids=kill), dict(op='batch_delete', uuids=old, optional=True)]
S += [dict(op='add_schematic_net_label', **a) for a in add]
S += [dict(op='add_schematic_text', text='U1 = CH5..CH8, clock and data  74HCT245 @ +5V', x=68.83, y=163.07, size=2.5),
      dict(op='add_schematic_text', text='U2 = CH1..CH4, clock and data  74HCT245 @ +5V', x=230.89, y=162.81, size=2.5)]
json.dump(dict(schematic=sch.replace('/', '\\'), steps=S), open(out, 'w', encoding='utf-8'), indent=1)
print('steps', len(S), '- labels renamed', len(add), '- old notes', len(old))
