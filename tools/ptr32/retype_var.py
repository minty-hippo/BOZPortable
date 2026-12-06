# usage: retvar.py FILE VAR TYPE -> retypes local/global declaration 'TYPE **VAR' to 'Ptr32<TYPE> *VAR'
import sys,re
f,var,typ=sys.argv[1:4]
s=open(f).read()
pat=re.compile(r'(?<![\w<])((?:const\s+)?'+re.escape(typ)+r')\s*\*\*\s*('+re.escape(var)+r')\b(?=\s*[;,=\)\[])')
n=len(pat.findall(s)); s=pat.sub(lambda m:f'Ptr32<{m.group(1)}> *{m.group(2)}',s); open(f,'w').write(s); print(f,var,n)
