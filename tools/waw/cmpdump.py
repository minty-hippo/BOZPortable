# compare t4test -w output with OpenAssetTools' weapon dumps: cmpdump.py out.txt dumpdir
import sys, os
ok = bad = 0; seen = 0
cur = None
def kv(p):
    s = open(p, errors='ignore').read().split('\\'); return dict(zip(s[1::2], s[2::2]))
for line in open(sys.argv[1]):
    if line.startswith('weapon '):
        nm = line[7:].strip(); p = f'{sys.argv[2]}/weapons/{nm}'
        cur = kv(p) if os.path.exists(p) else None; seen += cur is not None; continue
    if cur is None or '=' not in line: continue
    k, v = line.strip().split('=', 1)
    if k.startswith('anim'): continue
    if k in cur:
        if cur[k] == v: ok += 1
        else: bad += 1; print('  differ', nm, k, repr(cur[k]), repr(v)) if bad < 20 else None
print('weapons', seen, 'match', ok, 'differ', bad)
