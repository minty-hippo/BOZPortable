#!/usr/bin/env python3
"""Fix the compile fallout of convert_all.py from raw clang output (stdin), one pass. Run, recompile, repeat.

Rules (all keep the retail layout; native T** locals/params that alias Ptr32 storage become Ptr32<T> *):
  P  candidate note "no known conversion from 'Ptr32<X> *' to 'X **' for Nth argument"  -> parameter N of that
     function (every declaration/definition with that name) becomes Ptr32<X> *.
  V  "assigning to 'X **' from ... Ptr32", "no viable conversion from 'Ptr32<Ptr32<X>>' to 'X **'",
     "cannot initialize a variable of type 'X **' with ... Ptr32", "invalid operands ... ('X **' and 'Ptr32<...>')"
     -> the local/global variable named in the statement is redeclared Ptr32<X> *.
  R  "no viable overloaded '='" with a plain identifier on the right -> that variable is redeclared.
  C  "conditional expression is ambiguous" -> both branches wrapped in +( ) (Ptr32 decays to T*).
"""
import collections, os, re, sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
txt = sys.stdin.read()
lines = txt.split('\n')

files = {}


def load(f):
    p = f if f.startswith('/') else os.path.join(ROOT, f)
    p = os.path.normpath(p)
    if p not in files:
        files[p] = open(p, newline='', errors='ignore').read()
    return p


def line_text(p, ln):
    return files[p].split('\n')[ln - 1]


def line_off(p, ln):
    s = files[p]
    off = 0
    for _ in range(ln - 1):
        off = s.index('\n', off) + 1
    return off


param_fixes = set()   # (file, line, func, argIndex, inner type)
var_fixes = set()     # (file, line, name, inner type)
cond_fixes = set()    # (file, line, col)

ORD = {'1st': 1, '2nd': 2, '3rd': 3}
WRAP_MODE = '--retype-params' not in sys.argv
call_wraps = set()  # (file, line, col, argIndex)
last_call = None
for i, l in enumerate(lines):
    mc = re.match(r"^(.+?):(\d+):(\d+): error: no matching (?:function|member function) for call to '([^']+)'", l)
    if mc:
        last_call = (load(mc.group(1)), int(mc.group(2)), int(mc.group(3)))
    if WRAP_MODE and last_call:
        mn = re.match(r"^(.+?):(\d+):\d+: note: candidate function(?: template)? not viable: no known conversion from '(?:const )?(Ptr32<.+>(?: \*|\[\d+\])|Ptr32<Ptr32<.+>>)' to '(?:const )?(.+?) \*\*' for (\d+)(?:st|nd|rd|th) argument", l)
        if mn:
            src_t, inner, idx = mn.group(3), mn.group(4).strip(), int(mn.group(5))
            if src_t.endswith(' *') and not src_t.startswith('Ptr32<Ptr32<'):
                call_wraps.add(last_call + (idx,))  # &slot -> bo1_pp(&slot)
            else:
                # array of Ptr32 / Ptr32<Ptr32<X>>: elements are retail 4-byte slots -> callee takes Ptr32<X> *
                p2 = load(mn.group(1)); ln2 = int(mn.group(2))
                for k in range(ln2, ln2 + 3):
                    mm = re.search(r'([A-Za-z_]\w*)\s*\(', line_text(p2, k))
                    if mm and mm.group(1) not in ('__cdecl', 'if', 'while', 'for', 'return'):
                        param_fixes.add((mm.group(1), idx, inner.split('::')[-1]))
                        break
            continue
    m = re.match(r"^(.+?):(\d+):(\d+): note: candidate function(?: template)? not viable: no known conversion from '(?:const )?Ptr32<(.+)> \*' to '(?:const )?(.+?) \*\*' for (\d+)(?:st|nd|rd|th) argument", l)
    if m:
        f, ln = m.group(1), int(m.group(2))
        p = load(f)
        t = line_text(p, ln)
        fm = re.search(r'([A-Za-z_][\w:~]*)\s*\(', t)
        # the declaration line may be the return type only; search forward a few lines for the name
        name = None
        for k in range(ln, ln + 3):
            mm = re.search(r'([A-Za-z_]\w*)\s*\(', line_text(p, k))
            if mm and mm.group(1) not in ('__cdecl', 'if', 'while', 'for', 'return'):
                name = mm.group(1)
                break
        if name and not WRAP_MODE:
            param_fixes.add((name, int(m.group(6)), m.group(5).strip()))
        continue
    m = re.match(r"^(.+?):(\d+):(\d+): error: (.*)$", l)
    if not m:
        continue
    f, ln, col, msg = m.group(1), int(m.group(2)), int(m.group(3)), m.group(4)
    if 'conditional expression is ambiguous' in msg and 'Ptr32' in msg:
        cond_fixes.add((load(f), ln, col))
        continue
    mt = (re.search(r"assigning to '(?:const )?(.+?) \*\*' from (?:incompatible type|'Ptr32).*Ptr32", msg)
          or re.search(r"no viable conversion from '(?:const )?Ptr32<Ptr32<(.+?)>>' to '", msg)
          or re.search(r"incompatible pointer types assigning to '(?:const )?(.+?) \*\*' from '(?:const )?Ptr32", msg)
          or re.search(r"cannot initialize a variable of type '(?:const )?(.+?) \*\*' with an? \w+ of type '(?:const )?Ptr32", msg)
          or re.search(r"invalid operands to binary expression \('(?:const )?(.+?) \*\*' and '(?:const )?Ptr32", msg)
          or re.search(r"comparison of distinct pointer types \('(?:const )?(.+?) \*\*' and 'Ptr32", msg))
    if mt:
        p = load(f)
        t = line_text(p, ln)
        inner = mt.group(1).split('::')[-1].strip()
        # candidate variable names on the line: identifiers not followed by ( . -> [
        for name in re.findall(r'(?<![\w.>])([A-Za-z_]\w*)\b(?!\s*[\(\.\[])(?!\s*->)', t):
            var_fixes.add((p, name, inner))
        continue
    if "no viable overloaded '='" in msg:
        p = load(f)
        t = line_text(p, ln)
        mm = re.search(r'=\s*([A-Za-z_]\w*)\s*;', t)
        if mm:
            # inner type from the following note lines
            for k in range(i + 1, min(i + 12, len(lines))):
                nm = re.search(r"no known conversion from '(?:const )?(.+?) \*\*' to", lines[k])
                if nm:
                    var_fixes.add((p, mm.group(1), nm.group(1).split('::')[-1].strip()))
                    break

# ---- apply parameter fixes across the tree
n_param = 0
if param_fixes:
    for dp, dn, fn in os.walk(os.path.join(ROOT, 'src')):
        for fname in fn:
            if not fname.endswith(('.h', '.cpp', '.inl')):
                continue
            p = os.path.join(dp, fname)
            s = files.get(p) or open(p, newline='', errors='ignore').read()
            orig = s
            for func, idx, inner in param_fixes:
                if func not in s:
                    continue
                def fixcall(m):
                    global n_param
                    args = m.group(2)
                    # split top-level commas
                    parts, d, cur = [], 0, ''
                    for ch in args:
                        if ch in '(<[':
                            d += 1
                        elif ch in ')>]':
                            d -= 1
                        if ch == ',' and d == 0:
                            parts.append(cur)
                            cur = ''
                        else:
                            cur += ch
                    parts.append(cur)
                    if idx > len(parts):
                        return m.group(0)
                    a = parts[idx - 1]
                    pat = re.compile(r'((?:const\s+)?(?:struct\s+)?(?:[\w:]+::)?' + re.escape(inner) + r')\s*\*\s*\*')
                    if not pat.search(a) or '(' in a:
                        return m.group(0)
                    parts[idx - 1] = pat.sub(lambda q: f'Ptr32<{q.group(1).strip()}> *', a, count=1)
                    n_param += 1
                    return m.group(1) + ','.join(parts) + ')'
                # declarations/definitions only: name( type ... ) followed by ; or { or newline
                s = re.sub(r'(\b' + re.escape(func) + r'\s*\()((?:[^()]|\([^()]*\))*)\)(?=\s*(?:const)?\s*(?:;|\{|\n|$))', fixcall, s)
            if s != orig:
                files[p] = s

# ---- variable redeclarations (nearest declaration in the same file)
n_var = 0
for p, name, inner in var_fixes:
    s = files[p]
    pat = re.compile(r'(?<![\w<>])((?:const\s+)?(?:struct\s+)?(?:[\w:]+::)?' + re.escape(inner) + r')\s*\*\s*\*\s*(' + re.escape(name) + r')\b(?=\s*[;,=\)\[])')
    s2, k = pat.subn(lambda q: f'Ptr32<{q.group(1).strip()}> *{q.group(2)}', s)
    if k:
        files[p] = s2
        n_var += k

# ---- conditional operands
n_cond = 0
bylines = collections.defaultdict(set)
for p, ln, col in cond_fixes:
    bylines[p].add((ln, col))
for p, locs in bylines.items():
    s = files[p]
    for ln, col in sorted(locs, reverse=True):
        q = line_off(p, ln) + col - 1
        if s[q] != '?':
            continue
        # operand 2: from q+1 to matching ':'; operand 3: from ':' to end of expression
        d = 0
        j = q + 1
        while j < len(s):
            c = s[j]
            if c in '([{':
                d += 1
            elif c in ')]}':
                d -= 1
            elif c == '?' and d == 0:
                d += 100
            elif c == ':' and d == 0:
                break
            elif c == ':' and d >= 100:
                d -= 100
            j += 1
        k = j + 1
        d = 0
        while k < len(s):
            c = s[k]
            if c in '([{':
                d += 1
            elif c in ')]}':
                if d == 0:
                    break
                d -= 1
            elif c in ',;' and d == 0:
                break
            k += 1
        a2, a3 = s[q + 1:j], s[j + 1:k]
        if '+(' in a2[:3] or '+(' in a3[:3]:
            continue
        s = s[:q + 1] + ' +(' + a2.strip() + ') ' + ':' + ' +(' + a3.strip() + ')' + s[k:]
        n_cond += 1
    files[p] = s

n_wrap = 0
bycall = collections.defaultdict(list)
for p, ln, col, idx in call_wraps:
    bycall[p].append((ln, col, idx))
for p, items in bycall.items():
    s = files[p]
    for ln, col, idx in sorted(items, reverse=True):
        q = line_off(p, ln) + col - 1
        o = s.find('(', q)
        if o < 0:
            continue
        # split arguments
        d = 0; k = o + 1; starts = [o + 1]; end = None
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
            elif c == '"':
                k += 1
                while s[k] != '"':
                    k += 2 if s[k] == '\\' else 1
            k += 1
        if end is None or idx > len(starts):
            continue
        a0 = starts[idx - 1]
        a1 = (starts[idx] - 1) if idx < len(starts) else end
        arg = s[a0:a1]
        if 'bo1_pp(' in arg or not arg.strip().startswith('&'):
            continue
        lead = len(arg) - len(arg.lstrip())
        trail = len(arg) - len(arg.rstrip())
        core = arg.strip()
        s = s[:a0] + arg[:lead] + 'bo1_pp(' + core + ')' + (arg[len(arg) - trail:] if trail else '') + s[a1:]
        n_wrap += 1
    files[p] = s

for p, s in files.items():
    if os.path.exists(p) and open(p, newline='', errors='ignore').read() != s:
        if p.endswith('.h') and 'Ptr32<' in s and 'portable/ptr32.h' not in s:
            s = s.replace('#pragma once', '#pragma once\n#include <portable/ptr32.h>', 1)
        open(p, 'w', newline='').write(s)
print(f'call wraps {n_wrap}, params {n_param} (from {len(param_fixes)} candidates), vars {n_var}, conditionals {n_cond}')
