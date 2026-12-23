# pixfrog pcb_led rev A (2026-11-11) - LED PCBs of a LINEA20 bar: 249.75 x 20.9 mm (0.25 mm assembly margin per board,
# 1 mm per metre), 1.0 mm thick, four boards per metre. TWO separate boards (two projects, two schematics):
#   '120' : pcb_led_120, 120 pixels per metre = 30 pixels per board at 8.333 mm
#   '60'  : pcb_led_60,   60 pixels per metre = 15 pixels per board at 16.667 mm
# Each pixel is a PAIR of WS2815B (12 V, dual data): row A at the top, row B at the bottom, 8 mm apart. The two rows are two
# parallel chains fed by the same DATA / BI inputs, so LED n of row A and LED n of row B always show the same pixel.
# References: U(2k-1) = row A of pixel k, U(2k) = row B of pixel k (C likewise). Nets: D<k>_<r> = DO of pixel k, row r
# (1 = A, 2 = B); DIN of pixel k row r = D<k-1>_<r> (D0 at the input); BIN = D<k-2>_<r>, the DO two pixels back (B0 = BI
# input for pixel 1, D0 for pixel 2).
# No population options any more: no 0 ohm bridges or selectors, every part is fitted.
# Back side: the connectors and the 10 uF bulk capacitor (between IN and FEED). IN = 1x6 male right angle SMD (hanxia HX PZ2.54-1x6P WT, C46061679), pins out of the left
# edge; OUT = 1x6 female right angle SMD (hanxia HX PM2.54-1x6P WT, C46061770) flush with the right edge; contacts from the
# top edge +12V, +12V, DATA, BI, GND, GND (2 + 2 contacts of 3 A). FEED = JST PH 6P side entry SMD (S6B-PH-SM4-TB, C265405,
# 15.9 mm wide: the XH one is 20.7 mm over its pads and does not fit between the nubs under the board), right of IN, opening
# toward the inside of the board (x > 0), same numbering as IN (pin 1 at the top edge): PHR-6 cable from the lilypad.
# Front: the LEDs and one 100 nF per LED on its internal VCC (pin 1), in the band between the two rows.
import sys
N_PIX = {'120': 30, '60': 15}
LENGTH, WIDTH, THICKNESS = 249.75, 20.9, 1.0
BOARDS = ('120', '60')
NAME = {'120': 'pixfrog_pcb_led_120', '60': 'pixfrog_pcb_led_60'}
TITLE = {'120': 'pixfrog pcb_led_120 - PCB LED 249.75 mm, 2 x 30 WS2815B, 120 px/m (rev A)',
         '60': 'pixfrog pcb_led_60 - PCB LED 249.75 mm, 2 x 15 WS2815B, 60 px/m (rev A)'}
R = 'Device:R'; Cc = 'Device:C'
FP = dict(C0603="Capacitor_SMD:C_0603_1608Metric", C1210="Capacitor_SMD:C_1210_3225Metric",
          LED6="LED_SMD:LED_WS2812_PLCC6_5.0x5.0mm_P1.6mm",
          HDR1M="pixfrog_lilypad:PinHeader_1x06_P2.54mm_Horizontal_SMD_HXPZ", HDR1F="pixfrog_lilypad:PinSocket_1x06_P2.54mm_Horizontal_SMD_HXPM",
          PH6="Connector_JST:JST_PH_S6B-PH-SM4-TB_1x06-1MP_P2.00mm_Horizontal")
LIB = {'Connector_Generic:Conn_01x06': {'1': (-5.08, 5.08), '2': (-5.08, 2.54), '3': (-5.08, 0.0), '4': (-5.08, -2.54), '5': (-5.08, -5.08), '6': (-5.08, -7.62)}}
POWER = {'GND': 'power:GND', '+12V': 'power:+12V'}
FLAGS = [('+12V', ('C61', '1')), ('GND', ('C61', '2'))]
ROT270 = set(); ROT90 = set()
XMAX = 800.0

def n_led(board): return 2 * N_PIX[board]
def caps(board):         # LEDs with a 100 nF: all of them (rev A: the bulk capacitor went to the back, the last pixel of the 120 has its own)
    return n_led(board)
def pixel(n): return (n + 1) // 2
def D(n):                # DO of U<n> = D<pixel>_<row> (row 1 = A, 2 = B): U1 -> D1_1, U2 -> D1_2, U3 -> D2_1 ...
    return 'D0' if n <= 0 else 'D%d_%d' % (pixel(n), 2 - n % 2)

def comps(board):
    C = []
    def add(ref, lib, val, fp, lcsc, pop='', ftrot=''):    # ftrot: "FT Rotation Offset", JLCPCB draws the part turned from KiCad's footprint
        C.append(dict(ref=ref, lib=lib, val=val, fp=fp, lcsc=lcsc, dnp=False, pop=pop, ftrot=ftrot))
    add('J1', 'Connector_Generic:Conn_01x06', 'IN 1x6 male CMS coude', FP['HDR1M'], 'C46061679', '1x6 male header 2.54 mm, right angle, SMD legs (hanxia HX PZ2.54-1x6P WT), back side, left board edge, pins out of the edge into the OUT socket of the previous board: 1,2 +12V - 3 DATA - 4 BI - 5,6 GND (pin 1 at the top edge)')
    add('J3', 'Connector_Generic:Conn_01x06', 'FEED JST PH 6P CMS couche', FP['PH6'], 'C265405', 'JST PH 6P side entry SMD (S6B-PH-SM4-TB), back side right of IN, opening toward the inside of the board, same pinout as IN: 1,2 +12V - 3 DATA - 4 BI - 5,6 GND (pin 1 at the top edge); PHR-6 cable from the lilypad (first board of the chain)')
    add('C61', Cc, '10uF 50V', FP['C1210'], 'C7472976', '12 V bulk capacitor, back side')
    for n in range(1, n_led(board) + 1):
        k = pixel(n); row = 'A' if n % 2 else 'B'
        add('U%d' % n, 'pixfrog_lilypad:WS2815B', 'WS2815B', FP['LED6'], 'C5446699', 'pixel %d row %s' % (k, row), ftrot='180')   # WS2815B-V1, white face (C22371536: black face)
        if n <= caps(board):
            add('C%d' % n, Cc, '100nF', FP['C0603'], 'C14663')
    add('J2', 'Connector_Generic:Conn_01x06', 'OUT 1x6 femelle CMS coude', FP['HDR1F'], 'C46061770', '1x6 female socket 2.54 mm, right angle, SMD legs (hanxia HX PM2.54-1x6P WT), back side, opening flush with the right board edge: takes the IN pins of the next board; 6,5 +12V - 4 DO - 3 BI out - 2,1 GND (pin 6 at the top edge, same positions as IN)')
    return C

def netmap(board):
    N, NC_PINS = {}, []
    def net(name, *pins): N.setdefault(name, []).extend(pins)
    NL = n_led(board)
    net('+12V', ('J3', '1'), ('J3', '2'), ('J1', '1'), ('J1', '2'), ('J2', '5'), ('J2', '6'), ('C61', '1'))
    net('GND', ('J3', '5'), ('J3', '6'), ('J1', '5'), ('J1', '6'), ('J2', '1'), ('J2', '2'), ('C61', '2'))
    net('D0', ('J1', '3'), ('J3', '3'))
    net('B0', ('J1', '4'), ('J3', '4'))
    for n in range(1, NL + 1):
        k = pixel(n); U, Cn = 'U%d' % n, 'C%d' % n
        net('+12V', (U, '2')); net('GND', (U, '5'))         # VDD = 12 V; VCC (pin 1) is the internal supply: 100 nF to GND, never 12 V
        if n <= caps(board): net('VCC%d' % n, (U, '1'), (Cn, '1')); net('GND', (Cn, '2'))
        else: NC_PINS.append((U, '1'))
        net(D(n - 2), (U, '4'))                              # DIN
        if n == NL - 1: net(D(n), (U, '3'), ('J2', '4'))     # DO of the last row A LED goes out
        else: net(D(n), (U, '3'))                            # the last DO of row B stays alone (NC)
        if k == 1: net('B0', (U, '6'))
        else: net(D(n - 4), (U, '6'))                        # BIN: two pixels back (D0 for pixel 2)
    net(D(NL - 3), ('J2', '3'))                              # BI out = DIN of the last row A LED (two pixels back for the next board)
    return N, NC_PINS

def nets(board):
    N, _ = netmap(board)
    out, lone = {}, []
    for name, pins in N.items():
        if len(pins) == 1: lone.append(pins[0])
        else: out[name] = pins
    return out, lone

def nc(board):
    return list(netmap(board)[1]) + nets(board)[1]

def SHEETS(board):
    NP = N_PIX[board]; NL = n_led(board)
    groups = [('Entree IN (J1, bord gauche) et FEED (J3, a droite de IN, cordon JST PH depuis la lilypad) ; condensateur de masse 10 uF', ['J1', 'J3', 'C61'])]
    for g in range((NP + 4) // 5):
        refs = []
        for k in range(5 * g + 1, min(NP, 5 * g + 5) + 1):
            for n in (2 * k - 1, 2 * k):
                refs.append('U%d' % n)
                if n <= caps(board): refs.append('C%d' % n)
        groups.append(('Pixels %d a %d : rangee A = U impairs, rangee B = U pairs ; BIN pris deux pixels en arriere' % (5 * g + 1, min(NP, 5 * g + 5)), refs))
    groups.append(('Sortie OUT (J2, bord droit) : 6,5 +12V - 4 DO (U%d) - 3 BI (%s) - 2,1 GND (memes positions que IN)' % (NL - 1, D(NL - 3)), ['J2']))
    return [('L', 'L_leds.kicad_sch', 'L', groups)]   # sheet name 'L': nets /L/... (no '/' in the name, it becomes {slash} in the nets)

def ROOT(board):
    NP = N_PIX[board]
    return [dict(text=TITLE[board], x=20.0, y=20.0, size=4.0, bold=True),
            dict(text='249.75 x 20.9 x 1.0 mm (marge de montage 1 mm par metre), 4 cartes par metre dans un profile LINEA20, LED face au diffuseur, deux rangees a 8 mm. %d px/m : %d pixels de deux WS2815B au pas de %.3f mm. Au dos : IN 1x6 male coude (bord gauche), OUT 1x6 femelle coude (bord droit), FEED JST PH 6P couche ouvert vers l\'interieur, et le condensateur de 10 uF entre IN et FEED.' % (4 * NP, NP, 250.0 / NP), x=20.0, y=26.0, size=1.8),
            dict(text='Deux rangees pilotees deux a deux : deux chaines DIN/DO paralleles nourries par la meme entree ; BIN de chaque LED pris deux pixels en arriere (WS2815 : une LED morte ne coupe pas la chaine). Brochage IN / OUT / FEED du haut : +12V +12V DATA BI GND GND.', x=20.0, y=31.0, size=1.8),
            dict(text='Symboles : pixfrog_lilypad:WS2815B (common/lib). Generateur : common/gen/design_pcb_led.py (rev A), plan common/gen/build.py, PCB common/gen/layout_pcb_led.py.', x=20.0, y=190.0, size=1.8)]
