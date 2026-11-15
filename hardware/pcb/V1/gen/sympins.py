# Read-only: pins of a symbol of the KiCad libraries, as the schematic editor would place them.
# usage: sympins.py Lib:Name [Lib:Name ...]      (system python 3)
# As a module: pins(lib_id) -> {'units': n, 'pins': [(unit, number, name, x, y, angle, type)], 'footprint': str, 'ref': str}
# x, y are in the symbol's own frame (y up); a symbol placed at (X, Y), rotation 0, no mirror, has the end of that pin
# at (X + x, Y - y) on the sheet.
import sys, os, re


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
                if s[j] == chr(92): out.append(s[j + 1]); j += 2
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

SYM = 'C:/Program Files/KiCad/10.0/share/kicad/symbols'


def block(text, name):
    m = re.search(r'\(symbol "%s"\s' % re.escape(name), text)
    if not m: return None
    i = m.start(); depth = 0; j = i; instr = False
    while True:
        c = text[j]
        if instr:
            if c == '\\': j += 1
            elif c == '"': instr = False
        elif c == '"': instr = True
        elif c == '(': depth += 1
        elif c == ')':
            depth -= 1
            if depth == 0: return text[i:j + 1]
        j += 1


def load(lib, name):
    path = os.path.join(SYM, lib + '.kicad_sym')
    if os.path.isdir(path): text = open(os.path.join(path, name + '.kicad_sym'), encoding='utf-8').read()
    else: text = open(path, encoding='utf-8').read()
    b = block(text, name)
    if b is None: raise SystemExit('symbol not found: %s:%s' % (lib, name))
    node = parse(b)
    ext = one(node, 'extends')
    props = {val(p[1]): val(p[2]) for p in find(node, 'property')}
    if ext is not None:
        base = load(lib, val(ext[1]))
        for k, v in base['props'].items(): props.setdefault(k, v)
        return dict(node=base['node'], props=props)
    return dict(node=node, props=props)


def pins(lib_id):
    lib, name = lib_id.split(':')
    d = load(lib, name); out = []; units = set()
    for sub in find(d['node'], 'symbol'):
        m = re.match(r'.*_(\d+)_(\d+)$', val(sub[1])); unit = int(m.group(1))
        if unit: units.add(unit)
        for p in find(sub, 'pin'):
            at = one(p, 'at')
            out.append((unit, val(one(p, 'number')[1]), val(one(p, 'name')[1]), float(at[1]), float(at[2]), int(float(at[3])) if len(at) > 3 else 0, p[1]))
    return dict(units=len(units) or 1, pins=out, footprint=d['props'].get('Footprint', ''), ref=d['props'].get('Reference', ''))


if __name__ == '__main__':
    for lid in sys.argv[1:]:
        d = pins(lid)
        print('%s  ref %s  units %d  footprint %s' % (lid, d['ref'], d['units'], d['footprint']))
        for p in sorted(d['pins'], key=lambda p: (p[0], int(p[1]) if p[1].isdigit() else 999, p[1])):
            print('   u%d %-3s %-10s (%7.2f, %7.2f) %3d %s' % p)
