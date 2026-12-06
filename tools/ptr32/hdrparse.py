import re,glob,os,json
ROOT=os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)),'..','..'))
def blocks():
    out={}
    for f in glob.glob(ROOT+'/src/**/*.h',recursive=True):
        src=open(f,errors='ignore').read()
        for m in re.finditer(r'^(?:const\s+)?(struct|union)\s+(?:__declspec\(align\(\d+\)\)\s+)?([A-Za-z_]\w*)\s*(?::[^\n{]*)?//\s*sizeof=0x([0-9A-Fa-f]+)[^\n]*\n\{',src,re.M):
            start=m.end(); depth=1; i=start
            while depth and i<len(src):
                c=src[i]
                if c=='{': depth+=1
                elif c=='}': depth-=1
                i+=1
            out.setdefault(m.group(2),dict(kind=m.group(1),size=int(m.group(3),16),file=os.path.relpath(f,ROOT),body_start=start,body_end=i-1,
                body=src[start:i-1],line=src.count('\n',0,m.start())+1))
    return out
FIELD=re.compile(r'^\s*((?:const\s+|volatile\s+|struct\s+|union\s+|enum\s+|unsigned\s+|signed\s+)*[A-Za-z_][\w:<>,\s]*?(?:\s+const)?)\s*(\*+)\s*(?:const\s+)?([A-Za-z_]\w*)\s*((?:\[[^\]]*\])*)\s*;',re.M)
VALF=re.compile(r'^\s*((?:const\s+|struct\s+|union\s+|enum\s+|unsigned\s+|signed\s+)*[A-Za-z_]\w*)\s+([A-Za-z_]\w*)\s*((?:\[[^\]]*\])*)\s*;',re.M)
def fields(body):
    # only top-level lines (depth 0) of the body
    ptr=[];val=[]
    depth=0; lines=body.split('\n'); off=0
    for ln in lines:
        s=ln.split('//')[0]
        if depth==0:
            m=FIELD.match(s)
            if m and '(' not in s: ptr.append((m.group(1).strip(),m.group(2),m.group(3),m.group(4),ln))
            else:
                v=VALF.match(s)
                if v: val.append((v.group(1).replace('struct ','').replace('union ','').strip(),v.group(2)))
        depth+=s.count('{')-s.count('}')
    return ptr,val
