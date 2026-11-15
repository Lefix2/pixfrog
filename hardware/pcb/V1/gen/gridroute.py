# A small two-layer maze router for the V1 board scripts (KiCad 10 python, numpy, PIL).
# It finishes a board whose critical copper is already drawn by coordinates: every net that is still in several pieces
# is joined, on a 0.127 mm grid, with 45 degree tracks and vias. The nets negotiate (the PathFinder scheme): each one
# is routed again and again by the cheapest way, where passing too close to another net's route is allowed but has a
# price, and that price goes up round after round until no two routes are within clearance. Same result at every run.
#
# Clearance to the copper that is already on the board is kept by construction. Each piece of it is drawn into two
# maps per layer, grown by what a track centre (clearance + half a track) and a via centre (clearance + half a via)
# must keep away from it. A cell is open to a net when nothing but that net's own copper reaches it. The 0.03 mm margin
# covers the points of a segment that lie between two cell centres.
import math, heapq, time
import numpy as np
from PIL import Image, ImageDraw
import pcbnew

NM = 1e6
F, Bk = pcbnew.F_Cu, pcbnew.B_Cu
LAYER = (F, Bk)
DIRS = ((1, 0), (1, 1), (0, 1), (-1, 1), (-1, 0), (-1, -1), (0, -1), (1, -1))
STEP = (1.0, 1.41421356) * 4
INF = float('inf')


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


class GridRouter:
    def __init__(self, B, window, origin, pitch=0.127, w=0.25, clearance=0.2, via_d=0.6, via_drill=0.3, hole_clr=0.25, margin=0.03):
        """B: boardlib.Board. window: (x0, y0, x1, y1) in mm. origin: a point the grid passes through (a pin of the
        densest connector, so that its pins and the gaps between them fall on grid lines)."""
        self.B, self.b = B, B.b
        self.g, self.w, self.cl, self.vd, self.vdr, self.hc, self.m = pitch, w, clearance, via_d, via_drill, hole_clr, margin
        x0, y0, x1, y1 = window
        i0 = math.floor((x0 - origin[0]) / pitch); j0 = math.floor((y0 - origin[1]) / pitch)
        self.ox, self.oy = origin[0] + i0 * pitch, origin[1] + j0 * pitch
        self.nx = int(math.ceil((x1 - self.ox) / pitch)) + 1; self.ny = int(math.ceil((y1 - self.oy) / pitch)) + 1
        self.X = self.ox + pitch * np.arange(self.nx); self.Y = self.oy + pitch * np.arange(self.ny)
        self.occ_t = [np.full((self.ny, self.nx), -1, np.int32) for _ in LAYER]      # track centres
        self.occ_v = [np.full((self.ny, self.nx), -1, np.int32) for _ in LAYER]      # via centres
        self.cost = [np.ones((self.ny, self.nx), np.float32) for _ in LAYER]         # price of a step, per layer
        self.rt = clearance + w / 2 + margin; self.rv = clearance + via_d / 2 + margin
        self.ids = {}; self.verbose = False; self.ncommit = 0
        self.out = []                                                               # ('t', net, layer, x1, y1, x2, y2) / ('v', net, x, y)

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
        return (slice(j0, j1), slice(i0, i1)) if i1 > i0 and j1 > j0 else None

    @staticmethod
    def _put(a, mask, nid):
        if nid < 0: a[mask] = -2
        else:
            clash = mask & (a != -1) & (a != nid); free = mask & (a == -1)
            a[clash] = -2; a[free] = nid

    def stamp(self, occ, layers, dist, box, reach, nid):
        """Every cell of `occ` (occ_t or occ_v) within `reach` of the shape is taken by net `nid` (-1: closed to all)."""
        sl = self._win(box, reach + self.g)
        if sl is None: return
        XX, YY = np.meshgrid(self.X[sl[1]], self.Y[sl[0]])
        mask = dist(XX, YY) <= reach
        for l in layers: self._put(occ[l][sl], mask, nid)

    def copper(self, layers, dist, box, nid):
        self.stamp(self.occ_t, layers, dist, box, self.rt, nid); self.stamp(self.occ_v, layers, dist, box, self.rv, nid)

    def hole(self, x, y, drill, nid):
        h = drill / 2; d = d_disc(x, y, h); box = (x - h, y - h, x + h, y + h); e = self.hc - self.cl
        self.stamp(self.occ_t, (0, 1), d, box, self.rt + e, nid); self.stamp(self.occ_v, (0, 1), d, box, self.rv + e, nid)
        self.stamp(self.occ_v, (0, 1), d, box, self.hc + self.vdr / 2 + self.m, -1)        # hole to hole, own net included

    def add_pad(self, pad):
        nid = self.nid(pad.GetNetname()) if pad.GetNetCode() > 0 else -1
        p = pad.GetPosition(); x, y = p.x / NM, p.y / NM
        assert pad.GetOffset(F).x == 0 and pad.GetOffset(F).y == 0, 'pad with an offset shape'
        sz = pad.GetSize(F); hx, hy = sz.x / NM / 2, sz.y / NM / 2; sh = pad.GetShape(F)
        drill = max(pad.GetDrillSize().x, pad.GetDrillSize().y) / NM
        layers = [k for k, L in enumerate(LAYER) if pad.IsOnLayer(L)]
        if pad.GetAttribute() == pcbnew.PAD_ATTRIB_NPTH:
            self.hole(x, y, drill, -1); return
        if sh == pcbnew.PAD_SHAPE_CIRCLE: dist = d_disc(x, y, hx)
        else:
            rr = min(hx, hy) if sh == pcbnew.PAD_SHAPE_OVAL else pad.GetRoundRectCornerRadius(F) / NM if sh == pcbnew.PAD_SHAPE_ROUNDRECT else 0.0
            dist = d_rect(x, y, hx, hy, pad.GetOrientationDegrees(), rr)
        r = math.hypot(hx, hy); box = (x - r, y - r, x + r, y + r)
        if layers: self.copper(layers, dist, box, nid)
        if drill > 0: self.hole(x, y, drill, nid)
        elif layers: self.stamp(self.occ_v, (0, 1), dist, box, self.vd / 2 + 0.05, -1)       # no via in a surface pad

    def add_track(self, net, layer, x1, y1, x2, y2, w):
        l = LAYER.index(layer)
        h = w / 2                                                      # the box is the copper, not its centre line
        self.copper((l,), d_seg(x1, y1, x2, y2, h), (min(x1, x2) - h, min(y1, y2) - h, max(x1, x2) + h, max(y1, y2) + h), self.nid(net))

    def add_via(self, net, x, y, d, drill):
        h = d / 2; box = (x - h, y - h, x + h, y + h)
        self.copper((0, 1), d_disc(x, y, h), box, self.nid(net))
        self.stamp(self.occ_v, (0, 1), d_disc(x, y, drill / 2), box, self.hc + self.vdr / 2 + self.m, -1)

    def load_board(self):
        for fp in self.b.GetFootprints():
            for pad in fp.Pads(): self.add_pad(pad)
        for t in self.b.GetTracks():
            if t.GetClass() == 'PCB_VIA':
                p = t.GetPosition(); self.add_via(t.GetNetname(), p.x / NM, p.y / NM, t.GetWidth(F) / NM, t.GetDrill() / NM)
            else:
                a, c = t.GetStart(), t.GetEnd()
                self.add_track(t.GetNetname(), t.GetLayer(), a.x / NM, a.y / NM, c.x / NM, c.y / NM, t.GetWidth() / NM)

    def poly_mask(self, pts):
        img = Image.new('L', (self.nx, self.ny), 0)
        ImageDraw.Draw(img).polygon([((x - self.ox) / self.g, (y - self.oy) / self.g) for x, y in pts], fill=1)
        return np.array(img, dtype=bool)

    def keep_inside(self, pts_track, pts_via):
        """Board outline, given twice: where a track centre may be, where a via centre may be."""
        mt, mv = ~self.poly_mask(pts_track), ~self.poly_mask(pts_via)
        for l in (0, 1): self.occ_t[l][mt] = -2; self.occ_v[l][mv] = -2

    def close(self, pts, layer, vias=True):
        """No new track on `layer` inside the polygon (and no via: one would be of no use without a track)."""
        m = self.poly_mask(pts); l = LAYER.index(layer)
        self.occ_t[l][m] = -2
        if vias: self.occ_v[l][m] = -2

    def block_disc(self, x, y, r):
        """No copper at all within r of (x, y), on both layers (under a screw head)."""
        d = d_disc(x, y, r); box = (x - r, y - r, x + r, y + r)
        self.stamp(self.occ_t, (0, 1), d, box, self.w / 2 + self.m, -1); self.stamp(self.occ_v, (0, 1), d, box, self.vd / 2 + self.m, -1)

    def price(self, pts, layer, factor):
        self.cost[LAYER.index(layer)][self.poly_mask(pts)] *= factor

    # ------------------------------------------------------------------ what is already joined on a net
    def groups(self, net):
        """Pieces of `net` on the board, each as {(layer, j, i): (x, y) exact point to land on}."""
        items = []                                                    # (kind, layers, geometry, cells)
        for fp in self.b.GetFootprints():
            for pad in fp.Pads():
                if pad.GetNetname() != net: continue
                p = pad.GetPosition(); x, y = p.x / NM, p.y / NM; sz = pad.GetSize(F)
                ls = [k for k, L in enumerate(LAYER) if pad.IsOnLayer(L)]
                items.append(('pad', ls, (x, y, max(sz.x, sz.y) / NM / 2, min(sz.x, sz.y) / NM / 2), {(l,) + self.cell(x, y): (x, y) for l in ls}))
        for t in self.b.GetTracks():
            if t.GetNetname() != net: continue
            if t.GetClass() == 'PCB_VIA':
                p = t.GetPosition(); x, y = p.x / NM, p.y / NM
                items.append(('via', [0, 1], (x, y), {(l,) + self.cell(x, y): (x, y) for l in (0, 1)}))
            else:
                a, c = t.GetStart(), t.GetEnd(); l = LAYER.index(t.GetLayer())
                seg = (a.x / NM, a.y / NM, c.x / NM, c.y / NM)
                items.append(('seg', [l], seg, self.cells_on(l, *seg)))
        def pt_seg(px, py, s):
            x1, y1, x2, y2 = s; dx, dy = x2 - x1, y2 - y1; L2 = dx * dx + dy * dy
            t = 0 if L2 == 0 else max(0, min(1, ((px - x1) * dx + (py - y1) * dy) / L2))
            return math.hypot(px - x1 - t * dx, py - y1 - t * dy)
        def touch(A, Bi):
            ka, la, ga, _ = A; kb, lb, gb, _ = Bi
            if not set(la) & set(lb): return False
            if ka == 'seg' and kb == 'seg':
                return min(pt_seg(ga[0], ga[1], gb), pt_seg(ga[2], ga[3], gb), pt_seg(gb[0], gb[1], ga), pt_seg(gb[2], gb[3], ga)) < 0.02
            if ka == 'seg': ka, kb, ga, gb = kb, ka, gb, ga
            if kb == 'seg':                                           # pad or via against a segment
                r = ga[3] if ka == 'pad' else 0.02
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

    def cells_on(self, l, x1, y1, x2, y2, tol=0.065):
        n = max(1, int(math.hypot(x2 - x1, y2 - y1) / 0.02)); best = {}
        for k in range(n + 1):
            x = x1 + (x2 - x1) * k / n; y = y1 + (y2 - y1) * k / n; j, i = self.cell(x, y)
            if not (0 <= i < self.nx and 0 <= j < self.ny): continue
            d = math.hypot(x - self.X[i], y - self.Y[j])
            if d <= tol and d < best.get((l, j, i), (INF,))[0]: best[(l, j, i)] = (d, (x, y))
        return {k: v[1] for k, v in best.items()}

    # ------------------------------------------------------------------ search
    def _static(self, net, cells):
        """What the copper already on the board leaves open to `net`: track cells per layer, via cells."""
        nid = self.nid(net)
        okt = [(o == -1) | (o == nid) for o in self.occ_t]
        okv = ((self.occ_v[0] == -1) | (self.occ_v[0] == nid)) & ((self.occ_v[1] == -1) | (self.occ_v[1] == nid)) & okt[0] & okt[1]
        for l, j, i in cells: okt[l][j, i] = True                                  # a landing point is on the net's own copper
        for a in okt: a[0, :] = a[-1, :] = False; a[:, 0] = a[:, -1] = False        # closed border: no bounds to test
        return okt[0].tobytes(), okt[1].tobytes(), okv.tobytes()

    def search(self, static, C, VC, sources, targets, turn=(0.0, 0.4, 2.5, 9.0), greed=1.25):
        """Cheapest way from any source cell to any target cell. C: price of a step into a cell, per layer; VC: price of
        a via at a cell. turn: price of a change of direction of 0, 45, 90 and 135 degrees (no U-turn). The direction
        kept for a cell is the one of its cheapest arrival."""
        nx, ny = self.nx, self.ny; N = nx * ny
        P = static[:2]; PV = static[2]
        tset = {l * N + j * nx + i for l, j, i in targets}
        ti = [i for _, _, i in targets]; tj = [j for _, j, _ in targets]
        i_lo, i_hi, j_lo, j_hi = min(ti), max(ti), min(tj), max(tj)
        def h(i, j):
            dx = i_lo - i if i < i_lo else i - i_hi if i > i_hi else 0
            dy = j_lo - j if j < j_lo else j - j_hi if j > j_hi else 0
            return greed * (dx + dy - 0.5857864 * (dx if dx < dy else dy))
        TURN = (turn[0], turn[1], turn[2], turn[3], INF, turn[3], turn[2], turn[1])
        MOVES = [(nd, DIRS[nd][0], DIRS[nd][1], DIRS[nd][1] * nx + DIRS[nd][0], STEP[nd]) for nd in range(8)]
        best = [INF] * (2 * N); par = [-1] * (2 * N); came = bytearray([8]) * (2 * N)
        heap = []; push, pop = heapq.heappush, heapq.heappop
        for l, j, i in sources:
            c = l * N + j * nx + i; best[c] = 0.0; push(heap, (h(i, j), 0.0, c))
        goal = -1
        while heap:
            f, gc, c = pop(heap)
            if best[c] < gc: continue
            if c in tset: goal = c; break
            l = 1 if c >= N else 0; base = l * N; r = c - base; j = r // nx; i = r - j * nx; d = came[c]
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
                c2 = (N - base) + r; g2 = gc + VC[r]
                if g2 < best[c2]:
                    best[c2] = g2; par[c2] = c; came[c2] = 8; push(heap, (g2 + h(i, j), g2, c2))
        if goal < 0: return None
        path = []; c = goal
        while c >= 0:
            l = 1 if c >= N else 0; r = c - l * N; path.append((l, r // nx, r % nx)); c = par[c]
        return path[::-1]

    def shape(self, path, p_start, p_end):
        """Path of cells -> [('v', x, y)] and [('t', layer index, x1, y1, x2, y2)]."""
        items = []; runs = [[path[0]]]
        for a, c in zip(path, path[1:]):
            if a[0] != c[0]: items.append(('v',) + self.xy(a[1], a[2])); runs.append([c])
            else: runs[-1].append(c)
        for n, run in enumerate(runs):
            pts = [self.xy(j, i) for _, j, i in run]
            if n == 0 and math.hypot(pts[0][0] - p_start[0], pts[0][1] - p_start[1]) > 1e-4: pts.insert(0, p_start)
            if n == len(runs) - 1 and math.hypot(pts[-1][0] - p_end[0], pts[-1][1] - p_end[1]) > 1e-4: pts.append(p_end)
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
        """Where another net's track centre (mt) or via centre (mv) would be too close to these tracks and vias."""
        mt = [np.zeros((self.ny, self.nx), bool) for _ in LAYER]; mv = [np.zeros((self.ny, self.nx), bool) for _ in LAYER]
        def put(ms, layers, dist, box, reach):
            sl = self._win(box, reach + self.g)
            if sl is None: return
            XX, YY = np.meshgrid(self.X[sl[1]], self.Y[sl[0]]); m = dist(XX, YY) <= reach
            for l in layers: ms[l][sl] |= m
        for it in items:
            if it[0] == 'v':
                h = self.vd / 2; d = d_disc(it[1], it[2], h); box = (it[1] - h, it[2] - h, it[1] + h, it[2] + h)
                put(mt, (0, 1), d, box, self.rt); put(mv, (0, 1), d, box, self.rv)
            else:
                _, l, x1, y1, x2, y2 = it
                h = self.w / 2; d = d_seg(x1, y1, x2, y2, h); box = (min(x1, x2) - h, min(y1, y2) - h, max(x1, x2) + h, max(y1, y2) + h)
                put(mt, (l,), d, box, self.rt); put(mv, (l,), d, box, self.rv)
        return mt, mv

    def route_net(self, net, groups, static, pres, via_cost=24.0, **kw):
        """All the pieces of one net joined. The other nets' tracks do not stop it: stepping on them has a price."""
        C = [(self.cost[l] * (1.0 + self.hist[l]) + pres * self.cnt_t[l]).ravel().tolist() for l in (0, 1)]
        VC = (via_cost + 3.0 * pres * (self.cnt_v[0] + self.cnt_v[1])).ravel().tolist()
        tree = dict(groups[0]); rest = [dict(g) for g in groups[1:]]; items = []; cells = []; vias = []
        while rest:
            targets = {}
            for gi, g in enumerate(rest):
                for c, p in g.items(): targets.setdefault(c, (gi, p))
            path = self.search(static, C, VC, tree, targets, **kw)
            if path is None: return None
            items += self.shape(path, tree[path[0]], targets[path[-1]][1])
            cells += path; vias += [a for a, c in zip(path, path[1:]) if a[0] != c[0]]
            for l, j, i in path: tree.setdefault((l, j, i), self.xy(j, i))
            tree.update(rest.pop(targets[path[-1]][0]))
        mt, mv = self._claim(items)
        idx = [(np.array([j for l, j, i in cells if l == k], int), np.array([i for l, j, i in cells if l == k], int)) for k in (0, 1)]
        vid = (np.array([j for _, j, i in vias], int), np.array([i for _, j, i in vias], int))
        return dict(items=items, mt=mt, mv=mv, idx=idx, vid=vid)

    def _add(self, r, sign):
        for l in (0, 1): self.cnt_t[l] += sign * r['mt'][l]; self.cnt_v[l] += sign * r['mv'][l]

    def clash(self, r):
        """Cells of this route that sit too close to another net's route (the route is taken off the maps meanwhile)."""
        self._add(r, -1)
        bad = [(l, r['idx'][l][0][m], r['idx'][l][1][m]) for l in (0, 1) for m in [self.cnt_t[l][r['idx'][l]] > 0]]
        vb = (self.cnt_v[0][r['vid']] + self.cnt_v[1][r['vid']]) > 0 if len(r['vid'][0]) else np.zeros(0, bool)
        self._add(r, +1)
        return bad, vb

    def negotiate(self, nets, iters=80, pres0=0.5, grow=1.3, pres_max=60.0, hist_inc=0.4, every=4, links=(), resume=False, **kw):
        """Every net routed over and over, the price of the cells that several nets want going up at each round, until
        no route sits within clearance of another. Returns the nets that could not be finished.
        links: (name, net, [pads to join: lists of (x, y)]) - a piece of a net whose other copper is left alone (a ground
        pin that needs its own way out, whatever the pours do): it negotiates its place like a net.
        resume: go on from the routes of the last call, with the new links; only what they disturb is routed again."""
        if resume:
            st = self._st; groups, real, static, routes, nets, pres = st['groups'], st['real'], st['static'], st['routes'], st['nets'], st['pres']
            again = []; every = 10 ** 9
        else:
            groups = {n: self.groups(n) for n in nets}
            nets = [n for n in nets if len(groups[n]) > 1]
            real = {n: n for n in nets}
            static = {n: self._static(n, [c for g in groups[n] for c in g]) for n in nets}
            self.cnt_t = [np.zeros((self.ny, self.nx), np.int16) for _ in LAYER]; self.cnt_v = [np.zeros((self.ny, self.nx), np.int16) for _ in LAYER]
            self.hist = [np.zeros((self.ny, self.nx), np.float32) for _ in LAYER]
            routes = {}; pres = pres0; again = list(nets)
        for name, net, pads in links:
            groups[name] = [{(l,) + self.cell(x, y): (x, y) for x, y in g for l in (0, 1)} for g in pads]
            real[name] = net; nets = [name] + nets; again = [name] + again
            static[name] = self._static(net, [c for g in groups[name] for c in g])
        blocked = []
        for it in range(iters):
            t0 = time.time(); blocked = []
            for n in again:                                             # first round: everyone; then only the nets in a clash
                if n in routes: self._add(routes.pop(n), -1)
                r = self.route_net(n, groups[n], static[n], pres, **kw)
                if r is None: blocked.append(n)
                else: routes[n] = r; self._add(r, +1)
            fights = []; where = []
            for n, r in routes.items():
                bad, vb = self.clash(r)
                k = sum(len(b[1]) for b in bad) + int(vb.sum())
                if k:
                    fights.append(n)
                    if self.verbose:
                        pts = [(l, float(self.X[i]), float(self.Y[j])) for l, J, I in bad for j, i in zip(J, I)]
                        pts += [(2, float(self.X[i]), float(self.Y[j])) for j, i in zip(r['vid'][0][vb], r['vid'][1][vb])] if vb.any() else []
                        where.append('%s %d cells x %.1f..%.1f y %.1f..%.1f %s' % (n, len(pts), min(p[1] for p in pts), max(p[1] for p in pts),
                                     min(p[2] for p in pts), max(p[2] for p in pts), ''.join(sorted(set('FBv'[p[0]] for p in pts)))))
                    for l, J, I in bad: self.hist[l][J, I] += hist_inc
                    if vb.any():
                        for l in (0, 1): self.hist[l][r['vid'][0][vb], r['vid'][1][vb]] += hist_inc
            print('round %d: price %.1f, %d nets in a clash, %d blocked, %.0f s' % (it + 1, pres, len(fights), len(blocked), time.time() - t0), flush=True)
            if self.verbose and (fights or blocked): print('   clash: ' + ' | '.join(where) + ' || blocked: ' + ' '.join(blocked), flush=True)
            if not fights and not blocked: break
            # the nets in a clash go again; every few rounds all of them do, so that the others make room
            k = (it + 1) // every % len(nets)                         # ... and not in the same order each time
            again = nets[k:] + nets[:k] if (it + 1) % every == 0 else [n for n in nets if n in fights or n in blocked]
            pres = min(pres * grow, pres_max)
        self._st = dict(groups=groups, real=real, static=static, routes=routes, nets=nets, pres=pres)
        self.out = [(real[n],) + it for n, r in routes.items() for it in r['items']]; self.ncommit = 0
        return blocked + fights

    def fix(self):
        """The routes found by negotiate() become copper of the maps: obstacles for what is routed afterwards."""
        for it in self.out:
            if it[1] == 'v': self.add_via(it[0], it[2], it[3], self.vd, self.vdr)
            else: self.add_track(it[0], LAYER[it[2]], it[3], it[4], it[5], it[6], self.w)

    def tie(self, net, anchors, pins, via_cost=24.0, **kw):
        """Copper from each pad of `pins` [(x, y)] to the copper of `net` that already holds one of the `anchors` [(x, y)]
        (vias and pads known to sit on the plane), around everything in the maps: nearest pin first, each new track
        becoming a place the next ones may land on. The routes are added to self.out. Returns the pins left alone."""
        key = lambda p: (0,) + self.cell(*p)
        groups = self.groups(net); akeys = {key(a) for a in anchors}
        for it in self.out:                                            # what is routed for this net and not on the board yet
            if it[0] != net: continue
            g = {(l,) + self.cell(it[2], it[3]): (it[2], it[3]) for l in (0, 1)} if it[1] == 'v' else self.cells_on(it[2], *it[3:7])
            hit = [h for h in groups if not h.keys().isdisjoint(g)]
            for h in hit: g.update(h)
            groups = [h for h in groups if not any(h is x for x in hit)] + [g]
        tree = {}; rest = []
        for g in groups:
            if akeys & set(g): tree.update(g)
        for p in pins:
            if key(p) in tree: continue
            g = [g for g in groups if key(p) in g][0]
            if not any(g is r for r in rest): rest.append(g)
        static = self._static(net, list(tree) + [c for g in rest for c in g])
        C = [self.cost[l].ravel().tolist() for l in (0, 1)]; VC = [via_cost] * (self.nx * self.ny)
        while rest:
            targets = {}
            for gi, g in enumerate(rest):
                for c, p in g.items(): targets.setdefault(c, (gi, p))
            path = self.search(static, C, VC, tree, targets, **kw)
            if path is None: break
            self.out += [(net,) + it for it in self.shape(path, tree[path[0]], targets[path[-1]][1])]
            for l, j, i in path: tree.setdefault((l, j, i), self.xy(j, i))
            tree.update(rest.pop(targets[path[-1]][0]))
        return [p for p in pins if key(p) not in tree]

    def try_tie(self, net, anchors, pins, **kw):
        """The pins that tie() would leave alone, were the routes of negotiate() made final now. Nothing is kept."""
        keep = ([a.copy() for a in self.occ_t], [a.copy() for a in self.occ_v], len(self.out))
        self.fix(); alone = self.tie(net, anchors, pins, **kw)
        for a, s in zip(self.occ_t, keep[0]): a[...] = s
        for a, s in zip(self.occ_v, keep[1]): a[...] = s
        del self.out[keep[2]:]
        return alone

    def commit(self):
        """What was routed since the last call goes onto the board."""
        nt = nv = 0
        for it in self.out[self.ncommit:]:
            if it[1] == 'v': self.B.via(it[0], it[2], it[3], self.vd, self.vdr); nv += 1
            else: self.B.track(it[0], [(it[3], it[4]), (it[5], it[6])], self.w, LAYER[it[2]]); nt += 1
        self.ncommit = len(self.out)
        return nt, nv
