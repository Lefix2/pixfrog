# Plan of the schematic edits of the shield V1.1, as a list of Konnect MCP calls (the schematic itself is only ever
# written through Konnect). Reads the file to find the UUIDs of what goes away. usage: plan_shield_sch.py sch plan.json
import sys, json, subprocess, os, re

sch, out = sys.argv[1], sys.argv[2]
HERE = os.path.dirname(os.path.abspath(__file__))
dump = subprocess.run([sys.executable, os.path.join(HERE, 'schdump.py'), sch, 'wire', 'label', 'text', 'sym'],
                      capture_output=True, text=True, encoding='utf-8').stdout
wires, labels, texts, sect = [], [], [], None
for line in dump.splitlines():
    if line.startswith('=='): sect = line.split()[1].rstrip(':'); continue
    p = line.split()
    if sect == 'wires': wires.append((float(p[0]), float(p[1]), float(p[2]), float(p[3]), p[4]))
    elif sect == 'labels': labels.append((p[1], float(p[2]), float(p[3]), p[5]))
    elif sect == 'texts': texts.append((float(p[0]), float(p[1]), p[2], line.split(None, 3)[3]))

UP = [90.17 + 2.54 * k for k in range(8)]            # rows of the 249 ohm (data) and 33 ohm (clock) resistors
ROW = [113.03 + 2.54 * k for k in range(8)]          # the eight lines of each buffer, B0 (CH8) first
near = lambda a, b: abs(a - b) < 0.02
def in_up(y): return any(near(y, u) for u in UP)
kill = []
for x1, y1, x2, y2, u in wires:
    for lo, hi in ((60, 125), (210, 275)):           # data side, clock side: every wire that starts or ends on an upper row
        if lo <= x1 <= hi and lo <= x2 <= hi and (in_up(y1) or in_up(y2)): kill.append(u)
    if 112 <= x1 <= 122 and 112 <= x2 <= 122 and 25 <= y1 <= 52 and 25 <= y2 <= 52: kill.append(u)   # around the old J13
for name, x, y, u in labels:
    if near(x, 113.03) and 30 <= y <= 46: kill.append(u)                                               # labels of the old J13
    if name == 'ENC_INT_GPIO21' and near(x, 41.91): kill.append(u)
stale = [u for x, y, u, t in texts if 'Per line' in t or 'DIR=+5V' in t or 'Mapping' in t or 'NOTE: verify' in t]

S = []
def step(op, **kw): S.append(dict(op=op, **kw))
step('batch_delete', uuids=sorted(set(kill)),
     references=['SW1', 'SW2', 'J13', '#PWR03', '#PWRa0d33f07'] + ['R%d' % i for i in list(range(1, 9)) + list(range(17, 25))] + ['D%d' % i for i in range(1, 17)])
step('batch_delete', uuids=stale, optional=True)
W = []
for y in ROW:
    W.append((82.55, y, 97.79, y)); W.append((229.87, y, 245.11, y))                       # across the removed DIP switches
W += [(66.04, 137.16, 81.28, 137.16), (66.04, 144.78, 81.28, 144.78),                    # C4 and the power flags beside C1
      (217.17, 138.43, 227.33, 138.43), (217.17, 146.05, 227.33, 146.05),                # C5 beside C2
      (93.98, 50.8, 99.06, 50.8),                                                        # +3V3 flag
      (120.65, 30.48, 120.65, 26.67), (120.65, 33.02, 116.84, 33.02), (116.84, 33.02, 116.84, 26.67)]   # J13 pins 1, 2
RN = {'RN1': (30.48, ['CH8_DATA_GPIO53', 'CH7_DATA_GPIO47', 'CH6_DATA_GPIO32', 'CH5_DATA_GPIO26']),
      'RN2': (55.88, ['CH4_DATA_GPIO24', 'CH3_DATA_GPIO22', 'CH2_DATA_GPIO4', 'CH1_DATA_GPIO2']),
      'RN3': (181.61, ['CH8_CLK_GPIO54', 'CH7_CLK_GPIO48', 'CH6_CLK_GPIO33', 'CH5_CLK_GPIO46']),
      'RN4': (207.01, ['CH4_CLK_GPIO25', 'CH3_CLK_GPIO23', 'CH2_CLK_GPIO5', 'CH1_CLK_GPIO3'])}
RNY = 205.74
for cx, _ in RN.values():
    for dx in (-5.08, -2.54, 0, 2.54): W.append((cx + dx, RNY + 5.08, cx + dx, RNY + 7.62))
    W.append((cx - 5.08, RNY + 7.62, cx + 2.54, RNY + 7.62))
step('batch_add_wire', wires=[dict(x1=round(a, 2), y1=round(b, 2), x2=round(c, 2), y2=round(d, 2)) for a, b, c, d in W])

DPOS = [(116.84, 135.89), (120.65, 143.51), (124.46, 135.89), (128.27, 143.51), (132.08, 135.89), (135.89, 143.51), (139.70, 135.89), (143.51, 143.51),
        (265.43, 135.89), (269.24, 143.51), (273.05, 135.89), (276.86, 143.51), (280.67, 135.89), (284.48, 143.51), (288.29, 135.89), (292.10, 143.51)]
C = [dict(lib_id='Device:D_Zener', reference='D%d' % (i + 1), value='SD05T1G', footprint='Diode_SMD:D_SOD-323', x=x, y=y, rotation=270) for i, (x, y) in enumerate(DPOS)]
C += [dict(lib_id='Connector_Generic:Conn_01x08', reference='J13', value='TFT', footprint='Connector_JST:JST_XH_B8B-XH-A_1x08_P2.50mm_Vertical', x=125.73, y=38.1, rotation=0),
      dict(lib_id='Connector_Generic:Conn_01x02', reference='J10', value='5V_IN', footprint='Connector_JST:JST_XH_B2B-XH-A_1x02_P2.50mm_Vertical', x=100.33, y=71.12, rotation=0),
      dict(lib_id='Device:R', reference='R33', value='4.7k', footprint='Resistor_SMD:R_0805_2012Metric', x=135.89, y=58.42, rotation=0),
      dict(lib_id='Device:C', reference='C4', value='10uF', footprint='Capacitor_SMD:C_0805_2012Metric', x=76.2, y=140.97, rotation=0),
      dict(lib_id='Device:C', reference='C5', value='10uF', footprint='Capacitor_SMD:C_0805_2012Metric', x=227.33, y=142.24, rotation=0),
      dict(lib_id='power:PWR_FLAG', reference='#FLG01', x=81.28, y=137.16, rotation=0),
      dict(lib_id='power:PWR_FLAG', reference='#FLG02', x=81.28, y=144.78, rotation=180),
      dict(lib_id='power:PWR_FLAG', reference='#FLG03', x=99.06, y=50.8, rotation=0)]
C += [dict(lib_id='Device:R_Pack04', reference=r, value='10k', footprint='Resistor_SMD:R_Array_Convex_4x0603', x=cx, y=RNY, rotation=0) for r, (cx, _) in RN.items()]
step('batch_place_components', components=C)
for ref in ('U1', 'U2'):
    step('replace_component', reference=ref, new_lib_id='74xx:74HC245')
for r, (cx, nets) in RN.items():
    for pin, net in zip(('8', '7', '6', '5'), nets):
        step('batch_connect_to_net', net_name=net, label_type='global_label', pins=[dict(reference=r, pin_number=pin)])
    step('add_power_symbol', power_net='GND', x=round(cx - 1.27, 2), y=RNY + 7.62)
for pin, net in (('3', 'GPIO0'), ('4', 'GPIO6'), ('5', 'GPIO27'), ('6', 'TFT_DC_GPIO21'), ('7', 'GPIO20'), ('8', 'GPIO36')):
    step('batch_connect_to_net', net_name=net, label_type='global_label', stub_length=2.54, pins=[dict(reference='J13', pin_number=pin)])
step('batch_connect_to_net', net_name='GPIO36', label_type='global_label', pins=[dict(reference='R33', pin_number='2')])
step('add_schematic_net_label', net='TFT_DC_GPIO21', label_type='global_label', x=41.91, y=44.45, rotation=180)
step('add_power_symbol', power_net='GND', x=120.65, y=26.67, rotation=180)
step('add_power_symbol', power_net='+3V3', x=116.84, y=26.67)
step('add_power_symbol', power_net='+3V3', x=135.89, y=54.61)
step('add_power_symbol', power_net='+5V', x=95.25, y=71.12)
step('add_power_symbol', power_net='GND', x=95.25, y=73.66)
E = [dict(reference='R%d' % i, value='33', fields={'LCSC PN': 'C17634'}) for i in list(range(9, 17)) + list(range(25, 33))]
E += [dict(reference='D%d' % i, fields={'LCSC PN': 'C233423'}) for i in range(1, 17)]
E += [dict(reference='J13', fields={'LCSC PN': 'C157972'}), dict(reference='J10', fields={'LCSC PN': 'C158012'}),
      dict(reference='R33', fields={'LCSC PN': 'C17673'}), dict(reference='C4', fields={'LCSC PN': 'C15850'}), dict(reference='C5', fields={'LCSC PN': 'C15850'}),
      dict(reference='U1', value='74HCT245'), dict(reference='U2', value='74HCT245')]
E += [dict(reference=r, fields={'LCSC PN': 'C29718'}) for r in RN]
E += [dict(reference='J%d' % (i + 1), value='CH%d' % i) for i in range(1, 9)]
step('batch_edit_schematic_components', create_missing=True, edits=E)
for y, t in ((251.52, 'Per line: GPIO (3V3, 10k pull-down) -> 74HCT245 @5V -> 33R -> [TVS SD05 to GND] -> JST-XH (1 DATA, 2 CLOCK, 3 GND)'),
             (255.52, 'DIR=+5V (A->B), /OE=GND. 5V from P6 or from J10 (1 = +5V, 2 = GND). J13 = TFT: GND, 3V3, SCL (GPIO0), SDA (GPIO6), RES (GPIO27), DC (GPIO21), CS (GPIO20), BL (GPIO36, 4.7k to 3V3)'),
             (259.52, 'Mapping: CH1 D2/C3  CH2 D4/C5  CH3 D22/C23  CH4 D24/C25  CH5 D26/C46  CH6 D32/C33  CH7 D47/C48  CH8 D53/C54')):
    step('add_schematic_text', text=t, x=131.83, y=y, size=2.0, justify='bottom')
json.dump(dict(schematic=sch.replace('/', '\\'), steps=S), open(out, 'w', encoding='utf-8'), indent=1)
print('steps', len(S), '- wires to delete', len(set(kill)), '- stale texts', len(stale), '- wires to add', len(W), '- components', len(C), '- edits', len(E))
