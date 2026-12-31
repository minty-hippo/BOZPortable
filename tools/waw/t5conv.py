# t5layout.json (clang record dumps) -> the walker's layout format (t4layout.json's shape): name, type, arr, off, fsize
import json, re
D = json.load(open('t5layout.json'))
PRIM = {'char':1,'signed char':1,'unsigned char':1,'bool':1,'short':2,'unsigned short':2,'int':4,'unsigned int':4,'float':4,'long':4,'unsigned long':4,'double':8,'long long':8,'unsigned long long':8,'__int64':8}
def norm(t):
    t = re.sub(r'\b(struct|union|class|enum)\s+', '', t).strip()
    m = re.match(r'^(.*?)((?:\[\d+\])*)$', t)   # outer arrays: after the last '>'
    t, arr = m.group(1).strip(), m.group(2)
    if '>' in arr: arr = ''
    stars = 0; inner = ''
    while t.startswith('Ptr32<'):
        t = t[6:].rsplit('>', 1)[0].strip(); stars += 1
        mi = re.match(r'^(.*?)((?:\[\d+\])+)$', t)
        if mi and stars == 1: t, inner = mi.group(1).strip(), mi.group(2)
    stars += t.count('*'); t = t.replace('*', '').strip()
    if inner:   # a pointer to a fixed array: float (*)[2]
        return t + ' (*)' + inner, 0, arr
    return t, stars, arr
out = {}; types = {}
for n, r in D.items():
    fl = []
    for i, (off, ty, name) in enumerate(r['fields']):
        base, stars, arr = norm(ty)
        nxt = r['fields'][i + 1][0] if i + 1 < len(r['fields']) else r['size']
        if r['kind'] == 'union': nxt = r['size']
        fl.append(dict(name=name, type=base + ('*' * stars if stars else ''), arr=arr, off=off, fsize=max(nxt - off, 0)))
        if not stars and base not in D and base not in PRIM: types.setdefault(base, None)
    out[n] = dict(size=r['size'], align=r['align'], kind=r['kind'], fields=fl)
# fsize of unions' members and last members: element size * count where known
def esize(t):
    if t.endswith('*') or '(*)' in t: return 4
    return out[t]['size'] if t in out else PRIM.get(t, 4)
for n, r in out.items():
    for f in r['fields']:
        cnt = 1
        for d in re.findall(r'\[(\d+)\]', f['arr']): cnt *= int(d)
        f['fsize'] = esize(f['type']) * cnt
json.dump(out, open('t5layout_w.json', 'w'), indent=0)
print(len(out), 'records; other named types (enums, typedefs):', sorted(types))
