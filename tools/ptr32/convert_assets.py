# Rewrites raw pointer members of fastfile asset structs to Ptr32<T> (identity alias on 32-bit).
import sys,os,re,json
sys.path.insert(0,os.path.dirname(os.path.abspath(__file__))); from hdrparse import blocks, ROOT
names=set(json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)),'assetset.json'))))
FIELD=re.compile(r'^(\s*)((?:const\s+|volatile\s+|struct\s+|union\s+|enum\s+|unsigned\s+|signed\s+)*[A-Za-z_][\w:]*(?:\s+(?:const|int|__int8|__int16|__int32|__int64|char|short|long))*(?:\s+const)?)\s*(\*+)\s*(const\s+)?([A-Za-z_]\w*)\s*((?:\[[^\]]*\])*)\s*;(.*)$')
ARR=re.compile(r'^(\s*)((?:const\s+|unsigned\s+|signed\s+)*[A-Za-z_]\w*(?:\s+__int\d+|\s+int|\s+char|\s+short)?)\s*\(\*\s*([A-Za-z_]\w*)\)\s*((?:\[[^\]]*\])+)\s*;')
def wrap(t,stars):
    t=re.sub(r'\s+',' ',t.strip())
    for _ in stars: t=f'Ptr32<{t}>'
    return t
B=blocks(); byfile={}
for n in names:
    if n in B: byfile.setdefault(B[n]['file'],[]).append(B[n])
total=0; files=0
for f,bl in byfile.items():
    p=os.path.join(ROOT,f); src=open(p,errors='ignore').read(); new=src
    # process blocks from the end so offsets stay valid
    for b in sorted(bl,key=lambda b:-b['body_start']):
        body=src[b['body_start']:b['body_end']]; out=[]
        for ln in body.split('\n'):
            code=ln.split('//')[0]
            m=FIELD.match(code) if '(' not in code and 'typedef' not in code and 'return' not in code else None
            if m and m.group(2).split()[-1] not in ('return','delete','new','else'):
                comment=ln[len(code):]
                ln=f"{m.group(1)}{wrap(m.group(2),m.group(3))} {m.group(5)}{m.group(6)};{m.group(7)}{comment}"
                total+=1
            else:
                m2=ARR.match(code)
                if m2:
                    comment=ln[len(code):]
                    ln=m2.group(1)+'Ptr32<'+re.sub(r'\s+',' ',m2.group(2).strip())+m2.group(4)+'> '+m2.group(3)+';'+comment
                    total+=1
            out.append(ln)
        new=new[:b['body_start']]+'\n'.join(out)+new[b['body_end']:]
    if new!=src:
        if '#include <portable/ptr32.h>' not in new:
            # after #pragma once (or at top)
            if '#pragma once' in new: new=new.replace('#pragma once','#pragma once\n#include <portable/ptr32.h>',1)
            else: new='#include <portable/ptr32.h>\n'+new
        open(p,'w').write(new); files+=1
print('converted fields',total,'files',files)
