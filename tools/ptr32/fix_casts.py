# Rewrites 32-bit pointer<->int casts as Ptr32 encode/decode, using clang error locations.
#   (T *)intExpr      -> (T *)PTR32_DECODE(intExpr)
#   (uint)ptrExpr     -> (uint)PTR32_ENCODE(ptrExpr)
# Only valid where the 4-byte slots involved hold Ptr32-encoded values (arena model).
import sys,re,os,collections
R=os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)),'..','..'))
only=sys.argv[1] if len(sys.argv)>1 else ''
locs=collections.defaultdict(dict)
for line in sys.stdin:
    m=re.match(r'^([^:]+):(\d+):(\d+): error: cast to (?:\'[^\']*\' from smaller integer type|smaller integer type \'[^\']*\' from)',line)
    if not m or not m.group(1).startswith(only): continue
    kind='dec' if 'from smaller integer type' in line else 'enc'
    locs[m.group(1)][(int(m.group(2)),int(m.group(3)))]=kind
TYPEWORDS=set('unsigned signed int char short long float double void const volatile struct union _DWORD _WORD _BYTE __int8 __int16 __int32 __int64 bool size_t uintptr_t intptr_t'.split())
def skip_ws(s,i):
    while i<len(s) and s[i] in ' \t\n': i+=1
    return i
def balanced(s,i):  # s[i] is an opener
    o=s[i]; c={'(':')','[':']','{':'}'}[o]; d=0
    while i<len(s):
        if s[i]=='"':
            i+=1
            while s[i]!='"': i+=2 if s[i]=='\\' else 1
        elif s[i]=="'":
            i+=1
            while s[i]!="'": i+=2 if s[i]=='\\' else 1
        elif s[i] in '([{': d+=1
        elif s[i] in ')]}':
            d-=1
            if d==0: return i+1
        i+=1
    return i
def looks_type(t):
    t=t.strip()
    if not t: return False
    if t.endswith('*') or t.endswith('&'): return True
    words=re.findall(r'[A-Za-z_]\w*',t)
    return bool(words) and all(w in TYPEWORDS for w in words) and not re.search(r'[^\w\s\*]',t)
def unary_end(s,i):
    i=skip_ws(s,i)
    # prefix operators
    while True:
        if s.startswith('++',i) or s.startswith('--',i): i=skip_ws(s,i+2); continue
        if s[i] in '*&-!~+' and not s.startswith('&&',i): i=skip_ws(s,i+1); continue
        if s[i]=='(':
            e=balanced(s,i)
            if looks_type(s[i+1:e-1]):
                j=skip_ws(s,e)
                if j<len(s) and (s[j].isalnum() or s[j] in '_(*&-!~'):
                    i=j; continue
        break
    # primary
    if s[i]=='(': i=balanced(s,i)
    elif s[i]=='"': i=balanced(s,i) if False else s.index('"',i+1)+1
    else:
        m=re.compile(r'(?:::)?[A-Za-z_0-9]\w*(?:::\w+)*').match(s,i)
        if not m: return None
        i=m.end()
    # postfix
    while True:
        j=skip_ws(s,i)
        if j<len(s) and s[j] in '[(' : i=balanced(s,j); continue
        if s.startswith('->',j): m=re.compile(r'\s*[A-Za-z_]\w*').match(s,j+2); i=m.end(); continue
        if j<len(s) and s[j]=='.' and not s[j+1].isdigit(): m=re.compile(r'\s*[A-Za-z_]\w*').match(s,j+1); i=m.end(); continue
        if s.startswith('++',j) or s.startswith('--',j): i=j+2; continue
        break
    return i
tot=0; fail=0
for f,ps in locs.items():
    path=f if f.startswith('/') else os.path.join(R,f)
    src=open(path,errors='ignore').read(); lines=src.split('\n')
    off=[0]
    for l in lines: off.append(off[-1]+len(l)+1)
    edits=[]
    for (ln,col),kind in ps.items():
        st=off[ln-1]+col-1
        if src[st]!='(': fail+=1; continue
        ce=balanced(src,st)
        if not looks_type(src[st+1:ce-1]): fail+=1; continue
        os_=skip_ws(src,ce)
        if src.startswith('PTR32_',os_): continue
        oe=unary_end(src,os_)
        if oe is None: fail+=1; continue
        mac='PTR32_DECODE' if kind=='dec' else 'PTR32_ENCODE'
        edits.append((os_,oe,mac))
    # apply innermost-last: sort by start desc; skip overlaps that would cross
    ins=[]
    for a,b,mac in edits:
        ins.append((b,0,')')); ins.append((a,1,mac+'(')); tot+=1
    # insert from the back; at equal positions put ')' (closing an earlier operand) after openers
    for pos,_,txt in sorted(ins,key=lambda x:(-x[0],x[1])):
        src=src[:pos]+txt+src[pos:]
    open(path,'w').write(src)
print('rewrote',tot,'skipped',fail)
