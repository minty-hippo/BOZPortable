#!/usr/bin/env python3
"""Second-phase fixer for the Ptr32 conversion (raw clang output on stdin). Complements fix_ptr32.py:
  N  native T** declaration that receives a Ptr32 slot array (assign/init/param/return) -> Ptr32<T> *
       "assigning to 'Ptr32<X> *' from 'X **'"            -> variable named on the right is redeclared
       "cannot initialize a parameter of type 'X **' ..." -> the parameter named in the note is redeclared
       "... return object of type 'X **' ..."             -> the enclosing function's return type
  D  COM/D3D call with a Ptr32 out-slot (stub constraint) -> &arg wrapped in bo1_pp()
  W  reinterpret_cast / std::string from a Ptr32 operand   -> operand wrapped in +( )
"""
import collections, os, re, sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
lines = sys.stdin.read().split('\n')
files = {}


def load(f):
    p = os.path.normpath(f if f.startswith('/') else os.path.join(ROOT, f))
    if p not in files:
        files[p] = open(p, newline='', errors='ignore').read()
    return p


def lines_of(p):
    return files[p].split('\n')


def off(p, ln, col=1):
    s = files[p]
    o = 0
    for _ in range(ln - 1):
        o = s.index('\n', o) + 1
    return o + col - 1


redecl = set()      # (file, name, inner)
param_redecl = set()  # (file, line, name, inner)
ret_redecl = set()  # (file, line, inner)
d3d_calls = set()   # (file, line, col)
wraps = set()       # (file, line, col)
globals_redecl = set()  # (name, inner): namespace-scope 'X *name' -> 'Ptr32<X> name'
n = collections.Counter()

for i, l in enumerate(lines):
    m = re.match(r"^(.+?):(\d+):(\d+): error: (.*)$", l)
    if not m:
        continue
    f, ln, col, msg = m.group(1), int(m.group(2)), int(m.group(3)), m.group(4)
    if f.startswith('tools/'):
        continue
    mm = (re.search(r"assigning to '(?:const )?Ptr32<(.+?)> \*' from '(?:const )?(?:.+?) \*\*'", msg)
          or re.search(r"cannot initialize a variable of type '(?:const )?Ptr32<(.+?)> \*' with an? \w+ of type '(?:const )?.+? \*\*'", msg))
    if mm:
        p = load(f)
        t = lines_of(p)[ln - 1]
        rhs = t.split('=', 1)[1] if '=' in t else t
        for name in re.findall(r'(?<![\w.>])([A-Za-z_]\w*)\b(?!\s*[\(\.\[])(?!\s*->)', rhs):
            redecl.add((p, name, mm.group(1).split('::')[-1]))
        for name in re.findall(r'=\s*&\s*([A-Za-z_]\w*)\s*[;,)]', t):
            globals_redecl.add((name, mm.group(1).split('::')[-1]))
        continue
    mm = re.search(r"cannot initialize a parameter of type '(?:const )?(.+?) \*\*' with an? \w+ of type '(?:const )?Ptr32<", msg)
    if mm:
        for k in range(i + 1, min(i + 8, len(lines))):
            nm = re.match(r"^(.+?):(\d+):\d+: note: passing argument to parameter '(\w+)' here", lines[k])
            if nm:
                param_redecl.add((load(nm.group(1)), int(nm.group(2)), nm.group(3), mm.group(1).split('::')[-1]))
                break
        continue
    mm = (re.search(r"return object of type '(?:const )?(.+?) \*\*' with an? \w+ of type '(?:const )?Ptr32<", msg)
          or re.search(r"no viable conversion from returned value of type '(?:const )?Ptr32<Ptr32<.+>>' to function return type '(?:const )?(.+?) \*\*'", msg))
    if mm:
        ret_redecl.add((load(f), ln, mm.group(1).split('::')[-1]))
        continue
    if "no viable overloaded '='" in msg:
        p = load(f)
        L = lines_of(p)
        t = L[ln - 1]
        if re.search(r'\(\s*(?:const\s+)?[\w:]+\s*\*\s*\*\s*\)', t):
            t2 = re.sub(r'\(\s*((?:const\s+)?[\w:]+)\s*\*\s*\*\s*\)', lambda q: f'(Ptr32<{q.group(1)}> *)', t)
            t2 = re.sub(r'sizeof\(\s*((?:const\s+)?[\w:]+)\s*\*\s*\)', lambda q: f'sizeof(Ptr32<{q.group(1)}>)', t2)
            if t2 != t:
                L[ln - 1] = t2
                files[p] = '\n'.join(L)
                n['alloc'] += 1
        continue
    mg = re.search(r"assigning to '(?:const )?Ptr32<(.+?)> \*' from '(?:const )?.+? \*\*'", msg)
    if mg:
        p = load(f)
        t = lines_of(p)[ln - 1]
        for name in re.findall(r'=\s*&\s*([A-Za-z_]\w*)\s*[;,)]', t):
            globals_redecl.add((name, mg.group(1).split('::')[-1]))
    if re.search(r"no matching member function for call to '(Create\w+|Get\w+|Lock\w*|QueryInterface)'", msg):
        d3d_calls.add((load(f), ln, col))
        continue
    if re.search(r"reinterpret_cast from '(?:const )?Ptr32<", msg) or re.search(r"no viable conversion from '(?:const )?Ptr32<const char>' to 'std::", msg):
        wraps.add((load(f), ln, col))
        continue

for p, name, inner in redecl:
    pat = re.compile(r'(?<![\w<>])((?:const\s+)?(?:struct\s+)?(?:[\w:]+::)?' + re.escape(inner) + r')\s*\*\s*\*\s*(' + re.escape(name) + r')\b(?=\s*[;,=\)\[])')
    s2, k = pat.subn(lambda q: f'Ptr32<{q.group(1).strip()}> *{q.group(2)}', files[p])
    files[p] = s2
    n['redecl'] += k
for p, ln, name, inner in param_redecl:
    L = lines_of(p)
    t = L[ln - 1]
    pat = re.compile(r'((?:const\s+)?(?:struct\s+)?(?:[\w:]+::)?' + re.escape(inner) + r')\s*\*\s*\*\s*(' + re.escape(name) + r')\b')
    t2 = pat.sub(lambda q: f'Ptr32<{q.group(1).strip()}> *{q.group(2)}', t)
    if t2 != t:
        L[ln - 1] = t2
        files[p] = '\n'.join(L)
        n['param'] += 1
        # matching definitions / other declarations with the same parameter name and type in the tree
        n['param_other'] += 0
for p, ln, inner in ret_redecl:
    L = lines_of(p)
    for k in range(ln - 1, max(ln - 400, 0), -1):
        mm = re.match(r'^((?:static\s+|inline\s+|const\s+)*)((?:const\s+)?(?:struct\s+)?' + re.escape(inner) + r')\s*\*\s*\*(\s*(?:__cdecl\s+)?[A-Za-z_][\w:]*\s*\()', L[k])
        if mm:
            L[k] = L[k][:mm.start()] + mm.group(1) + f'Ptr32<{mm.group(2).strip()}> *' + mm.group(3) + L[k][mm.end():]
            files[p] = '\n'.join(L)
            n['ret'] += 1
            break
for p, ln, col in sorted(d3d_calls | wraps, reverse=True):
    s = files[p]
    q = off(p, ln, col)
    if (p, ln, col) in wraps:
        # operand starts at the '(' after the cast/conversion point; wrap the next parenthesised operand or identifier run
        o = s.find('(', q)
        if o < 0:
            continue
        d = 0
        k = o
        while k < len(s):
            if s[k] == '(':
                d += 1
            elif s[k] == ')':
                d -= 1
                if d == 0:
                    break
            k += 1
        inner = s[o + 1:k]
        if inner.startswith('+('):
            continue
        s = s[:o + 1] + '+(' + inner + ')' + s[k:]
        n['wrap'] += 1
    else:
        o = s.find('(', q)
        d = 0
        k = o + 1
        starts = [o + 1]
        end = None
        while k < len(s):
            c = s[k]
            if c in '([{':
                d += 1
            elif c in ')]}':
                if d == 0:
                    end = k
                    break
                d -= 1
            elif c == ',' and d == 0:
                starts.append(k + 1)
            k += 1
        if end is None:
            continue
        bounds = [(starts[j], (starts[j + 1] - 1) if j + 1 < len(starts) else end) for j in range(len(starts))]
        for a0, a1 in reversed(bounds):
            arg = s[a0:a1]
            if arg.strip().startswith('&') and 'bo1_pp(' not in arg:
                lead = len(arg) - len(arg.lstrip())
                s = s[:a0] + arg[:lead] + 'bo1_pp(' + arg.strip() + ')' + s[a1:]
                n['d3d'] += 1
    files[p] = s

if globals_redecl:
    for dp, dn, fn in os.walk(os.path.join(ROOT, 'src')):
        for fname in fn:
            if not fname.endswith(('.h', '.cpp')):
                continue
            p = os.path.join(dp, fname)
            s = files.get(p) or open(p, newline='', errors='ignore').read()
            o = s
            for name, inner in globals_redecl:
                if name not in s:
                    continue
                s = re.sub(r'(?m)^((?:extern\s+|static\s+)?)((?:const\s+)?(?:struct\s+)?' + re.escape(inner) + r')\s*\*\s*(' + re.escape(name) + r')\b(?=\s*[;=\[])',
                           lambda q: f'{q.group(1)}Ptr32<{q.group(2).strip()}> {q.group(3)}', s)
            if s != o:
                files[p] = s
                n['global'] += 1

for p, s in files.items():
    if open(p, newline='', errors='ignore').read() != s:
        open(p, 'w', newline='').write(s)
print(dict(n))
