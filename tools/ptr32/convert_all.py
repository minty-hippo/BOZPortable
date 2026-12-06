#!/usr/bin/env python3
"""Comprehensive Ptr32 conversion: every pointer member of the named structs becomes a 4-byte Ptr32<T>.

Input: a layout_audit.py report (structs whose x64 size != retail). For each struct definition in src/**/*.h the
data members that are pointers are rewritten:
    T *a;                    -> Ptr32<T> a;
    const char **names[4];   -> Ptr32<Ptr32<const char>> names[4];
    T *a, *b;                -> Ptr32<T> a; Ptr32<T> b;
    R (__cdecl *fn)(A, B);   -> Ptr32<R (A, B)> fn;
    T (*rows)[4];            -> Ptr32<T[4]> rows;
Members inside nested struct/union blocks are converted too (they are part of the layout); inline method bodies,
static members, typedefs and already-converted lines are left alone. Lines that make a struct differ for another
reason (size_t, long, vtables, std:: types) are reported, not changed.

Usage: python3 tools/ptr32/convert_all.py <audit report> [--dry]
"""
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
SKIP_DIRS = ('libs', 'linux', 'win32', 'tracy', 'steam', 'DW', 'groupvoice', 'jpeg', 'zlib', 'speex', 'portable',
             'CubeMapGenLib', 'nvapi', 'binklib')

ALL = False
DEF = re.compile(r'^([ \t]*)(?:template\s*<[^\n]*>\s*)?(?:struct|union|class)\s+(?:__declspec\((?:[^()]|\([^()]*\))*\)\s*)?([A-Za-z_]\w*)\s*(?::[^{;\n]*)?(?://[^\n]*)?\n\s*\{', re.M)
QUAL = r'(?:const|volatile|struct|union|enum|class|unsigned|signed|__unaligned)'
BASE_T = r'(?:' + QUAL + r'\s+)*[A-Za-z_][\w:]*(?:<[^;<>]*(?:<[^;<>]*>[^;<>]*)?>)?(?:\s+(?:const|volatile|int|__int8|__int16|__int32|__int64|char|short|long|double))*'
DECL = re.compile(r'^(\s*)(' + BASE_T + r')\s+((?:\s*\*+\s*(?:const\s+|volatile\s+)*)?[A-Za-z_]\w*\s*(?:\[[^\]]*\]\s*)*(?:,\s*(?:\*+\s*(?:const\s+)*)?[A-Za-z_]\w*\s*(?:\[[^\]]*\]\s*)*)*);\s*(//.*)?$')
FNPTR = re.compile(r'^(\s*)(' + BASE_T + r'\s*\**)\s*\(\s*(?:__cdecl|__stdcall|__fastcall|__thiscall|WINAPI|CALLBACK)?\s*\*\s*(?:const\s+)?([A-Za-z_]\w*)\s*((?:\[[^\]]*\])*)\s*\)\s*\((.*)\)\s*;\s*(//.*)?$')
ARRPTR = re.compile(r'^(\s*)(' + BASE_T + r')\s*\(\s*\*\s*([A-Za-z_]\w*)\s*\)\s*((?:\[[^\]]*\])+)\s*;\s*(//.*)?$')
NONPTR = re.compile(r'\b(size_t|uintptr_t|intptr_t|ptrdiff_t|long|virtual|std::|DWORD_PTR|ULONG_PTR|LONG_PTR|SIZE_T|HANDLE|HWND|HMODULE|SOCKET|jmp_buf|va_list)\b')


def headers():
    for dp, dn, fn in os.walk(os.path.join(ROOT, 'src')):
        rel = os.path.relpath(dp, os.path.join(ROOT, 'src')).split(os.sep)[0]
        if rel in SKIP_DIRS:
            dn[:] = []
            continue
        for f in fn:
            if f.endswith('.h'):
                yield os.path.join(dp, f)


def wrap(t, stars):
    t = re.sub(r'\s+', ' ', t.strip())
    for _ in range(stars):
        t = f'Ptr32<{t}>'
    return t


def convert_decl(m):
    ind, base, decls, comment = m.group(1), m.group(2), m.group(3), m.group(4) or ''
    if base.split()[-1] in ('return', 'delete', 'new', 'else', 'goto', 'case', 'typedef', 'using', 'friend', 'static', 'operator'):
        return None
    parts = [p.strip() for p in decls.split(',')]
    if not any('*' in p for p in parts):
        return None
    out = []
    for p in parts:
        dm = re.match(r'^((?:\*\s*(?:const\s+|volatile\s+)*)*)([A-Za-z_]\w*)\s*((?:\[[^\]]*\]\s*)*)$', p)
        if not dm:
            return None
        stars = dm.group(1).count('*')
        typ = wrap(base, stars) if stars else re.sub(r'\s+', ' ', base.strip())
        out.append(f'{typ} {dm.group(2)}{dm.group(3).strip()};')
    return ind + ' '.join(out) + ((' ' + comment) if comment else '')


def strip_cc(args):
    return re.sub(r'\b(__cdecl|__stdcall|__fastcall|__thiscall)\b\s*', '', args)


def convert_body(body, report, sname):
    lines = body.split('\n')
    stack = []  # 'agg' or 'code'
    prev = ''
    n = 0
    for k, ln in enumerate(lines):
        code = ln.split('//')[0]
        inagg = all(s == 'agg' for s in stack)
        if inagg and 'Ptr32<' not in code and not re.match(r'\s*(static|typedef|using|friend|template|#)\b', code):
            new = None
            m = FNPTR.match(ln)
            if m:
                ret = re.sub(r'\b(__cdecl|__stdcall|__fastcall|__thiscall)\b', '', m.group(2)).strip()
                new = f'{m.group(1)}Ptr32<{ret} ({strip_cc(m.group(5)).strip()})> {m.group(3)}{m.group(4)};' + (' ' + m.group(6) if m.group(6) else '')
            elif ARRPTR.match(ln):
                m = ARRPTR.match(ln)
                new = f'{m.group(1)}Ptr32<{re.sub(chr(92)+"s+"," ",m.group(2).strip())}{m.group(4)}> {m.group(3)};' + (' ' + m.group(5) if m.group(5) else '')
            elif '(' not in code:
                m = DECL.match(ln)
                if m:
                    new = convert_decl(m)
            if new is None and re.match(r'^\s*[A-Za-z_][\w:]*\s*<', code) and code.rstrip().endswith(';') and re.search(r'<[^<>()]*\*', code):
                # member of a template type with pointer arguments: X<T *, N> m;  ->  X<Ptr32<T>, N> m;
                t = ln
                for _ in range(3):
                    t = re.sub(r'([<,]\s*)((?:const\s+|struct\s+|unsigned\s+)*[A-Za-z_][\w:]*(?:\s+const)?)\s*\*\s*(?=[,>])', lambda mm: f'{mm.group(1)}Ptr32<{mm.group(2).strip()}>', t)
                new = t
            if new is not None and new != ln:
                lines[k] = new
                n += 1
            elif NONPTR.search(code) and ';' in code and '(' not in code:
                report.append(f'{sname}: {code.strip()}')
            elif re.search(r'\bvirtual\b', code):
                report.append(f'{sname}: {code.strip()}')
        # brace tracking
        for ch in code:
            if ch == '{':
                head = re.sub(r'__declspec\((?:[^()]|\([^()]*\))*\)|alignas\([^)]*\)', '', (prev + ' ' + code[:code.index('{')])).strip()
                isagg = bool(re.search(r'\b(struct|union|class|enum)\b[^;()]*$', head)) or head.endswith('=')
                stack.append('agg' if isagg and not head.endswith('=') else ('init' if head.endswith('=') else 'code'))
            elif ch == '}':
                if stack:
                    stack.pop()
        if code.strip():
            prev = code
    return '\n'.join(lines), n


def main():
    global ALL
    rep = sys.argv[1]
    dry = '--dry' in sys.argv
    ALL = '--all' in sys.argv
    names = set()
    for ln in open(rep).read().splitlines()[2:]:
        if ln.strip():
            names.add(ln.split()[0])
    total = 0
    files = 0
    report = []
    seen = set()
    for path in headers():
        src = open(path, newline='', errors='ignore').read()
        crlf = '\r\n' in src
        txt = src.replace('\r\n', '\n')
        edits = []
        for m in DEF.finditer(txt):
            if m.group(2) not in names and not ALL:
                continue
            start = m.end()
            depth = 1
            i = start
            while depth and i < len(txt):
                if txt[i] == '{':
                    depth += 1
                elif txt[i] == '}':
                    depth -= 1
                i += 1
            body = txt[start:i - 1]
            nb, n = convert_body(body, report, m.group(2))
            seen.add(m.group(2))
            if n:
                edits.append((start, i - 1, nb))
                total += n
        if edits:
            for s0, e0, nb in sorted(edits, reverse=True):
                txt = txt[:s0] + nb + txt[e0:]
            if '#include <portable/ptr32.h>' not in txt:
                if '#pragma once' in txt:
                    txt = txt.replace('#pragma once', '#pragma once\n#include <portable/ptr32.h>', 1)
                else:
                    txt = '#include <portable/ptr32.h>\n' + txt
            if crlf:
                txt = txt.replace('\n', '\r\n')
            if not dry:
                open(path, 'w', newline='').write(txt)
            files += 1
    print(f'converted {total} members in {files} headers; {len(names - seen)} named structs not found in headers')
    open('/tmp/convert_report.txt', 'w').write('\n'.join(sorted(set(report))) + '\n\nnot found:\n' + '\n'.join(sorted(names - seen)))


if __name__ == '__main__':
    main()
