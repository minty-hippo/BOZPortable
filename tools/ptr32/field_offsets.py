#!/usr/bin/env python3
"""Per-member offsets of one struct: retail (i686 MSVC) vs LP64 vs Windows x64. Usage: field_offsets.py STRUCT"""
import os, re, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import layout_audit as la

def members(name):
    for h in open('/tmp/bo1_usable_headers.txt').read().split():
        src = open(os.path.join(la.ROOT, h), errors='ignore').read().replace('\r\n', '\n')
        for m in la.DEF.finditer(src):
            if m.group(1) != name:
                continue
            i = m.end(); d = 1; j = i
            while d:
                d += {'{': 1, '}': -1}.get(src[j], 0); j += 1
            body = src[i:j - 1]; out = []; depth = 0
            for ln in body.split('\n'):
                c = ln.split('//')[0]
                if depth == 0 and ';' in c and '(' not in c.replace('(*', ''):
                    mm = re.search(r'([A-Za-z_]\w*)\s*(\[[^\]]*\]\s*)*;\s*$', c.strip())
                    if mm and not c.strip().startswith(('static', 'typedef', 'using', 'friend')):
                        out.append(mm.group(1))
                elif depth == 1 and c.strip().startswith('}'):
                    mm = re.search(r'}\s*([A-Za-z_]\w*)\s*;', c)
                    if mm: out.append(mm.group(1))
                depth += c.count('{') - c.count('}')
            return out
    return []

name = sys.argv[1]
ms = members(name)
incl = ''.join(f'#include <{h[4:]}>\n' for h in open('/tmp/bo1_usable_headers.txt').read().split())
code = incl + '#include <cstddef>\ntemplate<int...> struct BO1_P;\nBO1_P<' + ','.join(f'(int)offsetof({name},{m})' for m in ms) + f',(int)sizeof({name})> bo1_p;\n'
open('/tmp/bo1_off.cpp', 'w').write(code)
res = []
for fl in (la.flags32(), la.flags_lp64(), la.flags_win64()):
    r = subprocess.run(la.BASE + fl + ['/tmp/bo1_off.cpp'], cwd=la.ROOT, capture_output=True, text=True).stderr
    mm = re.search(r"undefined template 'BO1_P<([^>]*)>'", r)
    res.append([int(x) for x in mm.group(1).split(',')] if mm else None)
if None in res:
    print('measure failed'); sys.exit(1)
for k, m in enumerate(ms + ['SIZEOF']):
    a, b, c = res[0][k], res[1][k], res[2][k]
    print(f'{m:40s} {a:7d} {b:7d} {c:7d}' + ('   *' if a != b or a != c else ''))
