# Bring an installed pcb_led board in line with its schematic without touching the copper (KiCad 10 python):
# net names from the netlist (matched pad by pad) and library nicknames of the footprint IDs.
# usage: sync_names_pcb_led.py board.kicad_pcb netlist.net
import sys, re, pcbnew
b = pcbnew.LoadBoard(sys.argv[1]); txt = open(sys.argv[2], encoding='utf-8').read()
def sexp(t):
    st, cur = [], []
    for tok in re.findall(r'[()]|"[^"]*"|[^\s()]+', t):
        if tok == '(': st.append(cur); cur = []
        elif tok == ')': done = cur; cur = st.pop(); cur.append(done)
        else: cur.append(tok[1:-1] if tok.startswith('"') else tok)
    return cur[0]
def kids(node, key): return [c for c in node if isinstance(c, list) and c and c[0] == key]
def val(node, key): return kids(node, key)[0][1]
root = sexp(txt)
fpid = {val(c, 'ref'): val(c, 'footprint') for c in kids(kids(root, 'components')[0], 'comp')}
pin_net = {(val(n, 'ref'), val(n, 'pin')): val(net, 'name') for net in kids(kids(root, 'nets')[0], 'net') for n in kids(net, 'node')}
assert fpid and pin_net, 'netlist not parsed'
ren, nfp = {}, 0
for fp in b.GetFootprints():
    ref = fp.GetReference()
    lib, name = fpid[ref].split(':')
    if str(fp.GetFPID().GetLibNickname()) != lib:
        fp.SetFPID(pcbnew.LIB_ID(lib, name)); nfp += 1
    for p in fp.Pads():
        new = pin_net.get((ref, p.GetNumber()))
        old = p.GetNetname()
        if new is None or not old: continue
        assert ren.setdefault(old, new) == new, (old, new, ren[old])
for old, new in ren.items():
    if old != new: b.FindNet(old).SetNetname(new)
print('footprint IDs fixed', nfp, 'nets renamed', sum(o != n for o, n in ren.items()))
b.BuildConnectivity(); pcbnew.ZONE_FILLER(b).Fill(b.Zones())
print('saved', pcbnew.SaveBoard(sys.argv[1], b, False))
