#!/usr/bin/env python3
"""64-bit syntax-only pass over the engine with stub Win32/D3D9 headers.

No SDKs needed: tools/ptr32/stub provides just enough LLP64-sized types for clang
to reach engine code. The point is the 64-bit inventory, not a link:

  * -Werror=pointer-to-int-cast / int-to-pointer-cast  -> truncation sites
  * -Werror=class-varargs                               -> Ptr32 passed through printf-style '...'
  * static_assert(sizeof(...))                          -> structs whose layout changed

Usage: python3 tools/ptr32/compile_check.py [--jobs N] [--summary out.txt] [--alias] [files...]
  --alias   compile with -DBO1_PTR32=0 (Ptr32<T> == T*), i.e. check the 32-bit code path still parses
"""
import argparse, collections, concurrent.futures as cf, os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))


def sources():
    txt = open(os.path.join(ROOT, 'cmake_files.cmake')).read()
    out = []
    for m in re.finditer(r'\$\{(SRC_DIR|TL_DIR|DW_DIR)\}/([^" \n]+\.(?:cpp|c))', txt):
        base = {'SRC_DIR': 'src', 'TL_DIR': 'tl', 'DW_DIR': 'DemonWare'}[m.group(1)]
        p = f'{base}/{m.group(2)}'
        if re.search(r'/(win32|nvapi|binklib)/|snd_driver_xaudio2', p):
            continue
        out.append(p)
    out += [f'src/linux/{f}' for f in sorted(os.listdir(os.path.join(ROOT, 'src/linux'))) if f.endswith('.cpp')]
    out.append('src/portable/arena.cpp')
    return sorted(set(out))


def flags(alias):
    inc = ['src/linux/dxshim', os.path.relpath(os.path.join(HERE, 'stub'), ROOT), 'src/linux', '.', 'src', 'src/libs',
           'src/libs/libtomcrypt-1.17/src/headers', 'src/libs/libtommath-1.0', 'third_party/imgui', 'third_party/imgui/backends']
    f = ['-m64', '-fsyntax-only', '-ferror-limit=0', '-fno-strict-aliasing', '-fms-extensions', '-Wno-everything',
         '-Werror=pointer-to-int-cast', '-Werror=int-to-pointer-cast', '-Werror=class-varargs',
         '-DBO1_MP', '-DDXVK_NATIVE', '-DNDEBUG', '-DNOMINMAX', '-D__LINUX__'] + ['-I' + i for i in inc]
    if alias:
        f.append('-DBO1_PTR32=0')
    if os.environ.get('BO1_VACHECK'):
        f += ['-DBO1_PTR32_VACHECK', '-Werror=format']
    return f


def check(path, alias):
    if path.endswith('.c'):
        cmd = ['clang', '-x', 'c'] + [x for x in flags(alias) if not x.startswith('-Werror=class')] + [path]
    else:
        cmd = ['clang++', '-std=gnu++20', '-fno-rtti', '-include', 'src/linux/compat.h'] + flags(alias) + [path]
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    return path, r.stderr


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 2)
    ap.add_argument('--summary')
    ap.add_argument('--alias', action='store_true')
    ap.add_argument('files', nargs='*')
    a = ap.parse_args()
    subprocess.run([sys.executable, os.path.join(HERE, 'gen_d3d9_stub.py')], check=True, capture_output=True)
    files = a.files or sources()
    errs = set()
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        for path, log in ex.map(lambda p: check(p, a.alias), files):
            for line in log.splitlines():
                m = re.match(r'^(\S+?):(\d+):\d+: error: (.*)$', line)
                if m:
                    errs.add((os.path.relpath(m.group(1), ROOT) if m.group(1).startswith('/') else m.group(1), int(m.group(2)), m.group(3)))
    cats = collections.Counter()
    for _, _, msg in errs:
        if 'pointer-to-int' in msg or 'int-to-pointer' in msg or 'int-to-void' in msg or 'void-pointer-to-int' in msg:
            cats['pointer truncation'] += 1
        elif 'class-varargs' in msg:
            cats['Ptr32 through varargs'] += 1
        elif 'static assertion' in msg:
            cats['layout static_assert'] += 1
        elif '_D3D' in msg or 'D3D' in msg:
            cats['stub-header noise (D3D)'] += 1
        else:
            cats['other'] += 1
    lines = [f'{n:6d}  {c}' for c, n in cats.most_common()]
    perdir = collections.Counter('/'.join(f.split('/')[:2]) for f, _, m in errs if 'pointer' in m or 'static assertion' in m)
    lines += ['', 'by directory (truncation + layout):'] + [f'{n:6d}  {d}' for d, n in perdir.most_common()]
    lines += ['', 'all errors:'] + [f'{f}:{l}: {m}' for f, l, m in sorted(errs)]
    out = '\n'.join(lines) + '\n'
    if a.summary:
        open(a.summary, 'w').write(out)
    print('\n'.join(lines[:40]))


if __name__ == '__main__':
    main()
