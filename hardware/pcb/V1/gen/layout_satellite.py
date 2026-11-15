# pixfrog satellite V1.1: the board brought in line with the schematic, placed and routed by coordinates (KiCad 10 python).
# usage: layout_satellite.py board_in.kicad_pcb netlist.xml board_out.kicad_pcb
#
# What moved from V1.0 (board 39.9 x 31.5 mm, two layers, every part on top):
#   - 5 V by a 60 V buck (LMR16006X, U2) in place of the LD1117: the 24 V build is now legal;
#   - J5 is the fan output, fed by that 5 V, no longer by the strip supply;
#   - the 249 ohm resistors and the J4 jumper header are gone: 33 ohm in series on each output;
#   - one low-capacitance unidirectional TVS (SD05) per line in place of the four SMAJ5.0CA;
#   - 10 k pull-downs on the two inputs;
#   - nothing but ground on the bottom copper: the plane is whole between J2 (strip) and J1 (supply).
# Everything is routed on the top copper; the bottom is the ground plane, reached by a via at each ground pad.
import sys, os, subprocess
import pcbnew
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from boardlib import Board, F, Bk, mm, V2

src, netlist, out = sys.argv[1], sys.argv[2], sys.argv[3]
tmp = os.path.join(os.path.dirname(os.path.abspath(out)), '_strip.kicad_pcb')
subprocess.run([sys.executable, os.path.join(HERE, 'strip_board.py'), src, netlist, tmp], check=True)
B = Board(tmp, netlist, 'pixfrog_satellite.kicad_sch')
b = B.b

# ---------------------------------------------------------------- placement (x, y, angle); the rest stays where it was
PLACE = {
    'D1': (12.3, 10.6, 270), 'R5': (14.6, 10.6, 270),                 # input 1: TVS and pull-down, above R1
    'D2': (4.0, 17.8, 180), 'R6': (4.1, 20.2, 180),                   # input 2: below J3
    'R3': (23.0, 11.6, 270), 'R4': (23.0, 14.6, 0),                   # output series resistors
    'D4': (26.3, 12.9, 90), 'D3': (25.4, 18.2, 0),                    # output TVS
    'C3': (11.3, 28.15, 180), 'U2': (12.3, 24.4, 270), 'C4': (15.15, 24.4, 270), 'D5': (15.0, 28.45, 270),
    'L1': (13.4, 19.8, 180), 'R8': (9.15, 24.45, 270), 'R7': (8.4, 21.4, 0), 'C2': (18.25, 18.5, 180),
}
B.sync(PLACE)
P = B.pad
VCC, GND, V5 = B.nn('J1', '2'), B.nn('J1', '1'), B.nn('U1', '5')
SW, CB, FB = B.nn('U2', '6'), B.nn('U2', '1'), B.nn('U2', '3')
assert (VCC, GND, V5) == ('VCC', 'GND', '+5V'), (VCC, GND, V5)
assert B.nn('J5', '1') == V5 and B.nn('J5', '2') == GND and B.nn('J2', '1') == VCC and B.nn('J2', '4') == GND
for ref in ('D1', 'D2', 'D3', 'D4', 'D5'):
    assert B.nn(ref, '2') == GND, ref                                  # anodes to ground

# ---------------------------------------------------------------- strip supply: J1 to J2, as on V1.0
B.track(VCC, [P('J1', '2'), (26.58, 27.3), P('J2', '1')], 5.0)

# ---------------------------------------------------------------- buck 12 / 24 V -> 5 V
x1, y1 = P('J1', '2')
B.track(VCC, [(x1, y1), (x1, 28.45), (13.0, 28.45)], 0.6)             # feed, through the gap between the pads of D5
B.track(VCC, [P('U2', '5'), (P('U2', '5')[0], 26.9)], 0.4)            # VIN down into the input capacitor
B.track(VCC, [P('U2', '4'), P('U2', '5')], 0.3)                       # SHDN tied to VIN: always on
xs, ys = P('U2', '6'); xc, yc = P('C4', '2'); xk, yk = P('D5', '1')
B.track(SW, [(xs, ys), (xc, ys)], 0.4)
B.track(SW, [(xc, yc + 0.2), (xc, 26.7), (xk, yk)], 0.5)              # switch node to the catch diode
B.track(SW, [(xc + 0.7, yc), (16.35, 24.85), (16.35, 22.3), (15.6, 21.55), (15.0, 21.2)], 0.4)   # and to the inductor
xb, yb = P('U2', '1'); xq, yq = P('C4', '1')
B.track(CB, [(xb, yb), (14.3, yb), (14.6, yq), (xq, yq)], 0.3)
xl, yl = P('L1', '2')
B.track(V5, [(xl, 18.2), (xl, 17.36), (19.2, 17.36)], 0.25)           # 5 V out: over the inductor to C1, C2 and U1
B.track(V5, [P('C1', '1'), P('C2', '1')], 0.3)
B.track(V5, [P('C1', '1'), (18.39, 15.49), (18.39, 14.06), (19.0, 13.45), P('U1', '5')], 0.2)
xr, yr = P('R7', '1')
B.track(V5, [(11.6, 20.0), (xr, 20.0), (xr, yr)], 0.3)
B.track(V5, [(xr, yr), (6.9, 22.3), (1.0, 22.3), (1.0, 0.6), (12.5, 0.6), (12.5, 2.9), P('J5', '1')], 0.5)   # fan, round the edge
xf, yf = P('U2', '3'); xa, ya = P('R8', '1'); xt, yt = P('R7', '2')
B.track(FB, [(xf, yf), (10.2, ya), (xa, ya)], 0.25)
B.track(FB, [(xt, yt), (xt, 22.5), (xa, 23.0), (xa, ya)], 0.25)

# ---------------------------------------------------------------- inputs
x2, y2 = P('J3', '2'); xd, yd = P('D1', '1'); xp, yp = P('R5', '1'); xi, yi = P('R1', '1')
D1I, D2I = B.nn('J3', '2'), B.nn('J3', '3')
B.track(D1I, [(x2, y2), (11.3, y2), (xd, 9.2), (xd, yd)])
B.track(D1I, [(xd, 9.6), (xp, 9.6)])
B.track(D1I, [(13.4, 9.6), (13.4, 13.0), (xi, 13.5)])
x3, y3 = P('J3', '3'); xj, yj = P('R2', '1'); xe, ye = P('D2', '1'); xg, yg = P('R6', '1')
B.track(D2I, [(x3, y3), (7.14, 15.2), (11.9, 15.2), (12.5, 15.8), (xj, yj)])
B.track(D2I, [(x3, y3), (x3, 17.0), (xe, 17.5), (xe, yg)])
B.track(B.nn('U1', '1'), [P('R1', '2'), (15.3, 13.7), (16.5, 12.5), P('U1', '1')])
B.track(B.nn('U1', '3'), [P('R2', '2'), (15.8, 15.2), (15.8, 14.9), (16.3, 14.4), P('U1', '3')])

# ---------------------------------------------------------------- outputs. Data1 (upper at U1, lower at J2) crosses
# Data2 between the two pads of R4.
D1O, D2O = B.nn('J2', '2'), B.nn('J2', '3')
B.track(B.nn('U1', '6'), [P('U1', '6'), (21.4, 12.5), (22.5, 11.4), (22.7, 11.0)])
B.track(B.nn('U1', '4'), [P('U1', '4'), (20.7, 14.6), P('R4', '1')])
xo, yo = P('R3', '2'); xk3, yk3 = P('D3', '1'); xj2, yj2 = P('J2', '2')
B.track(D1O, [(xo, yo), (xo, 17.8), (23.5, yk3), (xk3, yk3)])
B.track(D1O, [(xk3, yk3), (xk3, 19.0), (25.05, 19.7), (31.4, 19.7), (33.7, 22.0), (xj2, yj2)])
xo4, yo4 = P('R4', '2'); xk4, yk4 = P('D4', '1'); xj3, yj3 = P('J2', '3')
B.track(D2O, [(xo4, yo4), (28.2, yo4), (30.74, yj3), (xj3, yj3)])
B.track(D2O, [(xk4, yk4), (xk4, yo4)])

# ---------------------------------------------------------------- ground: a via to the plane at every ground pad
B.stub_via('D1', '2', 12.3, 12.45); B.stub_via('R5', '2', 14.6, 12.4)
B.stub_via('D2', '2', 2.0, 17.8); B.stub_via('R6', '2', 2.1, 20.2)
B.stub_via('D4', '2', 26.3, 10.9); B.stub_via('D3', '2', 27.45, 18.2)
B.track(GND, [P('C1', '2'), (16.7, 15.7), (16.3, 15.7)], 0.3); B.via(GND, 16.3, 15.7)
B.stub_via('C2', '2', 16.3, 18.3)
B.track(GND, [P('U1', '2'), (17.76, 13.45), (18.35, 12.86), (18.35, 11.91)], 0.2); B.via(GND, 18.35, 11.91)
B.stub_via('U2', '2', 12.3, 22.25)
B.stub_via('R8', '2', 7.8, P('R8', '2')[1])
B.stub_via('C3', '2', 8.6, 28.15, 0.5)
xa5, ya5 = P('D5', '2'); xg3, yg3 = P('C3', '2')
B.track(GND, [(xa5, ya5), (14.2, 30.1), (10.0, 30.1), (xg3, 29.2)], 0.4)   # catch diode back to the input capacitor
B.stub_via('D5', '2', 16.1, 29.95, 0.4)

# ---------------------------------------------------------------- silkscreen: the logo and the name move to the free
# top right corner; rev and connector names
DX, DY = 10.2, -5.6
for d in list(b.GetDrawings()):
    if d.GetLayer() != pcbnew.F_SilkS: continue
    if d.GetClass() == 'PCB_SHAPE':
        d.Move(V2(DX, DY))
    elif d.GetClass() == 'PCB_TEXT':
        d.Move(V2(DX, DY))
        d.SetTextSize(pcbnew.VECTOR2I(mm(0.8), mm(0.8))); d.SetTextThickness(mm(0.12))
        if d.GetText().startswith('V1'): d.SetText('V1.1')
B.text('FAN 5V', 15.2, 7.9, 0.8)
B.title('pixfrog satellite', 'V1.1', '2026-11-11')
B.save(out)
os.remove(tmp)
print('saved', out, '-', len(b.GetFootprints()), 'footprints')
