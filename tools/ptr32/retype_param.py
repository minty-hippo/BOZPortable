# usage: retype.py FUNC TYPE  -> rewrites 'TYPE **x' params of FUNC (decls+defs) to 'Ptr32<TYPE> *x'
import sys,re,glob,os
func,typ=sys.argv[1],sys.argv[2]
R=os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)),'..','..'))
pat=re.compile(r'(\b'+re.escape(func)+r'\s*\()([^)]*)\)')
tpat=re.compile(r'(?<![\w<])'+re.escape(typ).replace(r'\ ',r'\s+')+r'\s*\*\*\s*(?=[A-Za-z_])')
hit=0
for f in glob.glob(R+'/src/**/*.*',recursive=True):
    if not f.endswith(('.h','.cpp')): continue
    s=open(f,errors='ignore').read()
    if func not in s: continue
    def fix(m):
        global hit
        args=m.group(2)
        if '**' not in args: return m.group(0)
        na=tpat.sub(f'Ptr32<{typ}> *',args)
        if na!=args: hit+=1
        return m.group(1)+na+')'
    n=pat.sub(fix,s)
    if n!=s:
        if 'portable/ptr32.h' not in n and f.endswith('.h'):
            n=n.replace('#pragma once','#pragma once\n#include <portable/ptr32.h>',1)
        open(f,'w').write(n)
print(func,typ,hit)
