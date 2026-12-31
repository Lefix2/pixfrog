# Read-only dump of a .kicad_sch: symbols, wires, labels, junctions, texts, no-connects, with their UUIDs.
# usage: schdump.py file.kicad_sch [what ...]   what in: sym wire label junc text nc   (system python 3)
import sys, re

def parse(s):
    i, n, stack, cur = 0, len(s), [], []
    while i < n:
        c = s[i]
        if c == '(':
            stack.append(cur); cur = []; i += 1
        elif c == ')':
            done = cur; cur = stack.pop(); cur.append(done); i += 1
        elif c == '"':
            j = i + 1; out = []
            while s[j] != '"':
                if s[j] == '\\': out.append(s[j + 1]); j += 2
                else: out.append(s[j]); j += 1
            cur.append(('str', ''.join(out))); i = j + 1
        elif c.isspace(): i += 1
        else:
            j = i
            while j < n and not s[j].isspace() and s[j] not in '()': j += 1
            cur.append(s[i:j]); i = j
    return cur[0]

def val(x): return x[1] if isinstance(x, tuple) else x
def find(node, key): return [c for c in node if isinstance(c, list) and c and c[0] == key]
def one(node, key):
    f = find(node, key); return f[0] if f else None

path = sys.argv[1]; what = set(sys.argv[2:]) or {'sym', 'wire', 'label', 'junc', 'text', 'nc'}
root = parse(open(path, encoding='utf-8').read())
if 'sym' in what:
    print('== symbols: ref lib_id x y rot unit value')
    rows = []
    for s in find(root, 'symbol'):
        at = one(s, 'at'); props = {val(p[1]): val(p[2]) for p in find(s, 'property')}
        mir = one(s, 'mirror')
        rows.append((props.get('Reference', '?'), val(one(s, 'lib_id')[1]), float(at[1]), float(at[2]), at[3] if len(at) > 3 else '0',
                     val(one(s, 'unit')[1]) if one(s, 'unit') else '1', props.get('Value', ''), ('mirror ' + mir[1]) if mir else '', val(one(s, 'uuid')[1])))
    for r in sorted(rows, key=lambda r: (re.sub(r'\d', '', r[0]), int(re.sub(r'\D', '', r[0]) or 0))):
        print('  %-9s %-34s %7.2f %7.2f %4s u%s %-14s %s %s' % r)
if 'wire' in what:
    print('== wires: x1 y1 x2 y2 uuid')
    for w in find(root, 'wire'):
        p = find(one(w, 'pts'), 'xy')
        print('  %7.2f %7.2f %7.2f %7.2f %s' % (float(p[0][1]), float(p[0][2]), float(p[1][1]), float(p[1][2]), val(one(w, 'uuid')[1])))
if 'label' in what:
    print('== labels: kind text x y rot uuid')
    for k in ('label', 'global_label', 'hierarchical_label'):
        for l in find(root, k):
            at = one(l, 'at')
            print('  %-6s %-22s %7.2f %7.2f %4s %s' % (k[:6], val(l[1]), float(at[1]), float(at[2]), at[3] if len(at) > 3 else '0', val(one(l, 'uuid')[1])))
if 'junc' in what:
    print('== junctions: x y uuid')
    for j in find(root, 'junction'):
        at = one(j, 'at'); print('  %7.2f %7.2f %s' % (float(at[1]), float(at[2]), val(one(j, 'uuid')[1])))
if 'text' in what:
    print('== texts: x y uuid text')
    for t in find(root, 'text'):
        at = one(t, 'at'); print('  %7.2f %7.2f %s %r' % (float(at[1]), float(at[2]), val(one(t, 'uuid')[1]), val(t[1])[:90]))
if 'nc' in what:
    print('== no-connects: x y uuid')
    for t in find(root, 'no_connect'):
        at = one(t, 'at'); print('  %7.2f %7.2f %s' % (float(at[1]), float(at[2]), val(one(t, 'uuid')[1])))
tb = one(root, 'title_block')
print('== title block', [(c[0], val(c[1]) if len(c) > 1 else '') for c in tb] if tb else None)
