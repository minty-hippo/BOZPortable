// Ptr32 arena + external-pointer table for the 64-bit builds. See ptr32.h.
#include "ptr32.h"

#if BO1_PTR32

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <mutex>
#include <unordered_map>
#include <map>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#undef VirtualAlloc
#undef VirtualFree
extern "C" IMAGE_DOS_HEADER __ImageBase;
#else
#include <sys/mman.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach-o/ldsyms.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#else
extern "C" char __executable_start[];
extern "C" char _end[];
#endif
#endif
#include <algorithm>

namespace bo1mem
{
    uint32_t Ptr32_EncodeExternalSlow(const void *p);
    uint8_t *g_ptrBase = nullptr;
    uint8_t *g_arenaBase = nullptr;
    void *const *g_ptr32Ext = nullptr;
    volatile uint32_t g_ptr32ExtCount = 0; // entries published in g_ptr32Ext (decode bounds)

    namespace
    {
        constexpr size_t GRANULE = 0x10000; // VirtualAlloc reservation granularity
        constexpr size_t PAGE = 0x1000;
        constexpr size_t EXT_RESERVE_ENTRIES = 64u * 1024u * 1024u; // 512 MB of address space, committed lazily

        // Function-local statics: Ptr32 members of global tables are encoded by other translation units' static
        // initializers, possibly before this file's globals would have been constructed.
        std::recursive_mutex &Lock() { static std::recursive_mutex *m = new std::recursive_mutex; return *m; }
        // Free address ranges inside the arena: offset -> size. Starts as [GRANULE, ARENA_BYTES).
        std::map<size_t, size_t> &FreeMap() { static auto *m = new std::map<size_t, size_t>; return *m; }
        // Live reservations: offset -> size (for MEM_RELEASE with size 0).
        std::map<size_t, size_t> &ReservedMap() { static auto *m = new std::map<size_t, size_t>; return *m; }
        std::unordered_map<const void *, uint32_t> &ExtIndex()
        {
            static auto *m = new std::unordered_map<const void *, uint32_t>;
            return *m;
        }
#define g_lock Lock()
#define g_free FreeMap()
#define g_reserved ReservedMap()
#define g_extIndex ExtIndex()
        size_t g_committed;     // zero-initialized (no constructor)
        void **g_ext;
        uint32_t g_extCount;
        size_t g_extCommittedBytes;
        bool g_coversImage;
        bool g_arenaFirst; // the window covers the image from the arena's start (the arena placed before the image)

#if !defined(_WIN32)
        size_t OsPageSize()
        {
            static const size_t s = (size_t)sysconf(_SC_PAGESIZE);
            return s;
        }
#endif

        bool OsReserve(void **out, size_t size)
        {
#if defined(_WIN32)
            *out = ::VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS);
            return *out != nullptr;
#else
            void *p = mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
            if (p == MAP_FAILED)
                return false;
            *out = p;
            return true;
#endif
        }

        bool OsCommit(void *p, size_t size)
        {
#if defined(_WIN32)
            return ::VirtualAlloc(p, size, MEM_COMMIT, PAGE_READWRITE) != nullptr;
#else
            // The OS page can be larger than the engine's 4 KB (16 KB on Apple Silicon): widen to whole OS pages.
            const uintptr_t pg = (uintptr_t)OsPageSize();
            const uintptr_t a = (uintptr_t)p & ~(pg - 1);
            const uintptr_t b = ((uintptr_t)p + size + pg - 1) & ~(pg - 1);
            if (mprotect((void *)a, b - a, PROT_READ | PROT_WRITE) == 0)
                return true;
            fprintf(stderr, "[arena] commit %p+%zu failed: %s\n", p, size, strerror(errno));
            return false;
#endif
        }

        void OsDecommit(void *p, size_t size)
        {
#if defined(_WIN32)
            ::VirtualFree(p, size, MEM_DECOMMIT);
#else
            // Drop the pages and make the range fault again, like MEM_DECOMMIT. Only whole OS pages inside the
            // range: an OS page larger than 4 KB can also hold live neighbouring data.
            const uintptr_t pg = (uintptr_t)OsPageSize();
            const uintptr_t a = ((uintptr_t)p + pg - 1) & ~(pg - 1);
            const uintptr_t b = ((uintptr_t)p + size) & ~(pg - 1);
            if (b <= a)
                return;
            mmap((void *)a, b - a, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE | MAP_FIXED, -1, 0);
#endif
        }

        size_t RoundUp(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }

        size_t ReserveRange(size_t size)
        {
            size = RoundUp(size, GRANULE);
            for (auto it = g_free.begin(); it != g_free.end(); ++it)
            {
                if (it->second >= size)
                {
                    const size_t off = it->first;
                    const size_t rest = it->second - size;
                    g_free.erase(it);
                    if (rest)
                        g_free[off + size] = rest;
                    g_reserved[off] = size;
                    return off;
                }
            }
            return 0;
        }

        void ReleaseRange(size_t off)
        {
            auto r = g_reserved.find(off);
            if (r == g_reserved.end())
                return;
            size_t size = r->second;
            g_reserved.erase(r);
            OsDecommit(g_arenaBase + off, size);
            // coalesce with neighbours
            auto next = g_free.lower_bound(off);
            if (next != g_free.end() && off + size == next->first)
            {
                size += next->second;
                next = g_free.erase(next);
            }
            if (next != g_free.begin())
            {
                auto prev = std::prev(next);
                if (prev->first + prev->second == off)
                {
                    prev->second += size;
                    return;
                }
            }
            g_free[off] = size;
        }

        // ---- tiny size-class allocator for Arena_Malloc ----
        struct alignas(16) BlockHeader
        {
            uint64_t size;  // usable bytes
            uint64_t klass; // size class index, or ~0 for large
        };
        constexpr int NUM_CLASSES = 13; // 16 .. 64K
        void *g_freeLists[NUM_CLASSES];

        int ClassFor(size_t n)
        {
            size_t s = 16;
            for (int c = 0; c < NUM_CLASSES; ++c, s <<= 1)
                if (n <= s)
                    return c;
            return -1;
        }
    }

    namespace
    {
        // The executable image: [start, end). Globals, literals and functions live here.
        void ImageRange(uintptr_t *start, uintptr_t *end)
        {
            *start = *end = 0;
#if defined(_WIN32)
            const uint8_t *b = (const uint8_t *)&__ImageBase;
            const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(b + ((const IMAGE_DOS_HEADER *)b)->e_lfanew);
            *start = (uintptr_t)b;
            *end = (uintptr_t)b + nt->OptionalHeader.SizeOfImage;
#elif defined(__APPLE__)
            const struct mach_header_64 *mh = &_mh_execute_header;
            const intptr_t slide = _dyld_get_image_vmaddr_slide(0);
            const struct load_command *lc = (const struct load_command *)(mh + 1);
            uintptr_t lo = UINTPTR_MAX, hi = 0;
            for (uint32_t i = 0; i < mh->ncmds; ++i, lc = (const struct load_command *)((const char *)lc + lc->cmdsize))
            {
                if (lc->cmd != LC_SEGMENT_64)
                    continue;
                const struct segment_command_64 *sc = (const struct segment_command_64 *)lc;
                if (!sc->initprot && !sc->maxprot)
                    continue; // __PAGEZERO
                lo = std::min<uintptr_t>(lo, sc->vmaddr + slide);
                hi = std::max<uintptr_t>(hi, sc->vmaddr + slide + sc->vmsize);
            }
            if (hi)
            {
                *start = lo;
                *end = hi;
            }
#else
            *start = (uintptr_t)__executable_start;
            *end = (uintptr_t)_end;
#endif
        }

        bool ReserveAt(uintptr_t hint, size_t size, void **out)
        {
#if defined(_WIN32)
            void *p = ::VirtualAlloc((void *)hint, size, MEM_RESERVE, PAGE_NOACCESS);
            if (p && (uintptr_t)p == hint)
            {
                *out = p;
                return true;
            }
            if (p)
                ::VirtualFree(p, 0, MEM_RELEASE);
            return false;
#elif defined(__APPLE__)
            // macOS treats an mmap address as a loose hint; ask the kernel for exactly this range (fails if any of it
            // is taken, never replaces a mapping)
            mach_vm_address_t addr = hint;
            if (mach_vm_allocate(mach_task_self(), &addr, size, VM_FLAGS_FIXED) != KERN_SUCCESS)
                return false;
            mprotect((void *)addr, size, PROT_NONE); // reserved; OsCommit makes pages usable
            *out = (void *)addr;
            return true;
#else
            void *p = mmap((void *)hint, size, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
            if (p == MAP_FAILED)
                return false;
            if ((uintptr_t)p == hint)
            {
                *out = p;
                return true;
            }
            munmap(p, size);
            return false;
#endif
        }
    }

    bool Arena_Init()
    {
        std::lock_guard<std::recursive_mutex> l(g_lock);
        if (g_arenaBase)
            return true;
        void *base = nullptr;
        uintptr_t imgStart, imgEnd;
        ImageRange(&imgStart, &imgEnd);
        // Try to put the arena right after the image (leaving 256 MB for a brk heap on Linux) so one window covers
        // both. Several hints, 64 MB apart, in case a shared library already sits there.
        if (imgStart && imgEnd > imgStart)
        {
#ifdef __APPLE__
            const uintptr_t kHintStep = 0x1000000; // 16 MB: macOS puts malloc regions right after the image
            const int kHints = 64;
            const uintptr_t kHintAlign = 0x1000000;
#else
            const uintptr_t kHintStep = 0x4000000;
            const int kHints = 16;
            const uintptr_t kHintAlign = 0x10000000;
#endif
#ifdef __APPLE__
            // Walk the address map after the image and take the first free gap that fits the arena inside the window.
            {
                mach_vm_address_t a = imgEnd;
                uintptr_t prevEnd = imgEnd;
                int logged = 0;
                for (int guard = 0; guard < 4096 && !base; ++guard)
                {
                    mach_vm_size_t sz = 0;
                    vm_region_basic_info_data_64_t info;
                    mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
                    mach_port_t obj = MACH_PORT_NULL;
                    const kern_return_t kr = mach_vm_region(mach_task_self(), &a, &sz, VM_REGION_BASIC_INFO_64,
                                                            (vm_region_info_t)&info, &cnt, &obj);
                    const uintptr_t gapEnd = kr == KERN_SUCCESS ? (uintptr_t)a : (uintptr_t)-1;
                    const uintptr_t start = RoundUp(prevEnd, kHintAlign);
                    if (start + ARENA_BYTES - imgStart > WINDOW_SIZE)
                    {
                        fprintf(stderr, "[arena] no gap after the image within the window (reached %p)\n", (void *)start);
                        break;
                    }
                    if (gapEnd > start && gapEnd - start >= ARENA_BYTES)
                    {
                        if (ReserveAt(start, ARENA_BYTES, &base))
                            g_coversImage = true;
                        else if (logged++ < 4)
                            fprintf(stderr, "[arena] gap at %p refused\n", (void *)start);
                    }
                    if (kr != KERN_SUCCESS)
                        break;
                    prevEnd = (uintptr_t)(a + sz);
                    a += sz;
                }
            }
#endif
            for (int i = 0; i < kHints && !base; ++i)
            {
                const uintptr_t hint = (RoundUp(imgEnd, kHintAlign) + (uintptr_t)i * kHintStep);
                if (hint + ARENA_BYTES - imgStart > WINDOW_SIZE)
                    break;
                if (ReserveAt(hint, ARENA_BYTES, &base))
                    g_coversImage = true;
            }
#if !defined(_WIN32) && !defined(__APPLE__)
            // else the arena before the image, the window starting at the arena: a large image (its zeroed data) and
            // the heap growing after it can leave no room after it within the window (the Steam Frame's SteamOS), and
            // then every pointer into the image's data was interned, a locked table lookup the renderer made thousands
            // of times a frame
            if (!base && imgEnd - imgStart < WINDOW_SIZE - ARENA_BYTES)
            {
                const uintptr_t lowest = imgEnd - WINDOW_SIZE; // (the window's end at the image's end)
                for (uintptr_t hint = (imgStart - ARENA_BYTES - kHintStep) & ~(kHintAlign - 1);
                     hint >= lowest && hint > kHintStep && !base; hint -= kHintStep)
                    if (ReserveAt(hint, ARENA_BYTES, &base))
                    {
                        g_coversImage = true;
                        g_arenaFirst = true;
                    }
            }
#endif
            if (!base)
                fprintf(stderr, "[arena] no room for the arena beside the image %p..%p within the window\n",
                        (void *)imgStart, (void *)imgEnd);
        }
        if (!base && !OsReserve(&base, ARENA_BYTES))
        {
            fprintf(stderr, "[arena] failed to reserve %u MB of address space\n", (unsigned)(ARENA_BYTES >> 20));
            return false;
        }
        g_arenaBase = (uint8_t *)base;
#if !defined(_WIN32)
        if (!g_coversImage || g_arenaFirst)
        {
            // The window starts at the arena here, not at the executable image as on Windows. Decompiled code that
            // reads through a stale or garbage Ptr32 with a small value (e.g. marking the menus of a map that was just
            // unloaded) lands in the window's first bytes: on Windows that is the image's (readable) header, here it was
            // unmapped and the game died with a bus error. Map the first 16 MB as read-only zeros and keep them out of
            // allocation, so such reads see zeros (NULL pointers) as they harmlessly see constant data on Windows.
            const size_t kLowGuard = 16u << 20;
            mprotect(g_arenaBase, kLowGuard, PROT_READ);
            g_free[kLowGuard] = ARENA_BYTES - kLowGuard;
        }
        else
#endif
        g_free[GRANULE] = ARENA_BYTES - GRANULE; // keep the first granule unused so offset 0 never names memory

        void *ext = nullptr;
        if (!OsReserve(&ext, EXT_RESERVE_ENTRIES * sizeof(void *)))
            return false;
        g_ext = (void **)ext;
        g_ptr32Ext = g_ext;
        // Publish the window base last: Ptr32_Encode's fast path tests it.
        g_ptrBase = g_coversImage && !g_arenaFirst ? (uint8_t *)imgStart : g_arenaBase;
        fprintf(stderr, "[arena] window %p (%s), arena %p..%p, image %p..%p\n", (void *)g_ptrBase,
            g_arenaFirst ? "arena + image" : g_coversImage ? "image + arena" : "arena only; image pointers are interned", (void *)g_arenaBase,
            (void *)(g_arenaBase + ARENA_BYTES), (void *)imgStart, (void *)imgEnd);
        return true;
    }

    bool Ptr32_WindowCoversImage() { return g_coversImage; }

    // Can 'size' bytes at p be read? (macOS: asks the kernel; elsewhere assumed.) For defensive checks on data that may
    // point into memory a fastfile unload already released.
    bool Mem_IsReadable(const void *p, size_t size)
    {
        if (!p)
            return false;
#if defined(__APPLE__)
        mach_vm_address_t a = (mach_vm_address_t)p;
        mach_vm_size_t sz = 0;
        vm_region_basic_info_data_64_t info;
        mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
        mach_port_t obj = MACH_PORT_NULL;
        if (mach_vm_region(mach_task_self(), &a, &sz, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &cnt, &obj) != KERN_SUCCESS)
            return false;
        if (a > (mach_vm_address_t)p || !(info.protection & VM_PROT_READ))
            return false;
        return (mach_vm_address_t)p + size <= a + sz || Mem_IsReadable((const char *)(a + sz), (mach_vm_address_t)p + size - (a + sz));
#else
        (void)size;
        return true;
#endif
    }

    namespace
    {
        // Per-thread direct-mapped cache in front of the interning table. Interned values are permanent, so a hit is
        // always valid. The renderer re-encodes the same driver objects (textures, buffers) every draw.
        struct ExtCacheEntry { const void *p; uint32_t v; };
        // (8192 entries, hashed multiplicatively: the renderer's thread encodes thousands of textures and buffers a
        // frame, and 512 slots thrashed, sending a fifth of its time to the locked table)
        constexpr size_t kExtSlots = 8192;
        thread_local ExtCacheEntry t_extCache[kExtSlots];
        inline size_t ExtSlot(const void *p)
        {
            return (size_t)(((uint64_t)(uintptr_t)p * 0x9E3779B97F4A7C15ull) >> 51) & (kExtSlots - 1);
        }
    }

    uint32_t Ptr32_EncodeExternal(const void *p)
    {
        ExtCacheEntry &ce = t_extCache[ExtSlot(p)];
        if (ce.p == p && ce.v)
            return ce.v;
        const uint32_t v = Ptr32_EncodeExternalSlow(p);
        if (v >= WINDOW_SIZE)
        {
            ce.p = p;
            ce.v = v;
        }
        return v;
    }

    uint32_t Ptr32_EncodeExternalSlow(const void *p)
    {
        std::lock_guard<std::recursive_mutex> l(g_lock);
        if (!g_arenaBase)
            Arena_Init();
        if (g_ptrBase)
        {
            const uintptr_t d = (uintptr_t)p - (uintptr_t)g_ptrBase;
            if (d && d < WINDOW_SIZE)
                return (uint32_t)d; // encoded before the window existed (static initializer)
        }
        auto it = g_extIndex.find(p);
        if (it != g_extIndex.end())
            return it->second;
        if (g_extCount >= EXT_MAX || g_extCount >= EXT_RESERVE_ENTRIES)
        {
            fprintf(stderr, "[arena] Ptr32 external table exhausted\n");
            abort();
        }
        const size_t need = RoundUp((g_extCount + 1) * sizeof(void *), PAGE);
        if (need > g_extCommittedBytes)
        {
            const size_t grow = RoundUp(need - g_extCommittedBytes, 0x40000);
            if (!OsCommit((uint8_t *)g_ext + g_extCommittedBytes, grow))
                abort();
            g_extCommittedBytes += grow;
        }
        g_ext[g_extCount] = const_cast<void *>(p);
        const uint32_t v = WINDOW_SIZE + g_extCount++;
        __atomic_store_n(&g_ptr32ExtCount, g_extCount, __ATOMIC_RELEASE);
        g_extIndex.emplace(p, v);
        return v;
    }

    uint32_t Ptr32_ExternalCount() { return g_extCount; }
    void Arena_Describe(char *buf, size_t size)
    {
        snprintf(buf, size, "[arena] window %p (%s), arena %p, %u external handles, %llu MB committed",
            (void *)g_ptrBase, g_coversImage ? "image + arena" : "arena only", (void *)g_arenaBase, g_extCount,
            (unsigned long long)(g_committed >> 20));
    }
    size_t Arena_Committed() { return g_committed; }

    // Win32 constants (kept numeric so this file builds without <windows.h> on POSIX).
    enum : uint32_t
    {
        kMemCommit = 0x1000,
        kMemReserve = 0x2000,
        kMemDecommit = 0x4000,
        kMemRelease = 0x8000,
    };

    void *Arena_VirtualAlloc(void *addr, size_t size, uint32_t type, uint32_t /*protect*/)
    {
        std::lock_guard<std::recursive_mutex> l(g_lock);
        if (!g_arenaBase && !Arena_Init())
            return nullptr;
        if (!size)
            return nullptr;
        uint8_t *p = (uint8_t *)addr;
        if (!p)
        {
            const size_t off = ReserveRange(size);
            if (!off)
                return nullptr;
            p = g_arenaBase + off;
        }
        else if (!InArena(p))
        {
            return nullptr;
        }
        if (type & kMemCommit)
        {
            uint8_t *start = (uint8_t *)((uintptr_t)p & ~(uintptr_t)(PAGE - 1));
            const size_t len = RoundUp((size_t)(p + size - start), PAGE);
            if (!OsCommit(start, len))
                return nullptr;
            g_committed += len;
        }
        return p;
    }

    int Arena_VirtualFree(void *addr, size_t size, uint32_t type)
    {
        std::lock_guard<std::recursive_mutex> l(g_lock);
        if (!InArena(addr))
        {
#if defined(_WIN32)
            return ::VirtualFree(addr, size, type) ? 1 : 0; // memory the OS/driver handed out directly
#else
            return 0;
#endif
        }
        const size_t off = (uint8_t *)addr - g_arenaBase;
        if (type & kMemRelease)
        {
            auto r = g_reserved.find(off);
            if (r != g_reserved.end())
                g_committed -= std::min(g_committed, r->second);
            ReleaseRange(off);
        }
        else if (type & kMemDecommit)
        {
            OsDecommit(addr, RoundUp(size, PAGE));
            g_committed -= std::min(g_committed, RoundUp(size, PAGE));
        }
        return 1;
    }

    void *Arena_Malloc(size_t n)
    {
        std::lock_guard<std::recursive_mutex> l(g_lock);
        const int c = ClassFor(n);
        BlockHeader *h;
        if (c >= 0)
        {
            const size_t sz = (size_t)16 << c;
            if (!g_freeLists[c])
            {
                // carve a 1 MB slab (or one block for the biggest classes)
                const size_t stride = sz + sizeof(BlockHeader);
                const size_t slab = std::max<size_t>(1u << 20, stride);
                uint8_t *mem = (uint8_t *)Arena_VirtualAlloc(nullptr, slab, kMemCommit | kMemReserve, 4);
                if (!mem)
                    return nullptr;
                for (size_t o = 0; o + stride <= slab; o += stride)
                {
                    BlockHeader *b = (BlockHeader *)(mem + o);
                    b->size = sz;
                    b->klass = (uint64_t)c;
                    *(void **)(b + 1) = g_freeLists[c];
                    g_freeLists[c] = b + 1;
                }
            }
            void *p = g_freeLists[c];
            g_freeLists[c] = *(void **)p;
            return p;
        }
        uint8_t *mem = (uint8_t *)Arena_VirtualAlloc(nullptr, n + sizeof(BlockHeader), kMemCommit | kMemReserve, 4);
        if (!mem)
            return nullptr;
        h = (BlockHeader *)mem;
        h->size = n;
        h->klass = ~0ull;
        return h + 1;
    }

    void Arena_Free(void *p)
    {
        if (!p)
            return;
        std::lock_guard<std::recursive_mutex> l(g_lock);
        BlockHeader *h = (BlockHeader *)p - 1;
        if (h->klass == ~0ull)
        {
            Arena_VirtualFree(h, 0, kMemRelease);
            return;
        }
        *(void **)p = g_freeLists[h->klass];
        g_freeLists[h->klass] = p;
    }
}

#endif // BO1_PTR32
