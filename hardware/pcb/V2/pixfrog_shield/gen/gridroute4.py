# A maze router for the V2 shield (KiCad 10 python, numpy): the two-layer router of the V1 scripts, made to work on any
# number of copper layers, with isolation domains and planes.
#
# Tracks run on a square grid (0.15 mm: track + clearance is two steps, a via and a track three, two vias four), at 0 or
# 45 degrees, with through vias. The nets negotiate (the PathFinder scheme): each one is routed again and again by the
# cheapest way, where passing too close to another net's route is allowed but has a price, and that price goes up round
# after round until no two routes are within clearance. Two things keep the last nets from fighting for ever over the
# same ground: what a cell has cost in the past rounds multiplies what sharing it costs now, and two nets that go on
# clashing pay more and more for each other's ground, wherever it is (negotiate, _rivals).
#
# - Clearance to the copper already on the board (pads, tracks drawn by coordinates) is kept by construction: each piece
#   is drawn into two maps per layer, grown by what a track centre and a via centre must keep away from it: the
#   clearance of the board, or the pad's or its footprint's own when it asks for more. The margin covers the points of
#   a segment that lie between two grid points. Between two routes of the router no margin is needed: both are on the
#   grid, and on a grid the closest points of two routes are grid points.
# - A net belongs to a domain: a mask says where its tracks and its vias may be. It has its own list of layers.
# - A net may have a plane (a layer that a zone will fill with it): each of its pads is then joined to the plane by a
#   via, or to copper of the net that is already on the plane (a through-hole pin, another via).
# - A search works in a window around the pads of the net, and on the whole board when that fails.
# - The same board comes out at every run: nothing is drawn at random, what is added up is added in a fixed order, and
#   the pads are read by reference and number, not in the order of the file.
import math, heapq, time, collections, pickle
import numpy as np
import pcbnew
try:
    from scipy.sparse import csr_matrix
    from scipy.sparse.csgraph import dijkstra
except ImportError:                                         # no scipy: the long nets are searched with a coarser guess of the way
    csr_matrix = None

NM = 1e6
DIRS = ((1, 0), (1, 1), (0, 1), (-1, 1), (-1, 0), (-1, -1), (0, -1), (1, -1))
STEP = (1.0, 1.41421356) * 4
INF = float('inf')
EPS = 1e-4


def d_disc(cx, cy, r):
    return lambda X, Y: np.hypot(X - cx, Y - cy) - r


def d_seg(x1, y1, x2, y2, hw):
    dx, dy = x2 - x1, y2 - y1; L2 = dx * dx + dy * dy
    def f(X, Y):
        if L2 == 0: return np.hypot(X - x1, Y - y1) - hw
        t = np.clip(((X - x1) * dx + (Y - y1) * dy) / L2, 0, 1)
        return np.hypot(X - x1 - t * dx, Y - y1 - t * dy) - hw
    return f


def d_rect(cx, cy, hx, hy, deg, rr=0.0):
    c, s = math.cos(math.radians(deg)), math.sin(math.radians(deg))
    def f(X, Y):
        u = (X - cx) * c - (Y - cy) * s; v = (X - cx) * s + (Y - cy) * c
        qx = np.abs(u) - (hx - rr); qy = np.abs(v) - (hy - rr)
        return np.hypot(np.maximum(qx, 0), np.maximum(qy, 0)) + np.minimum(np.maximum(qx, qy), 0) - rr
    return f


def _pt_seg(px, py, ax, ay, bx, by):
    dx, dy = bx - ax, by - ay; L2 = dx * dx + dy * dy
    t = 0.0 if L2 == 0 else max(0.0, min(1.0, ((px - ax) * dx + (py - ay) * dy) / L2))
    return math.hypot(px - ax - t * dx, py - ay - t * dy)


def drop_stubs(board, keep=()):
    """Take out the segments that lie in the copper of another track of their net, on the same layer: both ends inside
    that track, and shorter than it is wide (or than their own width). The router leaves one where two ways of a net
    meet half a cell apart, and where a way reaches the axis of a wider line by a last diagonal step. Such a segment
    joins nothing more, and KiCad reports it as a track with a dangling end.
    keep: UUIDs of the tracks that are not the router's (drawn by coordinates, a block placed as it is); they are
    never taken out. Returns how many were. To be called last: pcbnew cannot list the tracks of a board again once
    one has been removed."""
    groups = collections.defaultdict(list)                  # (net, layer) -> [track, x1, y1, x2, y2, width, length, kept]
    for t in board.GetTracks():
        if t.GetClass() == 'PCB_VIA': continue
        s, e = t.GetStart(), t.GetEnd()
        groups[(t.GetNetCode(), t.GetLayer())].append([t, s.x, s.y, e.x, e.y, t.GetWidth(), math.hypot(e.x - s.x, e.y - s.y), t.m_Uuid.AsString() in keep])
    gone = []
    for key in sorted(groups):
        g = groups[key]; hosts = set()
        for i, (t, sx, sy, ex, ey, w, lg, kept) in enumerate(g):
            if kept or i in hosts: continue                  # a track that holds a stub stays
            for j, (o, ax, ay, bx, by, ow, olg, _) in enumerate(g):
                if j == i or o is None or olg < ow or lg >= max(w, ow): continue
                if _pt_seg(sx, sy, ax, ay, bx, by) <= ow / 2 and _pt_seg(ex, ey, ax, ay, bx, by) <= ow / 2:
                    gone.append(t); g[i][0] = None; hosts.add(j); break
    for t in gone: board.Remove(t)
    return len(gone)


def coarse_map(open2d, targets, k=8):
    """Distance, in grid steps, from each block of k x k cells to the nearest target, through the blocks that have an
    open cell: what the islands and the parts leave of the straight line. open2d: bool (ny, nx). targets: [(j, i)].
    Returns (flat list, blocks per row)."""
    ny, nx = open2d.shape; cy, cx = -(-ny // k), -(-nx // k)
    pad = np.zeros((cy * k, cx * k), bool); pad[:ny, :nx] = open2d
    ok = pad.reshape(cy, k, cx, k).any(axis=(1, 3)).ravel().tolist()
    D = [INF] * (cy * cx); heap = []
    for j, i in targets:
        c = (j // k) * cx + (i // k)
        if D[c] > 0.0: D[c] = 0.0; heap.append((0.0, c))
    heapq.heapify(heap); so, sd = float(k), k * 1.41421356
    while heap:
        d, c = heapq.heappop(heap)
        if d > D[c]: continue
        j, i = divmod(c, cx)
        for dj, di, st in ((0, 1, so), (0, -1, so), (1, 0, so), (-1, 0, so), (1, 1, sd), (1, -1, sd), (-1, 1, sd), (-1, -1, sd)):
            j2, i2 = j + dj, i + di
            if 0 <= j2 < cy and 0 <= i2 < cx:
                c2 = j2 * cx + i2
                if ok[c2] and d + st < D[c2]: D[c2] = d + st; heapq.heappush(heap, (d + st, c2))
    return D, cx


def search(nx, ny, L, P, PV, C, VC, sources, tset, plane, tbox, turn=(0.0, 0.4, 2.5, 9.0), greed=1.25, coarse=None, k=8, hfine=None):
    """Cheapest way from any source cell to a target: a cell of tset, or any cell of the layer `plane`.
    P[l]: bytes, where a track centre may be on layer l (None: layer closed). PV: where a via centre may be.
    C[l]: price of a step into a cell. VC: price of a via at a cell. tbox: (i_lo, i_hi, j_lo, j_hi) of tset, or None.
    turn: price of a change of direction of 0, 45, 90 and 135 degrees (no U-turn)."""
    N = nx * ny
    TURN = (turn[0], turn[1], turn[2], turn[3], INF, turn[3], turn[2], turn[1])
    MOVES = [(nd, DIRS[nd][0], DIRS[nd][1], DIRS[nd][1] * nx + DIRS[nd][0], STEP[nd]) for nd in range(8)]
    OTHER = [[l2 for l2 in range(L) if l2 != l and P[l2] is not None] for l in range(L)]
    if tbox is None or plane is not None:
        h = lambda i, j: 0.0
    elif hfine is not None:                                 # the map of true distances to the target, already weighted
        h = lambda i, j: hfine[j * nx + i]
    elif coarse is not None:
        D, cx = coarse; slack = 1.5 * k
        def h(i, j):
            d = D[(j // k) * cx + (i // k)] - slack
            return greed * d if d > 0.0 else 0.0
    else:
        i_lo, i_hi, j_lo, j_hi = tbox
        def h(i, j):
            dx = i_lo - i if i < i_lo else i - i_hi if i > i_hi else 0
            dy = j_lo - j if j < j_lo else j - j_hi if j > j_hi else 0
            return greed * (dx + dy - 0.5857864 * (dx if dx < dy else dy))
    best = [INF] * (L * N); par = [-1] * (L * N); came = bytearray([8]) * (L * N)
    heap = []; push, pop = heapq.heappush, heapq.heappop
    for l, j, i in sources:
        c = l * N + j * nx + i; best[c] = 0.0; push(heap, (h(i, j), 0.0, c))
    goal = -1
    while heap:
        f, gc, c = pop(heap)
        if best[c] < gc: continue
        l = c // N
        if l == plane or c in tset: goal = c; break
        base = l * N; r = c - base; j = r // nx; i = r - j * nx; d = came[c]
        Pl, Cl = P[l], C[l]
        for nd, dx, dy, off, st in MOVES:
            r2 = r + off
            if not Pl[r2]: continue
            if d == 8: g2 = gc + st * Cl[r2]
            else:
                t = TURN[(nd - d) & 7]
                if t == INF: continue
                g2 = gc + st * Cl[r2] + t
            c2 = base + r2
            if g2 < best[c2]:
                best[c2] = g2; par[c2] = c; came[c2] = nd; push(heap, (g2 + h(i + dx, j + dy), g2, c2))
        if PV[r]:
            g2 = gc + VC[r]
            for l2 in OTHER[l]:
                if not P[l2][r]: continue
                c2 = l2 * N + r
                if g2 < best[c2]:
                    best[c2] = g2; par[c2] = c; came[c2] = 8; push(heap, (g2 + h(i, j), g2, c2))
    if goal < 0: return None
    path = []; c = goal
    while c >= 0:
        l = c // N; r = c - l * N; path.append((l, r // nx, r % nx)); c = par[c]
    return path[::-1]


class Router:
    def __init__(self, board, layers, window, origin, pitch=0.15, w=0.15, clearance=0.15, via_d=0.45, via_drill=0.2, hole_clr=0.25,
                 margin=0.03, via_pad_gap=0.15, via_pitch=0.0):
        """board: pcbnew.BOARD. layers: the copper layers, top to bottom. window: (x0, y0, x1, y1) in mm.
        origin: a point the grid passes through. via_pitch: least distance between two vias of the router, centre to
        centre, when more than the clearance asks (so that a plane keeps a web of copper between two vias)."""
        self.b = board; self.LAY = list(layers); self.L = len(self.LAY)
        self.g, self.w, self.cl, self.vd, self.vdr, self.hc, self.m, self.vpg = pitch, w, clearance, via_d, via_drill, hole_clr, margin, via_pad_gap
        x0, y0, x1, y1 = window
        i0 = math.floor((x0 - origin[0]) / pitch); j0 = math.floor((y0 - origin[1]) / pitch)
        self.ox, self.oy = origin[0] + i0 * pitch, origin[1] + j0 * pitch
        self.nx = int(math.ceil((x1 - self.ox) / pitch)) + 1; self.ny = int(math.ceil((y1 - self.oy) / pitch)) + 1
        self.X = self.ox + pitch * np.arange(self.nx); self.Y = self.oy + pitch * np.arange(self.ny)
        shape = (self.L, self.ny, self.nx)
        self.occ_t = np.full(shape, -1, np.int32)          # who a track centre would be too close to: -1 nobody, -2 several nets, else a net
        self.occ_v = np.full(shape, -1, np.int32)          # same for a via centre
        self.cost = np.ones(shape, np.float32)             # price of a step, per layer
        self.rt = clearance + w / 2 + margin; self.rv = clearance + via_d / 2 + margin
        self.r_tt = w + clearance - EPS                    # between two routes of the router, centre line to centre line
        self.r_tv = via_d / 2 + clearance + w / 2 - EPS
        self.r_vv = max(via_d + clearance, via_pitch) - EPS
        self.ids = {}; self.zone_t = {}; self.zone_v = {}; self.nets = {}; self.order = []; self.graph = {}
        self.out = []; self.ncommit = 0; self.verbose = False; self.rival = {}; self.live = {}; self._pads = None
        self.ring2 = int(((hole_clr + via_drill) / pitch) ** 2 - 1e-6)     # two vias of one net: their holes keep the hole clearance
        k = int(math.isqrt(self.ring2)) + 1
        self.ring = [(dj, di) for dj in range(-k, k + 1) for di in range(-k, k + 1) if 0 < dj * dj + di * di <= self.ring2]
        self.prof = collections.Counter()

    # ------------------------------------------------------------------ maps
    def nid(self, net):
        return self.ids.setdefault(net, len(self.ids))

    def cell(self, x, y):
        return int(round((y - self.oy) / self.g)), int(round((x - self.ox) / self.g))

    def xy(self, j, i):
        return float(self.X[i]), float(self.Y[j])

    def _win(self, box, r):
        xa, ya, xb, yb = box
        i0 = max(0, int(math.floor((xa - r - self.ox) / self.g))); i1 = min(self.nx, int(math.ceil((xb + r - self.ox) / self.g)) + 1)
        j0 = max(0, int(math.floor((ya - r - self.oy) / self.g))); j1 = min(self.ny, int(math.ceil((yb + r - self.oy) / self.g)) + 1)
        return (j0, j1, i0, i1) if i1 > i0 and j1 > j0 else None

    def _grid(self, win):
        j0, j1, i0, i1 = win
        return np.meshgrid(self.X[i0:i1], self.Y[j0:j1])

    def stamp(self, occ, layers, dist, box, reach, nid):
        """Every cell of `occ` within `reach` of the shape is taken by net `nid` (-1: closed to all)."""
        win = self._win(box, reach + self.g)
        if win is None: return
        j0, j1, i0, i1 = win; XX, YY = self._grid(win)
        mask = dist(XX, YY) <= reach
        for l in layers:
            a = occ[l, j0:j1, i0:i1]
            if nid < 0: a[mask] = -2
            else:
                clash = mask & (a != -1) & (a != nid); free = mask & (a == -1)
                a[clash] = -2; a[free] = nid

    def copper(self, layers, dist, box, nid, extra=0.0):
        """extra: what this piece of copper asks on top of the clearance of the board (a footprint with its own clearance)."""
        self.stamp(self.occ_t, layers, dist, box, self.rt + extra, nid); self.stamp(self.occ_v, layers, dist, box, self.rv + extra, nid)

    def hole(self, x, y, drill, nid):
        h = drill / 2; d = d_disc(x, y, h); box = (x - h, y - h, x + h, y + h); e = max(0.0, self.hc - self.cl); al = range(self.L)
        self.stamp(self.occ_t, al, d, box, self.rt + e, nid); self.stamp(self.occ_v, al, d, box, self.rv + e, nid)
        self.stamp(self.occ_v, al, d, box, self.hc + self.vdr / 2 + self.m, -1)                # hole to hole, own net included

    def add_pad(self, pad):
        F = pcbnew.F_Cu
        nid = self.nid(pad.GetNetname()) if pad.GetNetCode() > 0 else -1
        p = pad.GetPosition(); x, y = p.x / NM, p.y / NM
        sz = pad.GetSize(F); hx, hy = sz.x / NM / 2, sz.y / NM / 2; sh = pad.GetShape(F)
        drill = max(pad.GetDrillSize().x, pad.GetDrillSize().y) / NM
        layers = [k for k, Lid in enumerate(self.LAY) if pad.IsOnLayer(Lid)]
        if pad.GetAttribute() == pcbnew.PAD_ATTRIB_NPTH:
            self.hole(x, y, drill, -1); return
        off = pad.GetOffset(F)
        if sh == pcbnew.PAD_SHAPE_CIRCLE and off.x == 0 and off.y == 0: dist = d_disc(x, y, hx); r = hx
        elif sh in (pcbnew.PAD_SHAPE_RECTANGLE, pcbnew.PAD_SHAPE_OVAL, pcbnew.PAD_SHAPE_ROUNDRECT) and off.x == 0 and off.y == 0:
            rr = min(hx, hy) if sh == pcbnew.PAD_SHAPE_OVAL else pad.GetRoundRectCornerRadius(F) / NM if sh == pcbnew.PAD_SHAPE_ROUNDRECT else 0.0
            dist = d_rect(x, y, hx, hy, pad.GetOrientationDegrees(), rr); r = math.hypot(hx, hy)
        else:                                               # any other shape: its bounding box
            bb = pad.GetBoundingBox(); hx, hy = bb.GetWidth() / NM / 2, bb.GetHeight() / NM / 2
            x, y = bb.GetCenter().x / NM, bb.GetCenter().y / NM
            dist = d_rect(x, y, hx, hy, 0.0); r = math.hypot(hx, hy)
        box = (x - r, y - r, x + r, y + r)
        own = pad.GetOwnClearance(self.LAY[layers[0]]) / NM if layers else 0.0      # the pad's or its footprint's own clearance,
        if layers: self.copper(layers, dist, box, nid, max(0.0, own - self.cl))     # when it asks for more than the board
        if drill > 0: self.hole(p.x / NM, p.y / NM, drill, nid)
        elif layers: self.stamp(self.occ_v, range(self.L), dist, box, self.vd / 2 + self.vpg, -1)      # no via in a surface pad, nor against it

    def add_track(self, net, l, x1, y1, x2, y2, w):
        h = w / 2
        self.copper((l,), d_seg(x1, y1, x2, y2, h), (min(x1, x2) - h, min(y1, y2) - h, max(x1, x2) + h, max(y1, y2) + h), self.nid(net))

    def add_via(self, net, x, y, d, drill):
        h = d / 2; box = (x - h, y - h, x + h, y + h)
        self.copper(range(self.L), d_disc(x, y, h), box, self.nid(net))
        self.stamp(self.occ_v, range(self.L), d_disc(x, y, drill / 2), box, self.hc + self.vdr / 2 + self.m, -1)

    def pads(self):
        """The pads of the board in an order that does not depend on the file: KiCad saves the footprints sorted by
        identifiers drawn at random when they are placed, and the order in which the pieces of a net are met decides
        how it is routed."""
        if self._pads is None:
            key = lambda q: (q.GetNumber(), q.GetPosition().x, q.GetPosition().y)
            self._pads = [q for f in sorted(self.b.GetFootprints(), key=lambda f: f.GetReference()) for q in sorted(f.Pads(), key=key)]
        return self._pads

    def load_board(self):
        for pad in self.pads(): self.add_pad(pad)
        for t in self.b.GetTracks():
            if t.GetClass() == 'PCB_VIA':
                p = t.GetPosition(); self.add_via(t.GetNetname(), p.x / NM, p.y / NM, t.GetWidth(pcbnew.F_Cu) / NM, t.GetDrill() / NM)
            else:
                a, c = t.GetStart(), t.GetEnd()
                self.add_track(t.GetNetname(), self.LAY.index(t.GetLayer()), a.x / NM, a.y / NM, c.x / NM, c.y / NM, t.GetWidth() / NM)

    # ------------------------------------------------------------------ domains
    def rects(self, rects, shrink):
        """Cells inside one of the rectangles, each shrunk by `shrink`."""
        m = np.zeros((self.ny, self.nx), bool); X = self.X[None, :]; Y = self.Y[:, None]
        for xa, ya, xb, yb in rects: m |= (X >= xa + shrink) & (X <= xb - shrink) & (Y >= ya + shrink) & (Y <= yb - shrink)
        return m

    def field(self, dist):
        XX, YY = np.meshgrid(self.X, self.Y)
        return dist(XX, YY)

    def domain(self, name, track, via):
        """track: (L, ny, nx) bool, where a track centre of this domain may be. via: (ny, nx) bool."""
        self.zone_t[name] = track; self.zone_v[name] = via

    def distance_graph(self, dom, layers):
        """For the long nets of a domain: the graph of the cells a track of the domain could use on one of `layers`
        (anything the copper of the board does not close to every net). The distance through it from the pads of a net
        tells a search which way to go round the islands and the parts."""
        if csr_matrix is None: return
        ny, nx = self.ny, self.nx; M = np.zeros((ny, nx), bool)
        for l in layers: M |= self.zone_t[dom][l] & (self.occ_t[l] != -2)
        M[0, :] = M[-1, :] = False; M[:, 0] = M[:, -1] = False
        idx = np.arange(ny * nx).reshape(ny, nx); rows, cols, w = [], [], []
        for dj, di, st in ((0, 1, 1.0), (1, 0, 1.0), (1, 1, 1.41421356), (1, -1, 1.41421356)):
            js, jd = slice(0, ny - dj), slice(dj, ny)
            is_, id_ = (slice(0, nx - di), slice(di, nx)) if di >= 0 else (slice(-di, nx), slice(0, nx + di))
            ok = M[js, is_] & M[jd, id_]
            rows.append(idx[js, is_][ok]); cols.append(idx[jd, id_][ok]); w.append(np.full(int(ok.sum()), st, np.float32))
        self.graph[dom] = (csr_matrix((np.concatenate(w), (np.concatenate(rows), np.concatenate(cols))), shape=(ny * nx, ny * nx)), M)

    def _hmap(self, n, gi):
        """Distance, in grid steps, from every cell to piece gi of the net, through the graph of its domain."""
        hm = n['hmap'].get(gi)
        if hm is None:
            G, M = self.graph[n['dom']]; idx = set()
            for _, j, i in n['groups'][gi]:                 # a pad is often closed to the others: start from the open cells around it
                for dj in range(-3, 4):
                    for di in range(-3, 4):
                        jj, ii = j + dj, i + di
                        if 0 <= jj < self.ny and 0 <= ii < self.nx and M[jj, ii]: idx.add(jj * self.nx + ii)
            if idx: hm = dijkstra(G, directed=False, indices=sorted(idx), min_only=True).reshape(self.ny, self.nx).astype(np.float32)
            else: hm = np.zeros((self.ny, self.nx), np.float32)
            n['hmap'][gi] = hm
        return hm

    # ------------------------------------------------------------------ what is already joined on a net
    def cells_on(self, l, x1, y1, x2, y2, hw=0.0, tol=0.065):
        """Grid points a route may end on to join this segment: {(layer, j, i): the point to land on}. Where the end of
        a track of the router, at the grid point, is wholly inside the copper of the segment, that point is the grid
        point itself; elsewhere it is the nearest point of the axis, reached by a last short piece of track."""
        n = max(1, int(math.hypot(x2 - x1, y2 - y1) / 0.02)); best = {}
        for k in range(n + 1):
            x = x1 + (x2 - x1) * k / n; y = y1 + (y2 - y1) * k / n; j, i = self.cell(x, y)
            if not (0 <= i < self.nx and 0 <= j < self.ny): continue
            d = math.hypot(x - self.X[i], y - self.Y[j])
            if d <= tol and d < best.get((l, j, i), (INF,))[0]: best[(l, j, i)] = (d, (x, y))
        return {k: (self.xy(k[1], k[2]) if v[0] <= hw - self.w / 2 + 1e-6 else v[1]) for k, v in best.items()}

    def groups(self, net):
        """Pieces of `net` on the board, each as {(layer, j, i): (x, y) exact point to land on}."""
        F = pcbnew.F_Cu; items = []                                  # (kind, layers, geometry, cells)
        for pad in self.pads():
            if pad.GetNetname() != net: continue
            p = pad.GetPosition(); x, y = p.x / NM, p.y / NM; sz = pad.GetSize(F)
            ls = [k for k, Lid in enumerate(self.LAY) if pad.IsOnLayer(Lid)]
            items.append(('pad', ls, (x, y, max(sz.x, sz.y) / NM / 2, min(sz.x, sz.y) / NM / 2), {(l,) + self.cell(x, y): (x, y) for l in ls}))
        for t in self.b.GetTracks():
            if t.GetNetname() != net: continue
            if t.GetClass() == 'PCB_VIA':
                p = t.GetPosition(); x, y = p.x / NM, p.y / NM
                items.append(('via', list(range(self.L)), (x, y), {(l,) + self.cell(x, y): (x, y) for l in range(self.L)}))
            else:
                a, c = t.GetStart(), t.GetEnd(); l = self.LAY.index(t.GetLayer()); hw = t.GetWidth() / NM / 2
                sg = (a.x / NM, a.y / NM, c.x / NM, c.y / NM, hw)
                items.append(('seg', [l], sg, self.cells_on(l, *sg)))
        def pt_seg(px, py, s):
            x1, y1, x2, y2 = s[:4]; dx, dy = x2 - x1, y2 - y1; L2 = dx * dx + dy * dy
            t = 0 if L2 == 0 else max(0, min(1, ((px - x1) * dx + (py - y1) * dy) / L2))
            return math.hypot(px - x1 - t * dx, py - y1 - t * dy)
        def touch(A, Bi):                                             # joined: the end of one is inside the copper of the other
            ka, la, ga, _ = A; kb, lb, gb, _ = Bi
            if not set(la) & set(lb): return False
            if ka == 'seg' and kb == 'seg':
                return (min(pt_seg(ga[0], ga[1], gb), pt_seg(ga[2], ga[3], gb)) < max(0.02, gb[4])
                        or min(pt_seg(gb[0], gb[1], ga), pt_seg(gb[2], gb[3], ga)) < max(0.02, ga[4]))
            if ka == 'seg': ka, kb, ga, gb = kb, ka, gb, ga
            if kb == 'seg':                                           # pad or via against a segment
                r = ga[3] if ka == 'pad' else max(0.02, gb[4])
                return pt_seg(ga[0], ga[1], gb) < r
            return math.hypot(ga[0] - gb[0], ga[1] - gb[1]) < (ga[3] if ka == 'pad' else gb[3] if kb == 'pad' else 0.02)
        root = list(range(len(items)))
        def find(a):
            while root[a] != a: root[a] = root[root[a]]; a = root[a]
            return a
        for a in range(len(items)):
            for c in range(a + 1, len(items)):
                if find(a) != find(c) and touch(items[a], items[c]): root[find(a)] = find(c)
        out = {}
        for k, it in enumerate(items): out.setdefault(find(k), {}).update(it[3])
        return list(out.values())

    # ------------------------------------------------------------------ nets
    def add_net(self, net, dom, layers, plane=None, halo=4.0, box=None, key=None, groups=None):
        """A net to route. layers: indices of the layers its tracks may use. plane: index of the layer a zone will fill
        with this net (its pads are then joined to that plane). box: (x0, y0, x1, y1) the search starts in (default:
        around the pads, `halo` mm wider). groups: its pieces, when not all the copper of the net is to be joined."""
        gs = self.groups(net) if groups is None else groups
        cells = [c for g in gs for c in g]
        if plane is None and len(gs) < 2: return False
        xs = [self.X[i] for _, _, i in cells]; ys = [self.Y[j] for _, j, _ in cells]
        n = dict(net=net, dom=dom, layers=tuple(layers), plane=plane, groups=gs, halo=halo, cells=cells, full=False,
                 bbox=(min(xs), min(ys), max(xs), max(ys)), box=box, static={}, hmap={})
        n['wide'] = plane is None and (box is not None or (max(xs) - min(xs)) + (max(ys) - min(ys)) > 25.0)
        if plane is not None:                               # pieces that already sit on the plane: through-hole pins, vias
            n['on'] = [g for g in gs if any(c[0] == plane for c in g)]
            n['off'] = [g for g in gs if not any(c[0] == plane for c in g)]
            if not n['off']: return False
        n['key'] = key or net; self.nets[key or net] = n; self.order.append(key or net)
        return True

    def _static(self, n, win):
        """What the copper already on the board and the domain leave open to the net, in a window."""
        if win in n['static']: return n['static'][win]
        j0, j1, i0, i1 = win; nid = self.nid(n['net']); zt = self.zone_t[n['dom']]; zv = self.zone_v[n['dom']]
        P = []; anyopen = np.zeros((j1 - j0, i1 - i0), bool)
        for l in range(self.L):
            if l not in n['layers'] and l != n['plane']: P.append(None); continue
            o = self.occ_t[l, j0:j1, i0:i1]
            ok = ((o == -1) | (o == nid)) & zt[l, j0:j1, i0:i1]
            if l in n['layers']:
                for cl, j, i in n['cells']:                 # a landing point is on the net's own copper
                    if cl == l and j0 <= j < j1 and i0 <= i < i1: ok[j - j0, i - i0] = True
            ok[0, :] = ok[-1, :] = False; ok[:, 0] = ok[:, -1] = False        # closed border: no bounds to test
            if l in n['layers']: anyopen |= ok
            P.append(ok.tobytes())
        ov = self.occ_v[:, j0:j1, i0:i1]
        okv = ((ov == -1) | (ov == nid)).all(axis=0) & zv[j0:j1, i0:i1]
        n['static'] = {win: (P, okv.tobytes(), anyopen)}    # one window kept per net
        return n['static'][win]

    def _bbox(self, cells):
        xs = [self.X[i] for _, _, i in cells]; ys = [self.Y[j] for _, j, _ in cells]
        return min(xs), min(ys), max(xs), max(ys)

    def _window(self, n, cells, full):
        if full or n['full']: return (0, self.ny, 0, self.nx)
        if n['box'] is not None: return self._win(n['box'], 0.0)
        xs = [self.X[i] for _, _, i in cells]; ys = [self.Y[j] for _, j, _ in cells]
        return self._win((min(xs), min(ys), max(xs), max(ys)), n['halo'])

    def _find(self, n, win, sources, targets, plane, pres, via_cost, kw, hmap=None, own=()):
        """own: the vias the net already has, [(j, i)]: no other via of the net next to one of them."""
        j0, j1, i0, i1 = win; nxw, nyw = i1 - i0, j1 - j0; t0 = time.time()
        P, PV, anyopen = self._static(n, win)
        if own:
            PV = bytearray(PV)
            for j, i in own:
                for dj, di in self.ring:
                    jj, ii = j + dj - j0, i + di - i0
                    if 0 <= jj < nyw and 0 <= ii < nxw: PV[jj * nxw + ii] = 0
        # the PathFinder price: what a cell has cost in the past rounds multiplies what it costs to share it now, so that a
        # place two nets keep fighting for ends up dearer than making a third one move
        RT, RV = self._rivals(n, win)                       # dearer still: the ground of a net this one keeps clashing with
        C = [None if (P[l] is None or l == n['plane']) else
             (self.cost[l, j0:j1, i0:i1] * (1.0 + self.hist[l, j0:j1, i0:i1])
              * (1.0 + pres * (self.cnt_t[l, j0:j1, i0:i1] if RT is None else self.cnt_t[l, j0:j1, i0:i1] + RT[l]))).ravel().tolist() for l in range(self.L)]
        VC = via_cost + 3.0 * pres * (self.cnt_v[:, j0:j1, i0:i1] * (1.0 + self.hist[:, j0:j1, i0:i1])).sum(axis=0)
        VC = (VC if RV is None else VC + 3.0 * pres * RV).ravel().tolist()
        inw = lambda c: j0 < c[1] < j1 - 1 and i0 < c[2] < i1 - 1
        src = [(l, j - j0, i - i0) for (l, j, i) in sources if inw((l, j, i)) and l in n['layers']]
        tl = [c for c in targets if inw(c) and c[0] in n['layers']]
        if not src or (not tl and plane is None): return None
        N = nxw * nyw
        tset = {l * N + (j - j0) * nxw + (i - i0) for l, j, i in tl}
        tbox = (min(c[2] for c in tl) - i0, max(c[2] for c in tl) - i0, min(c[1] for c in tl) - j0, max(c[1] for c in tl) - j0) if tl else None
        coarse = hfine = None
        if hmap is not None:                                # 5 steps off: the map starts around the pads, not on them
            hl = hmap[j0:j1, i0:i1] - 5.0
            hfine = (np.where(np.isfinite(hl), np.maximum(hl, 0.0), 0.0) * kw.get('greed', 1.25)).ravel().tolist()
        elif plane is None and nxw * nyw > 20000:           # a wide window: the straight line is a poor guess of the way
            coarse = coarse_map(anyopen, [(j - j0, i - i0) for _, j, i in tl])
            D, cx = coarse
            if min(D[((j) // 8) * cx + (i // 8)] for _, j, i in src) == INF: self.prof['prep'] += time.time() - t0; return None
        t1 = time.time(); self.prof['prep'] += t1 - t0
        path = search(nxw, nyw, self.L, P, PV, C, VC, src, tset, plane, tbox, coarse=coarse, hfine=hfine, **kw)
        self.prof['search'] += time.time() - t1; self.prof['n'] += 1
        return None if path is None else [(l, j + j0, i + i0) for l, j, i in path]

    def _rivals(self, n, win):
        """What the routes of the nets this one keeps clashing with add to the price of a window: per layer for a
        track, and for a via; (None, None) when there is none. Two nets that cross in a place where neither can change
        layer would go on crossing a little further along; with this they end up going somewhere else."""
        j0, j1, i0, i1 = win; T = V = None
        for o, f in self.rival.get(n['key'], {}).items():
            q = self.live.get(o)
            if q is None or not q['items']: continue
            a0, a1, b0, b1 = q['win']; ja, jb, ia, ib = max(j0, a0), min(j1, a1), max(i0, b0), min(i1, b1)
            if ja >= jb or ia >= ib: continue
            if T is None: T = np.zeros((self.L, j1 - j0, i1 - i0), np.float32); V = np.zeros((j1 - j0, i1 - i0), np.float32)
            T[:, ja - j0:jb - j0, ia - i0:ib - i0] += f * q['mt'][:, ja - a0:jb - a0, ia - b0:ib - b0]
            V[ja - j0:jb - j0, ia - i0:ib - i0] += f * q['mv'][:, ja - a0:jb - a0, ia - b0:ib - b0].sum(axis=0)
        return T, V

    def _partners(self, k, r, bad, vb, routes):
        """The nets whose routes this one sits too close to (bad, vb: what clash() said of it)."""
        out = set(); j0, j1, i0, i1 = r['win']
        cells = [(l, j, i) for l, J, I in bad for j, i in zip(J.tolist(), I.tolist())]
        vias = list(zip(r['vid'][0][vb].tolist(), r['vid'][1][vb].tolist())) if vb.any() else []
        for o, q in routes.items():
            if o == k or not q['items']: continue
            a0, a1, b0, b1 = q['win']
            if a1 <= j0 or j1 <= a0 or b1 <= i0 or i1 <= b0: continue
            if (any(a0 <= j < a1 and b0 <= i < b1 and q['mt'][l, j - a0, i - b0] for l, j, i in cells)
                    or any(a0 <= j < a1 and b0 <= i < b1 and q['mv'][:, j - a0, i - b0].any() for j, i in vias)): out.add(o)
        return out

    def shape(self, path, p_start, p_end):
        """Path of cells -> [('v', x, y)] and [('t', layer index, x1, y1, x2, y2)]."""
        items = []; runs = [[path[0]]]
        for a, c in zip(path, path[1:]):
            if a[0] != c[0]: items.append(('v',) + self.xy(a[1], a[2])); runs.append([c])
            else: runs[-1].append(c)
        for k, run in enumerate(runs):
            pts = [self.xy(j, i) for _, j, i in run]
            if k == 0 and p_start is not None and math.hypot(pts[0][0] - p_start[0], pts[0][1] - p_start[1]) > 1e-4: pts.insert(0, p_start)
            if k == len(runs) - 1 and p_end is not None and math.hypot(pts[-1][0] - p_end[0], pts[-1][1] - p_end[1]) > 1e-4: pts.append(p_end)
            keep = [pts[0]]
            for q in pts[1:]:
                if len(keep) >= 2:
                    (ax, ay), (bx, by) = keep[-2], keep[-1]
                    if abs((bx - ax) * (q[1] - by) - (by - ay) * (q[0] - bx)) < 1e-9 and (bx - ax) * (q[0] - bx) + (by - ay) * (q[1] - by) > 0:
                        keep[-1] = q; continue
                keep.append(q)
            for (x1, y1), (x2, y2) in zip(keep, keep[1:]): items.append(('t', run[0][0], x1, y1, x2, y2))
        return items

    def _claim(self, items):
        """Where another net's track centre (mt) or via centre (mv) would be too close to these tracks and vias:
        the window they sit in, and the two masks over it."""
        xs = [v for it in items for v in ((it[1],) if it[0] == 'v' else (it[2], it[4]))]
        ys = [v for it in items for v in ((it[2],) if it[0] == 'v' else (it[3], it[5]))]
        win = self._win((min(xs), min(ys), max(xs), max(ys)), self.r_vv + self.g)
        j0, j1, i0, i1 = win
        mt = np.zeros((self.L, j1 - j0, i1 - i0), bool); mv = np.zeros((self.L, j1 - j0, i1 - i0), bool)
        for it in items:
            if it[0] == 'v':
                sub = self._win((it[1], it[2], it[1], it[2]), self.r_vv + self.g); a0, a1, b0, b1 = sub
                XX, YY = self._grid(sub); d = np.hypot(XX - it[1], YY - it[2])
                mt[:, a0 - j0:a1 - j0, b0 - i0:b1 - i0] |= d <= self.r_tv; mv[:, a0 - j0:a1 - j0, b0 - i0:b1 - i0] |= d <= self.r_vv
            else:
                _, l, x1, y1, x2, y2 = it
                sub = self._win((min(x1, x2), min(y1, y2), max(x1, x2), max(y1, y2)), self.r_tv + self.g); a0, a1, b0, b1 = sub
                XX, YY = self._grid(sub); d = d_seg(x1, y1, x2, y2, 0.0)(XX, YY)
                mt[l, a0 - j0:a1 - j0, b0 - i0:b1 - i0] |= d <= self.r_tt; mv[l, a0 - j0:a1 - j0, b0 - i0:b1 - i0] |= d <= self.r_tv
        return win, mt, mv

    def route_net(self, key, pres, via_cost=24.0, **kw):
        """All the pieces of one net joined (or each joined to its plane). The other nets' routes do not stop it:
        stepping on them has a price. Returns None when a piece cannot be reached at all."""
        n = self.nets[key]; items = []; cells = []; vias = []
        star = n['plane'] is not None or len(n['groups']) > 6       # many pieces: each one goes to the tree, in a window of its own
        if n['plane'] is not None:
            tree = {}; rest = [dict(g) for g in n['off']]
            for g in n['on']: tree.update(g)
        elif star:                                          # the tree starts as the largest piece (a supply line drawn by coordinates)
            gs = sorted(n['groups'], key=len, reverse=True); tree = dict(gs[0]); rest = [dict(g) for g in gs[1:]]
        else:
            tree = dict(n['groups'][0]); rest = [dict(g) for g in n['groups'][1:]]
        rid = list(range(1, len(n['groups'])))              # which piece each of `rest` is
        own = []                                            # the vias of this route so far
        guide = not star and n['wide'] and n['dom'] in self.graph
        while rest:
            path = None
            if star:                                        # from one piece to the tree (or to the plane)
                gi = 0; src, tgt = rest[0], tree
                for halo in (n['halo'], 3 * n['halo'], None):
                    win = (0, self.ny, 0, self.nx) if halo is None else self._win(self._bbox(src), halo)
                    path = self._find(n, win, src, tgt, n['plane'], pres, via_cost, kw, own=own)
                    if path is not None: break
            else:                                           # from the tree to the nearest piece
                targets = {}
                for gi, g in enumerate(rest):
                    for c, p in g.items(): targets.setdefault(c, (gi, p))
                src, tgt = tree, targets
                hm = np.minimum.reduce([self._hmap(n, g) for g in rid]) if guide else None
                for full in ((False, True) if not n['full'] else (True,)):
                    win = self._window(n, list(src) + list(tgt), full)
                    path = self._find(n, win, src, tgt, None, pres, via_cost, kw, hmap=hm, own=own)
                    if path is not None: break
                    if not full and win == (0, self.ny, 0, self.nx): break
                if path is not None and win == (0, self.ny, 0, self.nx) and n['box'] is None: n['full'] = True
            if path is None: return None
            if not star:
                gi = targets[path[-1]][0]; p_end = targets[path[-1]][1]; p_start = tree[path[0]]
            else:
                p_start = rest[0][path[0]]; p_end = tree.get(path[-1])
            items += self.shape(path, p_start, p_end)
            cells += [c for c in path if c[0] != n['plane']]; vias += [a for a, c in zip(path, path[1:]) if a[0] != c[0]]
            own += [(a[1], a[2]) for a, c in zip(path, path[1:]) if a[0] != c[0]]
            for l, j, i in path:
                if l != n['plane']: tree.setdefault((l, j, i), self.xy(j, i))
            for a, c in zip(path, path[1:]):                # a via is on every layer the net may use
                if a[0] != c[0]:
                    for l in n['layers']: tree.setdefault((l, a[1], a[2]), self.xy(a[1], a[2]))
            tree.update(rest.pop(gi))
            if not star: rid.pop(gi)
        if not items: return dict(items=[], win=(0, 1, 0, 1), mt=np.zeros((self.L, 1, 1), bool), mv=np.zeros((self.L, 1, 1), bool), idx=[], vid=None)
        t0 = time.time(); win, mt, mv = self._claim(items); self.prof['claim'] += time.time() - t0
        idx = [(np.array([j for l, j, i in cells if l == k], int), np.array([i for l, j, i in cells if l == k], int)) for k in range(self.L)]
        vid = (np.array([j for _, j, i in vias], int), np.array([i for _, j, i in vias], int))
        return dict(items=items, win=win, mt=mt, mv=mv, idx=idx, vid=vid)

    def _add(self, r, sign):
        j0, j1, i0, i1 = r['win']
        if sign > 0: self.cnt_t[:, j0:j1, i0:i1] += r['mt']; self.cnt_v[:, j0:j1, i0:i1] += r['mv']
        else: self.cnt_t[:, j0:j1, i0:i1] -= r['mt']; self.cnt_v[:, j0:j1, i0:i1] -= r['mv']

    def clash(self, r):
        """Cells of this route that sit too close to another net's route."""
        if not r['items']: return [], np.zeros(0, bool)
        j0, j1, i0, i1 = r['win']; bad = []
        for l in range(self.L):
            J, I = r['idx'][l]
            if not len(J): continue
            m = (self.cnt_t[l, J, I] - r['mt'][l, J - j0, I - i0]) > 0
            if m.any(): bad.append((l, J[m], I[m]))
        J, I = r['vid']
        vb = ((self.cnt_v[:, J, I] - r['mv'][:, J - j0, I - i0]) > 0).any(axis=0) if len(J) else np.zeros(0, bool)
        return bad, vb

    def own_vias(self, r):
        """True when no two vias of this route are closer than the hole clearance allows."""
        if not r['items']: return True
        v = sorted(set(zip(r['vid'][0].tolist(), r['vid'][1].tolist())))
        return not any(0 < (a[0] - c[0]) ** 2 + (a[1] - c[1]) ** 2 <= self.ring2 for k, a in enumerate(v) for c in v[k + 1:])

    def negotiate(self, iters=80, pres0=0.5, grow=1.3, pres_max=60.0, hist_inc=0.4, every=5, log=print,
                  rival_inc=0.0, state_in=None, state_out=None, redo_all=False, **kw):
        """Every net routed over and over, the price of the cells that several nets want going up at each round, until
        no route sits within clearance of another. Returns the nets that could not be finished.
        rival_inc: once the price is at its top, what a round in which two nets clash adds to the price each of them
        pays for the ground of the other (see _rivals).
        state_out: file the routes are saved to (pickle). state_in: start from such a file instead of an empty board;
        redo_all: every net is then routed again once (the copper of the board has changed since)."""
        nets = list(self.order)
        shape = (self.L, self.ny, self.nx)
        self.cnt_t = np.zeros(shape, np.int16); self.cnt_v = np.zeros(shape, np.int16); self.hist = np.zeros(shape, np.float32)
        routes = {}; pres = pres0; again = list(nets); blocked = []; fights = []
        self.live = routes; self.rival = {}
        if state_in:
            with open(state_in, 'rb') as f: st = pickle.load(f)
            assert st['grid'] == (self.ox, self.oy, self.g, self.nx, self.ny, self.L), 'state of another grid'
            routes.update((k, r) for k, r in st['routes'].items() if k in self.nets); self.hist = st['hist']; pres = max(pres0, st['pres'])
            self.rival = st.get('rival', {})
            for r in routes.values(): self._add(r, +1)
            redo = set()
            for k, r in routes.items():
                bad, vb = self.clash(r)
                if bad or vb.any() or not self.own_vias(r): redo.add(k)
            again = list(nets) if redo_all else [k for k in nets if k not in routes or k in redo]
            log('resumed from %s: %d routes, price %.1f, %d nets to route again' % (state_in, len(routes), pres, len(again)))

        def save():
            if state_out:
                with open(state_out, 'wb') as f:
                    pickle.dump(dict(grid=(self.ox, self.oy, self.g, self.nx, self.ny, self.L), routes=routes, hist=self.hist, pres=pres,
                                     rival=self.rival), f, protocol=4)

        for it in range(iters):
            t0 = time.time(); blocked = []; tnet = {}
            for k in again:                                             # first round: everyone; then only the nets in a clash
                if k in routes: self._add(routes.pop(k), -1)
                tn = time.time(); r = self.route_net(k, pres, **kw); tnet[k] = time.time() - tn
                if r is None: blocked.append(k)
                else: routes[k] = r; self._add(r, +1)
            fights = []; where = []; pairs = set()
            for k, r in routes.items():
                bad, vb = self.clash(r)
                cnt = sum(len(b[1]) for b in bad) + int(vb.sum())
                if cnt:
                    fights.append(k)
                    if rival_inc > 0 and pres >= pres_max: pairs |= {tuple(sorted((k, o))) for o in self._partners(k, r, bad, vb, routes)}
                    if self.verbose:
                        pts = [(l, float(self.X[i]), float(self.Y[j])) for l, J, I in bad for j, i in zip(J, I)]
                        pts += [(self.L, float(self.X[i]), float(self.Y[j])) for j, i in zip(r['vid'][0][vb], r['vid'][1][vb])] if vb.any() else []
                        where.append('%s %d cells x %.1f..%.1f y %.1f..%.1f %s' % (k, len(pts), min(p[1] for p in pts), max(p[1] for p in pts),
                                     min(p[2] for p in pts), max(p[2] for p in pts), ''.join(sorted(set('0123v'[p[0]] for p in pts)))))
                    for l, J, I in bad: self.hist[l, J, I] += hist_inc
                    if vb.any(): self.hist[:, r['vid'][0][vb], r['vid'][1][vb]] += hist_inc
            for a, c in sorted(pairs):                                  # sorted: the same sums in the same order at every run
                self.rival.setdefault(a, {})[c] = self.rival.setdefault(c, {})[a] = self.rival.get(a, {}).get(c, 0.0) + rival_inc
            log('round %d: price %.1f, %d routed, %d nets in a clash, %d blocked, %.0f s (%d searches %.0f s, their setup %.0f s, claims %.0f s)'
                % (it + 1, pres, len(again), len(fights), len(blocked), time.time() - t0, self.prof['n'], self.prof['search'], self.prof['prep'], self.prof['claim']))
            self.prof.clear()
            if self.verbose: log('   slowest: ' + ' '.join('%s %.1f' % (k, v) for k, v in sorted(tnet.items(), key=lambda kv: -kv[1])[:14]))
            if self.verbose and (fights or blocked): log('   clash: ' + ' | '.join(where[:40]) + ' || blocked: ' + ' '.join(blocked))
            if not fights and not blocked: break
            redo = set(fights) | set(blocked)
            if (it + 1) % every == 0:                                   # every few rounds all of them go again, so that the others make room
                save(); k0 = (it + 1) // every % len(nets); again = nets[k0:] + nets[:k0]
            else: again = [k for k in nets if k in redo]
            pres = min(pres * grow, pres_max)
        save()
        twins = [k for k, r in routes.items() if not self.own_vias(r)]
        if twins: log('two vias of one net too close to each other: ' + ' '.join(twins))
        self.routes = routes
        self.out = [(self.nets[k]['net'],) + it for k, r in routes.items() for it in r['items']]; self.ncommit = 0
        return blocked, fights

    def commit(self, track, via):
        """What was routed goes onto the board: track(net, layer index, x1, y1, x2, y2) and via(net, x, y) draw it."""
        nt = nv = 0; seen = set()                           # two ways of a net out of one pad start with the same piece: drawn once
        for it in self.out[self.ncommit:]:
            if it[1] == 'v':
                k = (it[0], round(it[2], 4), round(it[3], 4))
                if k in seen: continue
                seen.add(k); via(it[0], it[2], it[3]); nv += 1
            else:
                k = (it[0], it[2]) + tuple(sorted(((round(it[3], 4), round(it[4], 4)), (round(it[5], 4), round(it[6], 4)))))
                if k in seen: continue
                seen.add(k); track(it[0], it[2], it[3], it[4], it[5], it[6]); nt += 1
        self.ncommit = len(self.out)
        return nt, nv
