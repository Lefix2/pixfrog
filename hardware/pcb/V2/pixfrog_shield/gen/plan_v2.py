# pixfrog shield V2: the schematic as data, turned into three lists of Konnect operations (channel sheet, DMX input
# sheet, root sheet). Nothing here writes a KiCad file: the lists are applied through the Konnect MCP tools.
# usage: plan_v2.py project_dir out_dir       (system python 3; reads the KiCad symbol libraries for the pin positions)
import sys, os, json
HERE = os.path.dirname(os.path.abspath(__file__))
for d in (os.path.join(HERE, '..', '..', '..', 'V1', 'gen'), os.path.join(HERE, '..', '..', 'pixfrog_v1_gen')):   # sympins.py: in the
    if os.path.isdir(d): sys.path.insert(0, d)                                                                # repo, in the working copy
from sympins import pins as sympins

proj, outd = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
os.makedirs(outd, exist_ok=True)
ROOT, CHAN, DMX = (os.path.join(proj, f) for f in ('pixfrog_shield_v2.kicad_sch', 'channel.kicad_sch', 'dmx_in.kicad_sch'))

# ------------------------------------------------------------------ parts: value, symbol, footprint, LCSC
R0603, C0603, C0805 = 'Resistor_SMD:R_0603_1608Metric', 'Capacitor_SMD:C_0603_1608Metric', 'Capacitor_SMD:C_0805_2012Metric'
PART = {
 'ISO':   ('CA-IS3741LW', 'Isolator:ADuM1401xRW', 'Package_SO:SOIC-16W_7.5x10.3mm_P1.27mm', 'C428891'),   # same pins as the ISO7741F
 'XCVR':  ('THVD2450DR', 'Interface_UART:THVD1450DR', 'Package_SO:SOIC-8_3.9x4.9mm_P1.27mm', 'C2672621'),
 'OR3':   ('74LVC1G332', '74xGxx:74LVC1G332', 'Package_TO_SOT_SMD:SOT-23-6', 'C51939612'),
 'INV':   ('74LVC1G04', '74xGxx:74LVC1G04', 'Package_TO_SOT_SMD:SOT-23-5', 'C7827'),
 'SSR':   ('TLP172AM', 'Relay_SolidState:TLP175A', 'Package_SO:Toshiba_SOIC-4-6_4.4x3.6mm_P1.27mm', 'C2152276'),
 'DCDC':  ('B0505S-1WR3', 'Converter_DCDC_Isolated:CRE1S0505SC', 'pixfrog_shield_v2:B0505S_SIP4_RoundPads', 'C7465178'),   # project footprint: gen/make_footprints.py
 'OPTO':  ('EL357N', 'Isolator:LTV-357T', 'Package_SO:SO-4_4.4x3.6mm_P2.54mm', 'C42379244'),
 'SM712': ('SM712', 'Diode:SM712_SOT23', 'Package_TO_SOT_SMD:SOT-23', 'C7420375'),
 'XH3':   ('XH-3', 'Connector_Generic:Conn_01x03', 'Connector_JST:JST_XH_B3B-XH-A_1x03_P2.50mm_Vertical', 'C144394'),
 'XH2':   ('5V_IN', 'Connector_Generic:Conn_01x02', 'Connector_JST:JST_XH_B2B-XH-A_1x02_P2.50mm_Vertical', 'C158012'),
 'XH8':   ('TFT', 'Connector_Generic:Conn_01x08', 'Connector_JST:JST_XH_B8B-XH-A_1x08_P2.50mm_Vertical', 'C157972'),
 'SH4V':  ('ENCODER', 'Connector_Generic:Conn_01x04', 'Connector_JST:JST_SH_BM04B-SRSS-TB_1x04-1MP_P1.00mm_Vertical', 'C160390'),
 'HDR10': ('AUX', 'Connector_Generic:Conn_01x10', 'Connector_PinHeader_2.54mm:PinHeader_1x10_P2.54mm_Vertical', 'C492409'),
 'J1':    ('Conn_02x20', 'Connector_Generic:Conn_02x20_Odd_Even', 'Connector_PinSocket_2.54mm:PinSocket_2x20_P2.54mm_Vertical', 'C132132'),
 'EXP':   ('TCA9535PWR', 'Interface_Expansion:TCA9535PWR', 'Package_SO:TSSOP-24_4.4x7.8mm_P0.65mm', 'C130204'),
 'LED':   ('green', 'Device:LED', 'LED_SMD:LED_0603_1608Metric', 'C12624'),
 'RN10k': ('10k', 'Device:R_Pack04', 'Resistor_SMD:R_Array_Convex_4x0603', 'C29718'),
 'JP':    ('TERM', 'Jumper:SolderJumper_2_Open', 'Jumper:SolderJumper-2_P1.3mm_Open_RoundedPad1.0x1.5mm', ''),
 'HOLE':  ('MountingHole', 'Mechanical:MountingHole', 'MountingHole:MountingHole_3.2mm_M3_DIN965', ''),
 'FLG':   ('PWR_FLAG', 'power:PWR_FLAG', '', ''),
}
def R(v, lcsc): return (v, 'Device:R', R0603, lcsc)
def C(v, fp, lcsc): return (v, 'Device:C', fp, lcsc)
RES = {'0': 'C21189', '100': 'C22775', '120': 'C22787', '330': 'C23138', '1k': 'C21190', '2.2k': 'C4190', '10k': 'C25804'}
C100n, C10u, C22u = C('100nF', C0603, 'C14663'), C('10uF', C0805, 'C15850'), C('22uF', C0805, 'C45783')
# Parts that JLCPCB draws in another direction than KiCad: degrees added to their angle in the position file by the
# Fabrication Toolkit plugin (field "FT Rotation Offset"). Seen in the placement viewer of JLCPCB, see the README.
JLC_ROT = {'C7465178': '270', 'C2152276': '270', 'C132132': '270', 'C492409': '270', 'C158012': '180', 'C157972': '180'}


class Sheet:
    def __init__(self, path):
        self.path = path; self.comps = []; self.pos = {}; self.nets = {}; self.kind = {}; self.ops_tail = []; self.lcsc = {}; self.rot = {}
    def add(self, ref, part, x, y, value=None):
        v, lib, fp, lcsc = part
        self.comps.append(dict(lib_id=lib, x=x, y=y, reference=ref, value=value or v, **({'footprint': fp} if fp else {})))
        self.pos[ref] = (lib, x, y)
        if lcsc: self.lcsc[ref] = lcsc
        if lcsc in JLC_ROT: self.rot[ref] = JLC_ROT[lcsc]
    def xy(self, ref, pin):
        lib, x, y = self.pos[ref]
        for u, num, name, px, py, ang, typ in sympins(lib)['pins']:
            if num == str(pin): return round(x + px, 2), round(y - py, 2), ang
        raise KeyError((ref, pin))
    def net(self, name, pins, kind='local'):
        """pins: 'U3.7 R5.1' ; kind: local (label of the sheet) or global"""
        self.nets.setdefault(name, []).extend(p.split('.') for p in pins.split()); self.kind[name] = kind
    def ops(self):
        o = [dict(op='place', schematic=self.path, components=self.comps)]
        for name, ps in self.nets.items():
            o.append(dict(op='net', schematic=self.path, net=name, label=self.kind[name], pins=[dict(reference=r, pin_number=p) for r, p in ps]))
        o.append(dict(op='fields', schematic=self.path, field='LCSC PN', values=self.lcsc))
        if self.rot: o.append(dict(op='fields', schematic=self.path, field='FT Rotation Offset', values=self.rot))
        return o + self.ops_tail
    def hlabel(self, name, ref, pin):
        x, y, ang = self.xy(ref, pin)
        self.ops_tail.append(dict(op='hlabel', schematic=self.path, net=name, x=x, y=y, rotation=(ang + 180) % 360, note='on pin %s of %s' % (pin, ref)))
    def power(self, rail, ref, pin):
        x, y, ang = self.xy(ref, pin)
        self.ops_tail.append(dict(op='power', schematic=self.path, power_net=rail, x=x, y=y, note='on pin %s of %s' % (pin, ref)))
    def nc(self, pins):
        self.ops_tail.append(dict(op='nc', schematic=self.path, points=[dict(x=self.xy(*p.split('.'))[0], y=self.xy(*p.split('.'))[1]) for p in pins.split()]))
    def text(self, s, x, y, size=2.0):
        self.ops_tail.append(dict(op='text', schematic=self.path, text=s, x=x, y=y, size=size, justify='left top' if chr(10) in s else 'left bottom'))


def port(S, o, receive_only=False):
    """The isolated part every port has: DC/DC, isolator, transceiver, connector. o: reference offset.
    The connector is numbered as the XLR it goes to: 1 = isolated common; the sheet wires the pair on 2 and 3."""
    r = lambda p, n: '%s%d' % (p, o + n)
    S.add(r('PS', 1), PART['DCDC'], 116.84, 132.08)
    S.add(r('U', 3), PART['ISO'], 116.84, 60.96)
    S.add(r('U', 4), PART['XCVR'], 182.88, 58.42)
    S.add(r('J', 1), PART['XH3'], 269.24, 83.82, 'DMX_IN' if receive_only else 'OUT')
    S.add(r('C', 1), C10u, 88.90, 132.08); S.add(r('C', 2), C10u, 144.78, 132.08)
    S.add(r('C', 3), C100n, 86.36, 40.64); S.add(r('C', 4), C100n, 147.32, 40.64); S.add(r('C', 5), C100n, 198.12, 38.10)
    S.add(r('R', 6), R('330', RES['330']), 154.94, 132.08)
    S.net('+5V', '%s.2 %s.1' % (r('PS', 1), r('C', 1)))
    S.net('GND', '%s.1 %s.2 %s.2 %s.2' % (r('PS', 1), r('C', 1), r('U', 3), r('C', 3)))
    S.net('+3V3', '%s.1 %s.1' % (r('U', 3), r('C', 3)))
    S.net('VISO', '%s.4 %s.1 %s.16 %s.10 %s.1 %s.8 %s.1 %s.1' % (r('PS', 1), r('C', 2), r('U', 3), r('U', 3), r('C', 4), r('U', 4), r('C', 5), r('R', 6)))
    S.net('GNDISO', '%s.3 %s.2 %s.9 %s.2 %s.5 %s.2 %s.2 %s.1' % (r('PS', 1), r('C', 2), r('U', 3), r('C', 4), r('U', 4), r('C', 5), r('R', 6), r('J', 1)))
    S.power('+5V', r('C', 1), 1); S.power('GND', r('C', 1), 2); S.power('+3V3', r('C', 3), 1)


# ================================================================== channel sheet (drawn once, used eight times)
# Two fault-protected transceivers and nothing else on the cable. U4: DATA in TTL (output A), disabled in RS-485.
# U5: CLOCK in TTL (output A), the pair in RS-485. K1 keeps the B output of U5 (CLOCK inverted, in TTL) off pin 2 unless
# RS-485. So pin 2 is DATA or D- and pin 3 is CLOCK or D+: the nets of the two wires are named DM and DP.
ch = Sheet(CHAN)
port(ch, 0)
ch.add('U1', PART['OR3'], 45.72, 50.80); ch.add('U2', PART['INV'], 45.72, 88.90)
ch.add('U5', PART['XCVR'], 182.88, 111.76); ch.add('U6', PART['OPTO'], 157.48, 88.90)
ch.add('K1', PART['SSR'], 223.52, 106.68)
ch.add('R1', R('0', RES['0']), 238.76, 68.58); ch.add('R2', R('0', RES['0']), 251.46, 68.58)
ch.add('R3', R('330', RES['330']), 208.28, 93.98); ch.add('R4', R('330', RES['330']), 134.62, 88.90)
ch.add('R5', R('100', RES['100']), 86.36, 83.82); ch.add('R7', R('10k', RES['10k']), 160.02, 121.92)
ch.add('C6', C100n, 147.32, 106.68); ch.add('C7', C100n, 66.04, 73.66)
ch.net('+3V3', 'U1.5 U2.5 C7.1 R3.1'); ch.net('GND', 'U1.2 U2.3 C7.2 U6.2')
ch.net('VISO', 'U5.8 U4.2 C6.1 U6.4'); ch.net('GNDISO', 'U5.5 U5.2 C6.2 R7.2')   # U4.2 = /RE high: that receiver is never used; U5.2 low: this one is always on
ch.net('DE', 'U1.4 U3.5'); ch.net('TTL_ON', 'U2.4 U1.3 R4.1 K1.3')              # U1: DE of U5 = TTL or TXEN1 or TXEN2
ch.net('LED1', 'R3.2 K1.1'); ch.net('LED2', 'R4.2 U6.1')                        # relay lit in RS-485, opto lit in TTL
ch.net('D_I', 'U3.14 U4.4'); ch.net('C_I', 'U3.13 U5.4'); ch.net('DE_I', 'U3.12 U5.3'); ch.net('RO_I', 'U5.1 U3.11')
ch.net('DE2', 'U6.3 U4.3 R7.1')                                                 # DE of U4: the opto pulls it to VISO in TTL
ch.net('RO_L', 'U3.6 R5.2')
ch.net('DRV_DM', 'U4.6 K1.4 R1.1'); ch.net('LINE_DM', 'R1.2 J1.2')              # pin 2: DATA in TTL, D- in RS-485
ch.net('B_SW', 'U5.7 K1.6'); ch.net('DRV_DP', 'U5.6 R2.1'); ch.net('LINE_DP', 'R2.2 J1.3')   # pin 3: CLOCK in TTL, D+ in RS-485
for name, pin in (('D', 'U3.3'), ('D', 'R5.1'), ('C', 'U3.4'), ('RS485', 'U3.7'), ('RS485', 'U2.2'),
                  ('TXEN1', 'U1.1'), ('TXEN2', 'U1.6')):          # the two transmit enables, ORed: the root says what drives each
    ch.hlabel(name, *pin.split('.'))
ch.nc('U4.1 U4.7')
ch.text('One output of the pixfrog shield V2 (sheet used 8 times)\n'
        'Left of the isolator: 3.3 V logic of the controller. Right: isolated side, on its own DC/DC.', 25.4, 17.0, 2.2)
ch.text('RS485 = 0 (state at reset): TTL. The top transceiver drives DATA on its A output and the\n'
        'bottom one drives CLOCK. The relay is open: the B output of the bottom one carries CLOCK inverted.\n'
        'RS485 = 1: the opto turns the top transceiver off and the relay puts the B output of the bottom\n'
        'one on pin 2 of the connector: the bottom transceiver is on the pair, D+ (its A) on pin 3 and\n'
        'D- (its B) on pin 2. It transmits when TXEN1 or TXEN2 is 1.\n'
        'TXEN1: one bit per output, from the I2C expander. 1 = always transmits (DMX512 output).\n'
        'TXEN2: GPIO1, common to the eight outputs. 1 = transmit, 0 = listen (RibBit link).\n'
        'In RS-485 the frames go out on C, and the reply of the line comes back on D through the\n'
        'isolator (output enabled by RS485).\n'
        'Connector numbered as the XLR: 1 = isolated common, 2 = DATA or D-, 3 = CLOCK or D+.\n'
        'That is the order of DMX512 (ANSI E1.11): nothing is inverted, in DMX512 or on the RibBit link.\n'
        'Only the transceivers (+/-70 V) and the open relay (60 V) face the cable: 48 V can stay.\n'
        'The two 0 ohm are there for damping trials: a real value can overheat on a short to 5..24 V.\n'
        'Symbols: ADuM1401 for the CA-IS3741LW (same pins), LTV-357T for the EL357N (same pins).\n'
        'The 330 ohm across the isolated 5 V is the minimum load of the unregulated DC/DC.', 25.4, 150.0, 1.8)

# ================================================================== DMX512 input sheet
dm = Sheet(DMX)
port(dm, 90, receive_only=True)
dm.add('D93', PART['SM712'], 236.22, 60.96)
dm.add('R97', R('100', RES['100']), 86.36, 83.82); dm.add('R98', R('120', RES['120']), 218.44, 86.36); dm.add('JP91', PART['JP'], 236.22, 86.36)
dm.net('+3V3', 'U93.7'); dm.net('GND', 'U93.3 U93.4 U93.5')           # output always enabled, unused inputs to ground
dm.net('GNDISO', 'U94.2 U94.3 U94.4 D93.3')                           # receiver always on, driver off for good: this port only listens
dm.net('RO_I', 'U94.1 U93.11')
dm.net('RO_L', 'U93.6 R97.2'); dm.net('DMX_RX_GPIO20', 'R97.1', 'global')
dm.net('LINE_DP', 'U94.6 D93.1 J91.3 R98.1')                          # Data+ : pin 3, as on the XLR (ANSI E1.11)
dm.net('LINE_DM', 'U94.7 D93.2 J91.2 JP91.2'); dm.net('TERM', 'R98.2 JP91.1')  # Data- : pin 2
dm.nc('U93.12 U93.13 U93.14')
dm.text('DMX512 input of the pixfrog shield V2, for a console without Ethernet\n'
        'Isolated, receive only: the driver of the transceiver is disabled by wiring.\n'
        'J91, numbered as the XLR (ANSI E1.11): 1 = isolated common, 2 = Data-, 3 = Data+.\n'
        'JP91 closed: 120 ohm termination, when the shield is the last receiver of the DMX line.', 25.4, 150.0, 1.8)

# ================================================================== root sheet
rt = Sheet(ROOT)
rt.add('J1', PART['J1'], 55.88, 111.76)
rt.add('U1', PART['EXP'], 149.86, 76.20); rt.add('U2', PART['EXP'], 149.86, 172.72)
rt.add('C1', C100n, 121.92, 40.64); rt.add('C2', C100n, 121.92, 137.16); rt.add('C3', C10u, 109.22, 40.64)
rt.add('C4', C22u, 30.48, 215.90); rt.add('C5', C22u, 40.64, 215.90); rt.add('C6', C100n, 50.80, 215.90)
rt.add('R1', R('2.2k', RES['2.2k']), 96.52, 55.88); rt.add('R2', R('2.2k', RES['2.2k']), 104.14, 55.88)
rt.add('R3', R('2.2k', RES['2.2k']), 96.52, 238.76); rt.add('R4', R('10k', RES['10k']), 30.48, 180.34)
rt.add('R5', R('10k', RES['10k']), 190.50, 233.68); rt.add('R6', R('10k', RES['10k']), 200.66, 248.92)
rt.add('R8', R('1k', RES['1k']), 195.58, 190.50)
rt.add('D1', PART['LED'], 210.82, 190.50)
for k in range(8): rt.add('RN%d' % (k + 1), PART['RN10k'], 205.74 + 20.32 * (k % 4), 40.64 + 25.4 * (k // 4))
rt.add('J10', PART['XH2'], 30.48, 198.12); rt.add('J13', PART['XH8'], 160.02, 248.92); rt.add('J14', PART['SH4V'], 96.52, 198.12)   # I2C encoder (seesaw), vertical socket
rt.add('J15', PART['HDR10'], 205.74, 165.10)
rt.add('RN9', PART['RN10k'], 261.62, 205.74)                           # the four hardware version straps
for k, (x, y) in enumerate(((30.48, 264.16), (43.18, 264.16), (55.88, 264.16), (68.58, 264.16))): rt.add('H%d' % (k + 1), PART['HOLE'], x, y)
for k in range(3): rt.add('#FLG0%d' % (k + 1), PART['FLG'], 66.04 + 10.16 * k, 215.90)
GPIO = {1: ('D', 2), 2: ('D', 4), 3: ('D', 22), 4: ('D', 24), 5: ('D', 26), 6: ('D', 32), 7: ('D', 47), 8: ('D', 54)}
CLK = {1: 3, 2: 5, 3: 23, 4: 25, 5: 46, 6: 33, 7: 48, 8: 27}
DN = {n: 'D%d_GPIO%d' % (n, GPIO[n][1]) for n in range(1, 9)}; CN = {n: 'C%d_GPIO%d' % (n, CLK[n]) for n in range(1, 9)}
J1PIN = {2: 21, 3: 19, 4: 18, 5: 16, 22: 12, 23: 7, 24: 27, 25: 28, 26: 31, 46: 36, 32: 26, 33: 29, 47: 37, 48: 33, 54: 32, 27: 38,
         1: 22, 20: 13, 0: 23, 6: 15, 21: 11, 36: 24, 7: 3, 8: 5}       # GPIO -> pin of the 2x20 header
rt.net('+3V3', 'J1.1 J1.17 U1.24 U2.24 U2.21 RN9.4 C1.1 C2.1 C3.1 R1.1 R2.1 R3.1 R5.1 D1.2 J13.2 J14.2 J15.1 #FLG01.1')
rt.net('+5V', 'J1.2 J1.4 J10.1 C4.1 C5.1 C6.1 #FLG02.1')
rt.net('GND', ' '.join('J1.%d' % p for p in (6, 9, 14, 20, 25, 30, 34, 39)) + ' U1.12 U1.21 U1.2 U1.3 U2.12 U2.2 U2.3 RN9.1 RN9.2 RN9.3 C1.2 C2.2 C3.2 C4.2 C5.2 C6.2 '
       'R4.2 R6.2 J10.2 J13.1 J14.1 J15.10 #FLG03.1 ' + ' '.join('RN%d.%d' % (k, p) for k in range(1, 9) for p in (1, 2, 3, 4)))
rt.net('SDA_GPIO7', 'J1.3 U1.23 U2.23 R1.2 J14.3', 'global'); rt.net('SCL_GPIO8', 'J1.5 U1.22 U2.22 R2.2 J14.4', 'global')
for n in range(1, 9):
    a, i = divmod(n - 1, 4)                                            # arrays of four: RN1/2 on D, RN3/4 on C, RN5/6 RS485, RN7/8 TXEN1
    rt.net(DN[n], 'J1.%d RN%d.%d' % (J1PIN[GPIO[n][1]], 1 + a, 8 - i), 'global')
    rt.net(CN[n], 'J1.%d RN%d.%d' % (J1PIN[CLK[n]], 3 + a, 8 - i), 'global')
    rt.net('RS485_%d' % n, 'U1.%d RN%d.%d' % (3 + n, 5 + a, 8 - i), 'global')
    rt.net('TXEN1_%d' % n, 'U1.%d RN%d.%d' % (12 + n, 7 + a, 8 - i), 'global')
    rt.net('AUX%d' % (n - 1), 'U2.%d J15.%d' % (12 + n, 1 + n), 'global')
rt.net('TXEN2_GPIO1', 'J1.22 R4.1', 'global'); rt.net('DMX_RX_GPIO20', 'J1.13', 'global')
rt.net('TFT_BL_GPIO36', 'J1.24 R3.2 J13.8', 'global')                  # as on V1.1: the display module has its own backlight switch
rt.net('TFT_SCLK_GPIO0', 'J1.23 J13.3', 'global'); rt.net('TFT_MOSI_GPIO6', 'J1.15 J13.4', 'global'); rt.net('TFT_DC_GPIO21', 'J1.11 J13.6', 'global')
rt.net('TFT_RES', 'U2.4 R5.2 J13.5', 'global'); rt.net('TFT_CS', 'U2.5 R6.1 J13.7', 'global')
rt.net('STAT_LED_N', 'U2.6 R8.2'); rt.net('LED_K', 'R8.1 D1.1')
for k in range(4): rt.net('VER%d' % k, 'U2.%d RN9.%d' % (8 + k, 8 - k))      # U2 P04..P07: hardware version, 10 k to ground, ground, ground, 3V3
rt.nc('J1.8 J1.10 J1.35 J1.40 U1.1 U2.1 U2.7')
rt.power('+3V3', 'C3', 1); rt.power('+5V', 'C4', 1); rt.power('GND', 'C4', 2)
rt.text('pixfrog shield V2 - 8 isolated outputs, each TTL (as V1) or RS-485, and a DMX512 input. Study: nothing built.', 25.4, 17.78, 3.0)
rt.text('U1 = 0x20: P0n = RS485_n (0 at reset = TTL), P1n = TXEN1_n (1 = always transmits: DMX512 output).\n'
        'TXEN2 = GPIO1, common to the eight outputs: 1 = transmit, 0 = listen (RibBit link).\n'
        'R4 holds TXEN2 low from reset. In RS-485 an output transmits while TXEN1 or TXEN2 is 1.', 121.92, 110.5)
rt.text('U2 = 0x21: P00 TFT reset, P01 TFT chip select, P02 status LED (0 = lit), P10..P17 on J15.\n'
        'P04..P07 = VER0..VER3, hardware version of the board: RN9 pulls VER0, VER1, VER2 to ground\n'
        'and VER3 to 3V3 through 10 k each. Read as P07..P04 = 1000.', 121.92, 207.5)
rt.text('J1 pin 35 (GPIO53) stays free: the devkit uses it to enable its speaker amplifier. Pin 40 (GPIO45) switches the microSD supply.', 25.4, 25.40)
rt.text('GPIO36 is a boot strap (high at reset to flash): R3 pulls it up, as R33 does on the V1.1 shield.\n'
        'It drives the BL input of the display module directly (PWM, active high), as on V1.1.', 25.4, 275.5)
SHEETS = [dict(name='CH%d' % n, file='channel.kicad_sch', x=309.88 + 45.72 * ((n - 1) // 4), y=35.56 + 30.48 * ((n - 1) % 4), width=30.48, height=20.32,
               pins={'D': DN[n], 'C': CN[n], 'RS485': 'RS485_%d' % n, 'TXEN1': 'TXEN1_%d' % n, 'TXEN2': 'TXEN2_GPIO1'}) for n in range(1, 9)]
SHEETS.append(dict(name='DMX_IN', file='dmx_in.kicad_sch', x=309.88, y=170.18, width=30.48, height=15.24, pins={}))

json.dump(dict(schematic=CHAN, steps=ch.ops()), open(os.path.join(outd, 'channel.json'), 'w', encoding='utf-8'), indent=1)
json.dump(dict(schematic=DMX, steps=dm.ops()), open(os.path.join(outd, 'dmx_in.json'), 'w', encoding='utf-8'), indent=1)
json.dump(dict(schematic=ROOT, steps=rt.ops(), sheets=SHEETS), open(os.path.join(outd, 'root.json'), 'w', encoding='utf-8'), indent=1)
for name, S in (('channel', ch), ('dmx_in', dm), ('root', rt)):
    print('%-8s %3d parts, %3d nets, %3d operations' % (name, len(S.comps), len(S.nets), len(S.ops())))
