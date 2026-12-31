# pixfrog shield V2: the geometry shared by the placement script and the routing script. Millimetres, KiCad axes.
#
# The board is cut in ten isolation domains: the logic of the controller, and one island per port (eight outputs, the
# DMX512 input). Copper of two domains never comes closer than BAR. Each domain is given here as the rectangles its
# copper may use; a part that straddles a barrier line has its pads on both sides, each inside its own domain.

X0, X1 = 100.0, 188.5                    # left and right edges: as the V1 shield
YT, YB = 41.5, 115.0                     # top edge 8.5 mm above the V1 one; bottom edge as V1; the V1 notch is filled
RAD = 3.0
HOLES = {'H1': (136.0, 53.5), 'H2': (185.0, 53.5), 'H3': (185.0, 111.5), 'H4': (136.0, 111.5)}   # as V1
HEAD = 3.3                               # radius kept free of copper (outer layers) and of parts around a screw
HOLE_D = 3.2
YC = (64.1, 76.3, 88.7, 100.9)           # barrier lines of the four rows of outputs
DIR = (-1, +1, -1, +1)                   # where the island is: -1 above its line, +1 below
DEPTH, GAP = 6.2, 0.75                   # an island goes from GAP to DEPTH away from its line
XM = 138.8                               # the right column is the left one mirrored about this x
CHAN = {(0, 0): 8, (0, 1): 7, (0, 2): 6, (0, 3): 5, (1, 0): 4, (1, 1): 3, (1, 2): 2, (1, 3): 1}   # (column, row) -> output
YDMX = 51.7                              # barrier line of the DMX512 input, island below: one more row, 12.4 mm above the first
XJ_DMX = 124.0                           # its connector: next to its isolator, clear of the screw H1

EDGE = 0.5                               # copper to board edge
BAR = 1.0                                # copper of one domain to copper of another
FAR = DEPTH - 0.5                        # an island's copper stops here, 0.5 mm short of the middle of the gap to the next domain
XI = ((X0 + EDGE, XM - 0.5), (XM + 0.5, 176.6))    # x range of the island copper, left and right column (176.6: just past the DC/DC pins)


def _ybox(yc, d, lo, hi):
    return tuple(sorted((yc + d * lo, yc + d * hi)))


ISLANDS = {}                             # name -> (x0, y0, x1, y1), where the copper of that port's isolated side may be
for (_col, _row), _n in CHAN.items():
    _ya, _yb = _ybox(YC[_row], DIR[_row], GAP, FAR)
    ISLANDS['CH%d' % _n] = (XI[_col][0], _ya, XI[_col][1], _yb)
ISLANDS['DMX IN'] = (X0 + EDGE, YDMX + GAP, 132.5, YDMX + FAR)    # stops short of the head of the screw H1

XK = XI[1][1] + BAR                      # west side of the corridor that runs along the 2x20 socket
XR, YBOT, YTOP = X1 - EDGE, YB - EDGE, YT + EDGE
YTB = YC[0] - (FAR + BAR)                # bottom of the top band
YZB = YC[3] + (FAR + BAR)                # top of the bottom band
XD = ISLANDS['DMX IN'][2] + BAR          # logic starts here, east of the DMX512 island
# The logic domain: overlapping rectangles (top band, its strip above the DMX512 island, corridor, the two bands between
# the rows of outputs, bottom band). Their union is a comb whose back is the corridor.
LOGIC = [(XD, YTOP, XR, YTB), (X0 + EDGE, YTOP, XR, YDMX - GAP), (XK, YTOP, XR, YBOT),
         (X0 + EDGE, YC[0] + GAP, XR, YC[1] - GAP), (X0 + EDGE, YC[2] + GAP, XR, YC[3] - GAP), (X0 + EDGE, YZB, XR, YBOT)]
LOGIC_POLY = [(X0 + EDGE, YTOP), (XR, YTOP), (XR, YBOT), (X0 + EDGE, YBOT), (X0 + EDGE, YZB), (XK, YZB),
              (XK, YC[3] - GAP), (X0 + EDGE, YC[3] - GAP), (X0 + EDGE, YC[2] + GAP), (XK, YC[2] + GAP),
              (XK, YC[1] - GAP), (X0 + EDGE, YC[1] - GAP), (X0 + EDGE, YC[0] + GAP), (XK, YC[0] + GAP),
              (XK, YTB), (XD, YTB), (XD, YDMX - GAP), (X0 + EDGE, YDMX - GAP)]

# DM, DP: the wires of pins 2 and 3 of a port. DM is DATA in TTL and D- in RS-485, DP is CLOCK in TTL and D+ in RS-485.
ISO_NETS = {'VISO', 'GNDISO', 'D_I', 'C_I', 'DE_I', 'DE2', 'RO_I', 'DRV_DM', 'DRV_DP', 'A_SW', 'LINE_DM', 'LINE_DP', 'TERM'}


def domain(net):
    """'CH3', 'DMX IN' ... for a net of an isolated side, None for a net of the logic (or no net)."""
    if net.startswith('/') and net.split('/')[-1] in ISO_NETS: return net.split('/')[1].replace('_', ' ')
    return None


def netclass(dom):
    return 'ISO_' + dom.replace(' ', '_')
