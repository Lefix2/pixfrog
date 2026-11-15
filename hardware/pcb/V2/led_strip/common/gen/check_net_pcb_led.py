# Compare an exported pcb_led netlist with design_pcb_led.py, pin by pin (net names without the sheet path).
# usage: check_net_pcb_led.py 120|60 netlist.net
import sys, re, importlib.util, os
HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('design', os.path.join(HERE, 'design_pcb_led.py'))
d = importlib.util.module_from_spec(spec); spec.loader.exec_module(d)
txt = open(sys.argv[2], encoding='utf-8').read()
def sexp(t):
    st, cur = [], []
    for tok in re.findall(r'[()]|"[^"]*"|[^\s()]+', t):
        if tok == '(': st.append(cur); cur = []
        elif tok == ')': done = cur; cur = st.pop(); cur.append(done)
        else: cur.append(tok[1:-1] if tok.startswith('"') else tok)
    return cur[0]
def kids(n, k): return [c for c in n if isinstance(c, list) and c and c[0] == k]
def val(n, k): return kids(n, k)[0][1]
root = sexp(txt)
got = {(val(n, 'ref'), val(n, 'pin')): val(net, 'name').split('/')[-1] for net in kids(kids(root, 'nets')[0], 'net') for n in kids(net, 'node')}
N, lone = d.nets(sys.argv[1])
want = {p: name for name, pins in N.items() for p in pins}
bad = [(p, want[p], got.get(p)) for p in want if got.get(p) != want[p]]
extra = [p for p in got if p not in want and not got[p].startswith('unconnected-') and not got[p].startswith('Net-(')]
print('pins checked', len(want), 'mismatches', len(bad), bad[:5], 'unexpected', extra[:5])
