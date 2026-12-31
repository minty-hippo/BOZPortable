import os
ROOT=os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)),'..','..'))
import re, subprocess, sys, json
sys.path.insert(0, ROOT+'/tools/ptr32'); import layout_audit as la
HDR = ['gfx_d3d/fxprimitives.h','stringed/stringed_hooks.h','xanim/xanim.h','xanim/xmodel.h','gfx_d3d/r_material.h','bgame/bg_weapons.h','bgame/bg_weapons_load_obj.h','database/db_registry.h','database/db_file_load.h']
def parse(txt):
    recs = {}
    for blk in txt.split('*** Dumping AST Record Layout')[1:]:
        lines = [l for l in blk.split('\n') if '|' in l]
        m = re.match(r'\s*0 \| (struct|union|class) (.+)$', lines[0])
        if not m: continue
        name = m.group(2).strip(); kind = m.group(1); fields = []; size = align = None
        anon = False
        for l in lines[1:]:
            off, rest = l.split('|', 1)
            sm = re.search(r'sizeof=(\d+), align=(\d+)', rest)
            if sm: size, align = int(sm.group(1)), int(sm.group(2)); break
            if not off.strip() or ':' in off: continue
            ind = len(rest) - len(rest.lstrip(' '))
            body = rest.strip()
            if ind == 3 and '(anonymous' in body and not re.search(r'\)\s*[A-Za-z_]\w*$', body):
                anon = True; continue   # an anonymous union / struct: its first member stands for it
            if ind == 5 and anon:
                anon = False
            elif ind != 3:
                continue
            else:
                anon = False
            fm = re.match(r'(.+?)\s*([A-Za-z_]\w*)$', body)
            if fm: fields.append((int(off), fm.group(1).strip(), fm.group(2)))
        recs.setdefault(name, dict(kind=kind, size=size, align=align, fields=fields))
    return recs
seeds = set(sys.argv[1:])
done = {}
for it in range(12):
    todo = sorted(t for t in seeds if t not in done)
    if not todo: break
    src = ''.join(f'#include "{h}"\n' for h in HDR) + '\n' + ''.join(f'static_assert(sizeof({t}) > 0);\n' for t in todo) + "\n"
    open('lay2.cpp','w').write(src)
    cmd = la.BASE + la.flags32() + ['-Xclang', '-fdump-record-layouts', os.environ.get('WAW_WORK','/tmp')+'/lay/lay2.cpp']
    r = subprocess.run(cmd, capture_output=True, text=True, cwd=ROOT)
    recs = parse(r.stdout)
    bad = [l for l in r.stderr.split('\n') if 'lay2.cpp' in l and 'error' in l]
    for b in bad: print('ERR', b[:160])
    for t in todo:
        if t in recs: done[t] = recs[t]
        else: done[t] = None
    for t, rec in list(done.items()):
        if not rec: continue
        for off, ty, n in rec['fields']:
            base = re.sub(r'\b(const|volatile|struct|union|enum|class)\b', '', ty)
            base = re.sub(r'\[\d+\]', '', base).replace('*', '')
            while 'Ptr32<' in base: base = base.replace('Ptr32<', '', 1).rsplit('>', 1)[0]
            base = base.strip()
            if 'Ptr32<' in ty: ty = ty + '*' 
            if base in recs and base not in done: seeds.add(base)
            if base and base not in done and re.match(r'^[A-Za-z_]\w*$', base) and base not in ('int','float','char','short','bool','double','unsigned','long','void','__int64','__int16','__int8','__int32') and not base.startswith('unsigned') and '*' in ty:
                seeds.add(base)
            if base in recs: seeds.add(base)
json.dump({k: v for k, v in done.items() if v}, open('t5layout.json', 'w'), indent=0)
print('records', sum(1 for v in done.values() if v), 'missing', sorted(k for k, v in done.items() if not v))
