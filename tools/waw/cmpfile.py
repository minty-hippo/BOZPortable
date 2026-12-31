# compare t4test -f output with OpenAssetTools' T4 weapon dumps, on the keys both have
import sys, os, collections
def kv(t):
    s=t.split('\\'); return dict(zip(s[1::2],s[2::2]))
lines=open(sys.argv[1]).read().split('\n'); ok=bad=0; per=collections.Counter(); ex={}
for i in range(0,len(lines)-1,2):
    if not lines[i].startswith('weapon '): continue
    nm=lines[i][7:]; p=f'{sys.argv[2]}/weapons/{nm}'
    if not os.path.exists(p): continue
    a=kv(lines[i+1]); b=kv(open(p,errors='ignore').read())
    for k,v in a.items():
        if k not in b: continue
        w=b[k]
        same = v==w
        if not same:
            try: same=abs(float(v)-float(w))<1e-3
            except: same = v.lower()==w.lower()
        if same: ok+=1
        else: bad+=1; per[k]+=1; ex.setdefault(k,(nm,w,v))
print('match',ok,'differ',bad)
for k,c in per.most_common(40): print(c,k,ex[k])
