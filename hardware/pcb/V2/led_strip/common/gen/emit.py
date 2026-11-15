# Print one step of a plan as compact JSON for the Konnect calls.
# usage: emit.py <board> <sheet|root> <place|texts|nets|nc|fields|page|sheets>
import json, sys
board, sheet, step = sys.argv[1], sys.argv[2], sys.argv[3]
plan = json.load(open('plan_%s.json' % board, encoding='utf-8'))
if sheet == 'root':
    if step == 'sheets': print(json.dumps(plan['root']['sheets'], separators=(',', ':')))
    else: print(json.dumps(plan['root']['texts'], separators=(',', ':'), ensure_ascii=False))
    sys.exit()
p = plan[sheet]
if step == 'page': print(p['paper'], p['file'], p['height'])
elif step == 'place':
    comps = [dict(c) for c in p['components']]
    for q in p['power']:
        comps.append(dict(lib_id=q['lib_id'], x=q['x'], y=q['y'], rotation=q['rotation']))
    print(json.dumps(comps, separators=(',', ':')))
elif step == 'texts': print(json.dumps(p['texts'], separators=(',', ':'), ensure_ascii=False))
elif step == 'nets':
    for net, v in p['nets'].items():
        print(net, v['label_type'], json.dumps(v['pins'], separators=(',', ':')))
elif step == 'nc': print(json.dumps([dict(x=e['x'], y=e['y']) for e in p['nc']], separators=(',', ':')))
elif step == 'fields': print(json.dumps(p['fields'], separators=(',', ':'), ensure_ascii=False))
