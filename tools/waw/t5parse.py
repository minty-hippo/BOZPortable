import os
ROOT=os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)),'..','..'))
import re, json, sys
src=open(ROOT+'/src/bgame/bg_weapons.h').read()
def members(name):
    m=re.search(r'^struct '+name+r' //[^\n]*\n\{(.*?)^\};', src, re.S|re.M)
    out=[]
    for l in m.group(1).split('\n'):
        l=l.split('//')[0].strip()
        if not l or not l.endswith(';'): continue
        mm=re.match(r'(.+?)\s+(\w+)((?:\[\d+\])*);$', l)
        if mm: out.append((mm.group(2), mm.group(1).strip(), mm.group(3)))
    return out
T5={'WeaponDef':members('WeaponDef'),'WeaponVariantDef':members('WeaponVariantDef')}
json.dump(T5,open('t5weapon.json','w'))
L=json.load(open('t4layout.json'))
t4={f['name']:(f['type'],f.get('arr','')) for f in L['WeaponDef']['fields']}
t5all={}
for s,ms in T5.items():
    for n,t,a in ms: t5all[n]=(s,t,a)
same=[n for n in t5all if n in t4]; only5=[n for n in t5all if n not in t4]; only4=[n for n in t4 if n not in t5all]
print('T5',len(t5all),'T4',len(t4),'same',len(same),'only T5',len(only5),'only T4',len(only4))
print('ONLY T4:',only4)
print('ONLY T5:',only5)
diff=[(n,t4[n],t5all[n][1:]) for n in same if t4[n][1]!=t5all[n][2]]
print('ARRAY DIFF:',diff)
