# pixfrog lilypad PWR: the geometry shared by the placement script and the routing script. Millimetres, KiCad axes
# (x to the right, y down), origin at the top left corner of the board.
#
#   top edge:    J1, the supply (earth, +48 V, 0 V from left to right: pins 3, 2, 1)
#   left edge:   J2, RS-485 from the controller (shield, D-, D+ from top to bottom: pins 1, 2, 3)
#   right edge:  J3, protected 48 V to the bars (+48 V, 0 V), then J4, RS-485 to the bars (D+, D-, shield from top to
#                bottom: pins 3, 2, 1)
# A terminal block has its pin 1 on the left for who faces its wire entries. J2 and J4 are numbered as an XLR, in the
# order of DMX512: 1 = shield, 2 = D-, 3 = D+. The nets are UP_DM and UP_DP (from the controller), DN_DM and DN_DP (to
# the bars). D+ is the A pin of a transceiver and D- its B pin, so each pair crosses once between its terminal and
# its transceiver.
#   upper half:  the 48 V path, J1 - F1 - R5 - Q1 - J3, with the current amplifier U2 above the shunt and the breaker U1
#                under it
#   lower half:  the logic supply and the RP2040, the block shared by the lilypad cards (../../core)
W, H = 100.0, 40.0
EDGE = 0.5                               # copper to board edge
HOLES = {'H1': (4.0, 4.0), 'H2': (96.0, 4.0), 'H3': (4.0, 36.0), 'H4': (96.0, 36.0)}
HEAD = 3.5                               # radius kept free of parts around a screw (its pads are 6.4 mm wide)

# The core block (../../core: logic supply, RP2040, USB, debug pads) is put here: its own coordinates moved by
# (CORE_DX, CORE_DY). Its lowest parts then sit 0.9 mm from the bottom edge of the board.
CORE_DX, CORE_DY = -108.0, 19.4

# Net classes, by the last part of the net name. Same values as the LED line card; EARTH is new.
#                 clearance, track, via, drill
CLASSES = {
    'PWR_48V': (0.3, 0.3, 0.8, 0.4),
    'HV':      (0.3, 0.25, 0.6, 0.3),
    'PWR':     (0.2, 0.4, 0.8, 0.4),
    '3V3':     (0.0, 0.3, 0.8, 0.4),
    'RS485':   (0.2, 0.25, 0.6, 0.3),
    'EARTH':   (0.3, 0.6, 0.6, 0.3),
}
MEMBERS = {
    'PWR_48V': ('48V_IN', '48V_A', '48V_SNS', '48V_PROT', 'VLOGIC', 'VLOGIC_IN'),
    'HV':      ('PROT_GATE', 'PROT_G', 'LOG_SW', 'LOG_BST'),
    'PWR':     ('VBUS', '3V3_USB'),
    '3V3':     ('+3V3',),
    'RS485':   ('UP_DP', 'UP_DM', 'DN_DP', 'DN_DM'),
    'EARTH':   ('CHASSIS', 'SHIELD_A', 'SHIELD_B'),
}
CLASS_OF = {n: c for c, ns in MEMBERS.items() for n in ns}
HV_CLR = 0.3                             # 48 V nets to anything else (pixfrog_lilypad_pwr.kicad_dru)
EARTH_CLR = 1.0                          # earth and cable shields to anything else


def last(net):
    return net.split('/')[-1]


def netclass(net):
    return CLASS_OF.get(last(net))


SHEETFILE = {'A': 'A_bus48.kicad_sch', 'B': 'B_protection.kicad_sch', 'C': 'C_logic_supply.kicad_sch',
             'D': 'D_mcu.kicad_sch', 'E': 'E_rs485.kicad_sch'}
TERMINALS = ('J1', 'J2', 'J3', 'J4')
# What each terminal carries, and which pin of a transceiver each wire of a pair goes to, checked against the netlist
# before anything is placed: (reference, pin): net
WIRING = {
    ('J1', '1'): 'GND', ('J1', '2'): '48V_IN', ('J1', '3'): 'CHASSIS',
    ('J2', '1'): 'SHIELD_A', ('J2', '2'): 'UP_DM', ('J2', '3'): 'UP_DP',
    ('J3', '1'): 'GND', ('J3', '2'): '48V_PROT',
    ('J4', '1'): 'SHIELD_B', ('J4', '2'): 'DN_DM', ('J4', '3'): 'DN_DP',
    ('U8', '6'): 'UP_DP', ('U8', '7'): 'UP_DM', ('U9', '6'): 'DN_DP', ('U9', '7'): 'DN_DM',     # D+ on the A pin, D- on the B pin
}

# The 48 V path runs along y = AXIS from the fuse to the tab of Q1.
AXIS = 9.45
# Where each part that is not in the core block goes: origin of the footprint, angle.
PLACE = {
    # ---- sheet A: terminal blocks (origin = pin 1), 48 V input, earth
    'J1': (21.1, 5.5, 180), 'J2': (5.5, 16.7, 270), 'J3': (94.5, 16.1, 90), 'J4': (94.5, 28.9, 90),
    'F1': (28.35, AXIS, 0), 'D1': (35.35, 11.75, 270), 'C3': (40.15, 11.05, 270), 'C4': (43.35, 10.85, 270),
    'TP2': (33.25, 6.65, 0), 'TP3': (86.0, 6.2, 0), 'D2': (79.0, 14.6, 270),
    'C1': (3.2, 10.95, 90), 'R1': (6.6, 10.95, 90), 'R2': (86.4, 36.3, 180), 'C2': (28.3, 2.2, 180), 'R3': (28.3, 4.8, 180),
    # ---- sheet B: breaker and measurements
    'R5': (50.85, AXIS, 0), 'U1': (50.35, 15.65, 270), 'Q1': (64.0, AXIS, 180), 'C5': (45.8, 10.85, 270),
    'R7': (42.05, 14.95, 270), 'R8': (46.35, 14.55, 0), 'R9': (46.35, 16.12, 180),
    'Q2': (38.0, 17.6, 0), 'R12': (34.2, 16.6, 0), 'R13': (34.2, 18.3, 180),
    'C6': (47.0, 17.72, 180), 'R10': (47.0, 19.3, 180), 'R11': (49.4, 21.9, 180), 'R6': (67.0, 16.2, 0),
    'U2': (50.85, 4.05, 0), 'C7': (55.15, 3.1, 0), 'R14': (46.05, 3.1, 180), 'C8': (42.25, 3.1, 180),
    'R15': (37.85, 5.05, 90), 'R16': (35.25, 4.225, 180), 'C9': (35.25, 2.35, 180),
    'R17': (82.3, 15.0, 270), 'D3': (82.9, 17.9, 0), 'R42': (85.0, 15.1, 270), 'R43': (86.7, 15.1, 90), 'C37': (86.0, 17.9, 0),
    # ---- sheet D: what is not the same on every card: fault LED, identification straps (100), thermistor
    'D9': (42.15, 19.6, 0), 'R33': (42.15, 17.8, 180), 'R36': (38.9, 21.4, 0), 'R38': (44.75, 23.8, 90), 'R39': (46.3, 23.8, 90),
    'RT1': (62.5, 2.6, 0),
    # ---- sheet E: one transceiver next to each RS-485 terminal block
    'U8': (17.2, 18.75, 180), 'R44': (12.0, 18.3, 270), 'C38': (15.2, 22.45, 0), 'C39': (18.4, 22.45, 0), 'R70': (21.9, 18.2, 270), 'D11': (13.2, 13.9, 90),
    'U9': (85.4, 25.0, 0), 'R45': (86.4, 29.1, 180), 'C40': (86.9, 21.0, 180), 'C41': (83.6, 21.0, 180), 'R71': (82.5, 29.5, 270), 'D12': (86.3, 32.4, 270),
}
PLACE.update({h: (x, y, 0) for h, (x, y) in HOLES.items()})

# What must be where, whatever the angle convention: pad -> net, checked after placement (catches a part turned the
# wrong way round). (reference, pad): (x, y)
EXPECT = {
    ('J1', '1'): (21.1, 5.5), ('J1', '3'): (10.94, 5.5), ('J2', '1'): (5.5, 16.7), ('J2', '3'): (5.5, 23.7),
    ('J3', '1'): (94.5, 16.1), ('J3', '2'): (94.5, 11.02), ('J4', '1'): (94.5, 28.9), ('J4', '3'): (94.5, 21.9),
    ('F1', '1'): (25.895, AXIS), ('D1', '1'): (35.35, 9.6), ('C3', '1'): (40.15, 9.575), ('R5', '1'): (47.8875, AXIS),
    ('U1', '1'): (51.35, 13.55), ('U1', '5'): (49.35, 13.55), ('U1', '10'): (51.35, 17.75),
    ('U2', '3'): (49.7125, 5.0), ('U2', '4'): (51.9875, 5.0),
    ('Q1', '1'): (71.65, 13.26), ('Q1', '7'): (71.65, 5.64),
    ('U8', '6'): (14.725, 18.115), ('U9', '6'): (87.875, 25.635), ('R44', '1'): (12.0, 16.8375),
    ('C1', '2'): (3.2, 9.475), ('R1', '2'): (6.6, 9.4875), ('R2', '1'): (87.8625, 36.3), ('C2', '2'): (26.825, 2.2),
    ('C6', '1'): (47.775, 17.72), ('R10', '1'): (47.825, 19.3), ('R17', '1'): (82.3, 14.0875), ('R42', '1'): (85.0, 14.275),
}

# Component side legends: text, x, y, size, angle.
LABELS = [(s, x, 12.0, 0.8, 0) for s, x in (('PE', 10.94), ('+48V', 16.02), ('0V', 21.1))]                 # J1, supply
LABELS += [(s, 9.95, y, 0.8, 0) for s, y in (('SH', 16.7), ('D-', 20.2), ('D+', 23.7))] + [('IN', 9.95, 26.9, 0.8, 90)]   # J2, from the controller
LABELS += [(s, 88.05, y, 0.8, 90) for s, y in (('+48V', 11.02), ('0V', 16.1))]                           # J3, 48 V to the bars
LABELS += [(s, 90.1, y, 0.8, 90) for s, y in (('D+', 21.9), ('D-', 25.4), ('SH', 28.9))] + [('OUT', 90.1, 32.5, 0.8, 90)]   # J4, to the bars
LABELS += [('48V', 82.9, 19.45, 0.8, 0), ('FAULT', 38.6, 19.9, 0.8, 0), ('STAT', 42.7, 22.9, 0.8, 0),
           ('pixfrog', 28.7, 13.6, 1.2, 0), ('lilypad', 28.7, 15.6, 1.2, 0), ('PWR', 28.7, 17.6, 1.2, 0)]
TP_LABEL = {'TP2': (-0.4, -1.7), 'TP3': (0.0, -1.9)}       # where the short name of a test pad goes, from its centre
BACK_TEXT = ['pixfrog lilypad PWR  2026-11  4 layers (In1 GND)',
             'J1 : 1 = 0V  2 = +48V  3 = PE    J2 IN, J4 OUT : 1 = SH  2 = D-  3 = D+    J3 : 1 = 0V  2 = +48V']
BACK_Y = 13.0
