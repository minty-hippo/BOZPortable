# Wrap Ptr32 arguments passed through '...' as +(expr) so they decay to raw pointers (no-op on 32-bit).
import sys,re,os,collections
R=os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)),'..','..'))
locs=collections.defaultdict(set)
for line in sys.stdin:
    m=re.match(r'^([^:]+):(\d+):(\d+): error: passing object of class type .*Ptr32.* through variadic',line)
    if m: locs[m.group(1)].add((int(m.group(2)),int(m.group(3))))
tot=0
for f,ps in locs.items():
    path=f if f.startswith('/') else os.path.join(R,f)
    lines=open(path,errors='ignore').read().split('\n')
    off=[0]
    for l in lines: off.append(off[-1]+len(l)+1)
    src='\n'.join(lines)
    edits=[]
    for ln,col in ps:
        st=off[ln-1]+col-1
        # clang points somewhere inside the argument: walk back to its start
        j=st-1; d=0
        while j>=0:
            c=src[j]
            if c in ')]}': d+=1
            elif c in '([{':
                if d==0: break
                d-=1
            elif c==',' and d==0: break
            j-=1
        st=j+1
        while src[st] in ' \t\n': st+=1
        i=st; depth=0
        while i<len(src):
            c=src[i]
            if c in '([{': depth+=1
            elif c in ')]}':
                if depth==0: break
                depth-=1
            elif c==',' and depth==0: break
            elif c=='"':
                i+=1
                while src[i]!='"': i+= 2 if src[i]=='\\' else 1
            i+=1
        end=i
        while end>st and src[end-1] in ' \t\n': end-=1
        if src[st:st+2]=='+(': continue
        edits.append((st,end))
    for st,end in sorted(edits,reverse=True):
        src=src[:st]+'+('+src[st:end]+')'+src[end:]; tot+=1
    open(path,'w').write(src)
print('wrapped',tot,'in',len(locs),'files')
