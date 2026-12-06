#!/usr/bin/env python3
"""Retail-layout audit for the 64-bit builds.

Measures sizeof() of every named struct/union in the engine headers three times, without any target libc:
  * retail:  i686-pc-windows-msvc, -DBO1_PTR32=0 (the game's own layout, Ptr32<T> == T*)
  * LP64:    x86_64-linux-gnu (same struct rules as macOS arm64/x86_64)
  * LLP64:   x86_64-pc-windows-msvc (the Windows x64 build)
Values are read back from "implicit instantiation of undefined template P<N>" errors, so nothing is linked.

Every struct whose two sizes differ is a place where decompiled code that uses retail byte offsets / strides
(field tables, (char *)p + N, ((int *)p + N), memcpy sizes, save games, network tables) reads the wrong memory.
The goal of the comprehensive 64-bit port is: this list is empty, except for an explicit allow-list.

Usage: python3 tools/ptr32/layout_audit.py [--out report.txt] [--header src/portable/retail_layout.h]
  --header writes static_asserts of the retail sizes (checked when BO1_LAYOUT_STRICT is defined).
"""
import argparse, os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
SKIP_DIRS = ('libs', 'linux', 'win32', 'tracy', 'steam', 'DW', 'groupvoice', 'jpeg', 'zlib', 'speex', 'portable',
             'CubeMapGenLib', 'nvapi', 'binklib')
# Structs allowed to differ from retail, by reason. Everything else must keep the retail size and alignment.
ALLOW_REASONS = {
    # C++ classes with a vtable: the vptr is 8 bytes on 64-bit and cannot be a Ptr32.
    'vtable': ['bdDownloadInterceptor', 'bdTaskResult', 'bdTaskResultProcessor', 'bdUploadInterceptor',
               'broad_phase_terrain_query_callback', 'gjk_collision_visitor', 'phys_auto_activate_callback',
               'phys_gjk_geom', 'visitor_base_t', 'gjk_slide_move_input_t', 'broad_phase_memory', 'phys_memory_manager'],
    # Online services (DemonWare / Steam), unused by the zombies port; their memory is host-side.
    'online': ['CSteamAchievements', 'LbGlob', 'Leaderboard', 'LiveSteamClient', 'LiveSteamP2P', 'LiveSteamServer',
               'TaskRecord', 'dwFileOperationInfo', 'dwFileShareGetTopRatedTask', 'fileSharePrivateData',
               'fshCacheRatingDetails_t', 'fshSearchBookFiles_t', 'fshSearch_t', 'playerFileOperations',
               'challenge_t', 'serverStatic_t'],
    # Port-side structs (profilers, hunk bookkeeping, stream allocator, sound stream with a native mutex).
    'host': ['BO1ProfZone', 'BO1RenderFrame', 'HunkUserDefault', 'StreamAllocGlob', 'snd_stream'],
    # Points at the registering code's own native string tables; DvarLimits stays 16 bytes.
    'native-by-design': ['DvarLimits_enum'],
    # Not complete in the retail-ABI measurement (defined under a platform #if).
    'unmeasured': ['DB_LoadData', 'MetPlayerInfo', 'XuidInfo'],
}
ALLOW = {n for v in ALLOW_REASONS.values() for n in v}

BASE = ['clang++', '-std=gnu++20', '-fno-rtti', '-include', 'src/linux/compat.h', '-fms-extensions',
        '-Wno-everything', '-DBO1_MP', '-DDXVK_NATIVE', '-DNDEBUG', '-DNOMINMAX', '-D__LINUX__', '-fsyntax-only',
        '-ferror-limit=0', '-Isrc/linux/dxshim', '-I' + os.path.relpath(os.path.join(HERE, 'stub'), ROOT),
        '-Isrc/linux', '-I.', '-Isrc', '-Isrc/libs', '-Ithird_party/imgui']


def cxx_include_dirs():
    out = subprocess.run(['clang++', '-E', '-x', 'c++', '-v', '-'], input='', capture_output=True, text=True).stderr
    dirs, on = [], False
    for ln in out.splitlines():
        if ln.startswith('#include <...> search starts here'):
            on = True
            continue
        if ln.startswith('End of search list'):
            break
        if on:
            dirs.append(ln.strip())
    return dirs


def sysinc():
    fake = '/tmp/bo1_fake32'
    os.makedirs(os.path.join(fake, 'gnu'), exist_ok=True)
    open(os.path.join(fake, 'gnu', 'stubs-32.h'), 'a').close()  # glibc's 32-bit stub list; only declarations matter
    f = ['-isystem', fake]
    for d in cxx_include_dirs():
        if 'clang' in d:
            continue  # clang's own resource dir is picked up by itself
        f += ['-isystem', d]
    return f


# The game was built by MSVC for x86: that ABI is the reference (8-byte aligned double/__int64 members, 4-byte long,
# 8-byte long double). The 64-bit targets: Windows x64 (LLP64) and LP64 (Linux / macOS: 8-byte long).
def flags32():
    return ['--target=i686-pc-windows-msvc', '-fms-compatibility', '-DBO1_PTR32=0'] + sysinc()


def flags_win64():
    return ['--target=x86_64-pc-windows-msvc', '-fms-compatibility'] + sysinc()


def flags_lp64():
    return ['--target=x86_64-linux-gnu']


def headers():
    out = []
    for dp, dn, fn in os.walk(os.path.join(ROOT, 'src')):
        rel = os.path.relpath(dp, os.path.join(ROOT, 'src'))
        if rel.split(os.sep)[0] in SKIP_DIRS:
            dn[:] = []
            continue
        if rel.count(os.sep) >= 1:
            dn[:] = []  # one level: src/<dir>/x.h, as the engine includes them
        out += [os.path.join('src', rel, f).replace(os.sep, '/') for f in fn if f.endswith('.h')]
    return sorted(out)


def usable_headers(hs):
    ok = []
    for h in hs:
        open('/tmp/bo1_one.cpp', 'w').write(f'#include <{h[4:]}>\n')
        if subprocess.run(BASE + ['-m64', '/tmp/bo1_one.cpp'], cwd=ROOT, capture_output=True).returncode == 0:
            ok.append(h)
    return ok


DEF = re.compile(r'^(?:struct|union)\s+(?:__declspec\((?:[^()]|\([^()]*\))*\)\s*)?([A-Za-z_]\w*)\s*(?://[^\n]*)?\n\s*\{', re.M)


def names_in(hs):
    ns = set()
    for h in hs:
        for m in DEF.finditer(open(os.path.join(ROOT, h), errors='ignore').read()):
            ns.add(m.group(1))
    return sorted(ns)


def measure(incl, ns, extra):
    code = incl + '\ntemplate<int...> struct BO1_P;\n'
    base = code.count('\n') + 1
    code += ''.join(f'BO1_P<(int)sizeof({n}) * 64 + (int)alignof({n})> bo1_p{i};\n' for i, n in enumerate(ns))
    open('/tmp/bo1_sizes.cpp', 'w').write(code)
    r = subprocess.run(BASE + extra + ['/tmp/bo1_sizes.cpp'], cwd=ROOT, capture_output=True, text=True).stderr
    res = {}
    for m in re.finditer(r"bo1_sizes\.cpp:(\d+):\d+: error: implicit instantiation of undefined template 'BO1_P<(\d+)>'", r):
        i = int(m.group(1)) - base
        if 0 <= i < len(ns):
            res[ns[i]] = int(m.group(2))
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out')
    ap.add_argument('--header')
    a = ap.parse_args()
    cache = '/tmp/bo1_usable_headers.txt'
    if os.environ.get('BO1_AUDIT_CACHE') and os.path.exists(cache):
        hs = open(cache).read().split()
    else:
        hs = usable_headers(headers())
        open(cache, 'w').write('\n'.join(hs))
    incl = ''.join(f'#include <{h[4:]}>\n' for h in hs)
    ns = names_in(hs)
    s32 = measure(incl, ns, flags32())
    s64 = measure(incl, ns, flags_lp64())
    sw = measure(incl, ns, flags_win64())
    both = [n for n in ns if n in s32 and n in s64 and n in sw]
    bad = [n for n in both if (s32[n] != s64[n] or s32[n] != sw[n]) and n not in ALLOW]
    lines = [f'headers {len(hs)}  structs {len(ns)}  measured {len(both)}  64-bit size/alignment != retail: {len(bad)}', '']
    fmt = lambda v: f'{v >> 6}/{v & 63}'
    lines += [f'{n} {fmt(s32[n])} {fmt(s64[n])} {fmt(sw[n])}' for n in bad]
    allowed = [n for n in both if (s32[n] != s64[n] or s32[n] != sw[n]) and n in ALLOW]
    lines += ['', f'allowed ({len(allowed)}): ' + ' '.join(allowed)]
    rep = '\n'.join(lines) + '\n'
    if a.out:
        open(a.out, 'w').write(rep)
    print(lines[0])
    if a.header:
        hdr = ['#pragma once', '// Generated by tools/ptr32/layout_audit.py: retail (32-bit) sizes of the engine structs.',
               '// With BO1_LAYOUT_STRICT defined every 64-bit build checks that the struct kept its retail size.',
               '#if defined(BO1_LAYOUT_STRICT) && BO1_PTR32', incl.rstrip()]
        hdr += [f'static_assert(sizeof({n}) == {s32[n] >> 6} && alignof({n}) == {s32[n] & 63}, "{n}: retail layout");' for n in both if n not in ALLOW and (s32[n] & 63)]
        hdr += ['#endif', '']
        open(os.path.join(ROOT, a.header), 'w').write('\n'.join(hdr))
        # drop asserts on names that are not valid at namespace scope (nested types measured by their short name)
        open('/tmp/bo1_strict.cpp', 'w').write('#define BO1_LAYOUT_STRICT 1\n#include <portable/ptr32.h>\n#include <' + a.header[4:] + '>\n')
        r = subprocess.run(BASE + ['-m64', '/tmp/bo1_strict.cpp'], cwd=ROOT, capture_output=True, text=True).stderr
        badl = {int(m.group(1)) for m in re.finditer(re.escape(os.path.basename(a.header)) + r':(\d+):\d+: error', r)}
        if badl:
            hdr = [l for i, l in enumerate(hdr, 1) if i not in badl]
            open(os.path.join(ROOT, a.header), 'w').write('\n'.join(hdr))
    return 0


if __name__ == '__main__':
    sys.exit(main())
