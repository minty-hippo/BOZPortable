# 64-bit port (Windows x64, macOS, Linux x86_64)

## The model: Ptr32 arena

BO1 loads fastfiles **in place**: the zone stream is copied into memory and every pointer
inside an asset is a 4-byte slot that `DB_ConvertOffsetToPointer()` patches. Making the
structs 64-bit would desync the whole loader (446 of the 939 IDA-annotated structs visible
from `db_load.cpp` change size on x86_64).

So asset structs keep their retail 32-bit layout, and pointer fields become `Ptr32<T>`
(`src/portable/ptr32.h`):

| value                      | meaning                                                      |
|----------------------------|--------------------------------------------------------------|
| `0`                        | nullptr                                                      |
| `1 .. 0x7FFFFFFF`          | offset into a 2 GB reserved arena (`g_arenaBase + v`)        |
| `0x80000000 .. 0xFFFFFFFD` | index into an interned external-pointer table (rodata, driver objects, malloc) |
| `0xFFFFFFFE / 0xFFFFFFFF`  | loader sentinels (alias / follows), compared raw only        |

All engine `VirtualAlloc` traffic (PMem, Hunk, `Z_VirtualAlloc`) goes to the arena, via
`Lin_VirtualAlloc` on POSIX and `src/portable/win64_prefix.h` (force-included) on Windows x64.
This means arena pointers encode as plain offsets, and offset arithmetic keeps its 32-bit meaning.
It's the same idea as XenonRecomp/RexGlue's guest base.

On 32-bit builds `Ptr32<T>` is `T*`, so the x86 Windows and i686 Linux builds are unchanged.

### Macros and helpers (work in both modes)

* `PTR32_RAW(field)`: the 4-byte slot as `uint32_t&` (hashes, sentinels, punned counts)
* `PTR32_ENCODE(p)` / `PTR32_DECODE(v)`: what `(unsigned int)ptr` / `(T *)u32` meant on x86
* `+(expr)`: decays a `Ptr32` argument to `T*` for `printf`-style `...`
* `bo1_va(args)...`: the same for variadic-template forwarders

### Guard rails

* `src/database/db_layout_check.h`: 259 `static_assert`s that pin every in-place-loaded struct
  to its retail size. If one fails, the loader will desync.
* 64-bit builds compile with `-Werror=pointer-to-int-cast -Werror=int-to-pointer-cast -Werror=class-varargs`.
  A Ptr32 passed through `...` is a hard error, not silent garbage.
* `tools/ptr32_test`: arena/Ptr32 unit test (ASan/UBSan clean, multithreaded).

## What was converted this session

* **Fastfile assets**: 286 loader-reachable structs (plus `WeaponFullDef`), about 640 pointer fields → `Ptr32<T>`.
  0 asset structs change size on x86_64 now. `db_load.cpp`, `db_stream*.cpp` and `db_registry.cpp`
  compile clean on 64-bit.
* **GSC VM**: `VariableUnion`, `VariableStackBuffer::pos` and the parse-tree `sval_u` are Ptr32-shaped.
  Bytecode code positions and builtin function pointers are encoded and decoded, and
  `Scr_ReadUnsigned` reads 4 bytes again. `src/clientscript` has 0 truncation errors left (it had 85 files' worth).
* **Other**: expression evaluator, 117 dvar `current.integer`-as-string puns → `.string`, the `va_list`-as-`char*` bug,
  `operator new(unsigned int)`, x87 inline asm (`MSG_RoundFloatToInt`, `Sys_SnapVector`) → `lrint`,
  and cpuid → `__cpuid` on x64.

## Inventory (`python3 tools/ptr32/compile_check.py`)

| | before | now |
|---|---|---|
| pointer-truncation errors | 2277 | 1097 |
| layout `static_assert` failures | 96 | 65 |
| Ptr32-through-varargs | n/a | 0 (343 fixed) |

`tools/ptr32/inventory.txt` lists every remaining site. Most of what's left is in
`physics/` (381), `gfx_d3d/` (227) and `universal/` (142). **Do not run `fix_casts.py` blindly there.**
That code uses native arrays of 8-byte pointers with Hex-Rays byte offsets
(`*(unsigned int *)(*(unsigned int *)i + 348)`), so it needs typed rewrites:
`((rigid_body *)x)->m_partition_node` instead of `+348`.

Runtime structs that still change size (fine unless code hard-codes their offsets, as save games,
netfield tables and KB-derived images do): `playerState_s`, `gentity_s`, `gclient_s`, `centity_s`, `cg_s`,
`client_t`, `server_t`, `clientActive_t`, `actor_s`, `sentient_s`, the `gjk_*`/`phys_*` family, `jqBatch`, `XAnimTree_s`,
`SPSaveGame`/`MemoryFile`. Each has an existing `static_assert` naming it.

## Platforms

| target | layer | renderer | status |
|---|---|---|---|
| Windows x86 | win32/ (upstream) | D3D9 + June 2010 DXSDK | unchanged reference |
| Linux i686 | src/linux (SDL3) | DXVK-Native | boots `zombie_theater` |
| **Windows x64** | win32/ native + SDL3 audio, FFmpeg Bink, Steam/NvAPI stubs | native D3D9 (Windows SDK, no DXSDK) | CMake + CI added, not built yet |
| **macOS x86_64 / arm64** | src/linux (SDL3), `BO1Z_MACOS` | DXVK-Native → MoltenVK → Metal | CMake + CI added, not built yet |
| Linux x86_64 | src/linux | DXVK-Native | same code path as macOS |

### macOS renderer notes
DXVK doesn't officially target MoltenVK. Others have shipped SDL3 + DXVK-Native + MoltenVK
(Generals port, arm64, with about a dozen DXVK patches). DXVK-Sarek 1.14 added `d3d9.splitSamplerSlots`
for the D3D9 black screen on MoltenVK. Patches go in `tools/macos/dxvk-patches/` (the CI job applies them).
arm64 also needs `third_party/sse2neon/sse2neon.h`. CI downloads it, and locally you drop it in.

## Next steps, in order
1. Push and let CI's `build-windows-x64` / `build-macos` produce real compile logs (they're `continue-on-error`).
2. Linux x86_64 first runtime test (fastest loop, same POSIX layer as macOS): boot `zombie_theater` with
   `Ptr32_ExternalCount()` printed per map load. It should stay roughly flat between loads.
3. Typed rewrites in `physics/` and `gfx_d3d/` (see the inventory), then the runtime-struct offset asserts.
4. Windows x64: overlay via `imgui_impl_win32`, and wire `Lin_LobbyFrame()` into `win_main.cpp`'s frame loop.

## Comprehensive retail layout (2026-11-29)

The first pass converted only the fastfile asset structs. Every other engine struct kept native 8-byte pointers, so
674 structs had a different size or alignment on 64-bit. Decompiled code that still uses retail byte offsets or
strides into them (field tables, `(char *)p + N`, `((int *)p + N)`, `sizeof`-free allocations, qsort element sizes)
then read the wrong memory. The comprehensive pass makes every engine struct retail-sized again:

* `tools/ptr32/layout_audit.py` measures `sizeof`/`alignof` of every named struct in three ABIs without any target
  libc (values read back from `BO1_P<N>` template errors): retail = `i686-pc-windows-msvc` with `BO1_PTR32=0`,
  LP64 = `x86_64-linux-gnu` (same struct rules as macOS), LLP64 = `x86_64-pc-windows-msvc`. Result: 0 mismatches
  outside an explicit allow-list (`ALLOW_REASONS`: vtable classes, DemonWare/Steam online code, port-side structs,
  dvar enum string tables). `--header src/portable/retail_layout.h` writes static_asserts of all retail layouts;
  `src/portable/layout_check.cpp` (not in the default build) compiles them with `BO1_LAYOUT_STRICT`.
* `tools/ptr32/convert_all.py` rewrites pointer members of every struct (nested structs/unions and templates
  included): `T *` / `T **` / arrays / `T (*p)[N]` / function pointers / `X<T *, N>` template arguments -> `Ptr32<...>`.
* `tools/ptr32/fix_ptr32.py`, `fix_ptr32b.py`, `fix_varargs.py` fix the compile fallout from raw clang output
  (native `T **` locals/params/returns that alias Ptr32 storage become `Ptr32<T> *`; Ptr32 slots passed to `T **`
  in/out parameters go through `bo1_pp(&slot)`; ambiguous conditionals and varargs decay with `+()`).
  `tools/ptr32/field_offsets.py STRUCT` prints per-member offsets in the three ABIs.
* `long double` is `double` in engine code (MSVC: 8 bytes). On LP64 the `Interlocked*` shims treat `long` as the
  32-bit MSVC long, so a `(volatile long *)` cast on an `int` field stays 4 bytes wide.
* Pointer CAS/exchange on a Ptr32 slot: `bo1_cas_ptr(&slot, new, cmp)` / `bo1_xchg_ptr` (32-bit atomics on the
  encoded value). `_InterlockedCompareExchangePointer((void *volatile *)&slot, ...)` on a Ptr32 field swaps 8 bytes.
* D3D9 stub: COM methods reject `Ptr32<T> *` arguments, so every `Create*`/`Get*` that writes into a Ptr32 slot
  shows up in the compile check (fix: `bo1_pp(&slot)`).

### The pointer window (macOS compatible)

`Ptr32` values are offsets from one base, not absolute addresses, so nothing has to live below 4 GB (macOS on
Apple Silicon cannot map the low 4 GB). `Arena_Init` reserves the 3 GB arena right after the executable image when
the OS honours the address hint; the window base is then the image start, and globals, string literals, vtables and
functions encode as one subtraction (`[arena] window ... (image + arena)` in the log). If the hint is refused the
window is the arena alone and image pointers go through the interning table. Pointers outside the window (driver
objects, system libraries, thread stacks, `malloc`) are interned (`v >= 0xF0000000`); a per-thread cache in front of
the table keeps re-encodes of the same driver objects cheap. Interned entries are permanent (bounded by the number of
distinct addresses).

### Checks

`python3 tools/ptr32/compile_check.py` (64-bit) and `--alias` (32-bit path) report no errors beyond the baseline
stub-header noise. Windows-only TUs (`src/win32`) were compile-checked against mingw-w64 headers
(`x86_64-w64-windows-gnu`, LLP64); only Ptr32-related errors were looked at.
