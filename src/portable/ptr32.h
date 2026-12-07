#pragma once
// =============================================================================
// Ptr32<T> -- 32-bit "guest" pointers for the 64-bit (x86_64 / ARM64) builds.
//
// Why: BO1 fastfiles are loaded *in place*. The zone stream is read straight
// into memory and every pointer field inside an asset struct is a 4-byte slot
// that DB_ConvertOffsetToPointer() patches. On a 64-bit target those structs
// would grow (446 of the 939 IDA-annotated structs reachable from db_load
// change size), so the whole loader would desync.
//
// Instead of rewriting the loader into a Disk->Native translator, asset structs
// keep their exact 32-bit layout and pointer fields become Ptr32<T>: a 4-byte
// handle that decodes to a native pointer. Same model as XenonRecomp/RexGlue's
// guest-memory base: most data lives in one reserved "arena" and a handle is an
// offset into it.
//
// Encoding of the 32-bit value v:
//   0                       -> nullptr
//   1 .. ARENA_SIZE-1       -> g_arenaBase + v        (fast path, no table)
//   ARENA_SIZE .. 0xFFFFFFFD -> g_ptr32Ext[v - ARENA_SIZE]  (anything outside
//                              the arena: .rodata strings, driver objects,
//                              malloc'd memory). Interned + deduplicated.
//   0xFFFFFFFE / 0xFFFFFFFF -> loader sentinels (alias / inline follows). Only
//                              ever compared raw, never dereferenced.
//
// On 32-bit builds Ptr32<T> is just T* so the original Windows/Linux x86
// builds compile byte-for-byte the same as before.
// =============================================================================

#include <cstdint>
#include <cstddef>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

#ifndef BO1_PTR32 // -DBO1_PTR32=0/1 overrides (CI uses =0 on x86_64 to compile-check the alias path)
#if defined(_WIN64) || defined(__x86_64__) || defined(__aarch64__) || defined(_M_ARM64)
#define BO1_PTR32 1
#else
#define BO1_PTR32 0
#endif
#endif

#if !BO1_PTR32

template <class T> using Ptr32 = T *;
namespace bo1mem // 32-bit builds: every address is directly addressable
{
    inline bool InArena(const void *) { return true; }
    inline uint8_t *const g_arenaBase = nullptr;
}
#define PTR32_RAW(field) (*reinterpret_cast<uint32_t *>(&(field)))
#define PTR32_ENCODE(p) ((uint32_t)(uintptr_t)(p))
#define PTR32_DECODE(v) ((void *)(uintptr_t)(v))

#else

namespace bo1mem
{
    // One 32-bit window over the 64-bit address space. The window starts at the executable image when the arena
    // could be reserved right after it (then globals, string literals, vtables and functions encode as a plain
    // subtraction), otherwise at the arena itself. Values at or above WINDOW_SIZE index the external table.
    constexpr uint32_t WINDOW_SIZE = 0xF0000000u;      // 3.75 GB of directly addressable space
    constexpr size_t ARENA_BYTES = 0xC0000000u;        // 3 GB arena (engine heap: Z_Malloc, Hunk, VirtualAlloc)
    constexpr uint32_t ARENA_SIZE = WINDOW_SIZE;       // legacy name: first external value
    constexpr uint32_t SENTINEL_FOLLOWS = 0xFFFFFFFFu; // (T*)-1
    constexpr uint32_t SENTINEL_ALIAS = 0xFFFFFFFEu;   // (T*)-2
    constexpr uint32_t EXT_MAX = 0xFFFFFFFDu - WINDOW_SIZE;

    extern uint8_t *g_ptrBase;   // window base (image start or arena start)
    extern uint8_t *g_arenaBase; // arena start (inside the window)
    extern void *const *g_ptr32Ext;
    extern volatile uint32_t g_ptr32ExtCount;

    uint32_t Ptr32_EncodeExternal(const void *p); // interns p, thread-safe, initializes the window on first use

    inline uint32_t Ptr32_Encode(const void *p)
    {
        if (!p)
            return 0;
        const uintptr_t raw = (uintptr_t)p;
        if (raw >= UINTPTR_MAX - 1) // (T*)-1 / (T*)-2 written by decompiled loader code
            return (uint32_t)raw;
        const uintptr_t d = raw - (uintptr_t)g_ptrBase;
        if (g_ptrBase && d < WINDOW_SIZE && d)
            return (uint32_t)d;
        return Ptr32_EncodeExternal(p);
    }

    inline void *Ptr32_Decode(uint32_t v)
    {
        if (v < WINDOW_SIZE)
            return v ? g_ptrBase + v : nullptr;
        if (v >= SENTINEL_ALIAS) // decoding a sentinel is a loader bug; keep it recognisable
            return (void *)(intptr_t)(int32_t)v;
        // A handle past the table is garbage (an unset field: retail passed such values around harmlessly as
        // long as nobody dereferenced them). Decode it to a non-canonical address so only a real use faults.
        if (v - WINDOW_SIZE >= g_ptr32ExtCount)
            return (void *)(uintptr_t)(0xBAD0000000000000ull | v);
        return g_ptr32Ext[v - WINDOW_SIZE];
    }

    inline bool InArena(const void *p)
    {
        return g_arenaBase && (uintptr_t)p - (uintptr_t)g_arenaBase < ARENA_BYTES;
    }

    // Function pointers <-> void * (the external table and the window hold both).
    template <class T> inline const void *ToVoid(T *p) { return reinterpret_cast<const void *>(p); }
    template <class T> inline T *FromVoid(void *p) { return reinterpret_cast<T *>(p); }

    // Reserve the window/arena. Idempotent; also run lazily by the first encode (static initializers).
    bool Arena_Init();
    bool Mem_IsReadable(const void *p, size_t size);
    // VirtualAlloc-compatible commit/reserve inside the arena (MEM_COMMIT|MEM_RESERVE semantics).
    void *Arena_VirtualAlloc(void *addr, size_t size, uint32_t type, uint32_t protect);
    int Arena_VirtualFree(void *addr, size_t size, uint32_t type);
    // malloc-style allocation from the arena (used by Z_Malloc on 64-bit).
    void *Arena_Malloc(size_t size);
    void Arena_Free(void *p);
    size_t Arena_Committed();
    uint32_t Ptr32_ExternalCount();
    void Arena_Describe(char *buf, size_t size); // one line for the console log
    bool Ptr32_WindowCoversImage();
}

template <class T> struct Ptr32
{
    uint32_t v;

    Ptr32() = default;
#ifdef BO1_PTR32_VACHECK // compile-check only: makes passing a Ptr32 through '...' a hard error
    Ptr32(const Ptr32 &o) : v(o.v) {}
    Ptr32 &operator=(const Ptr32 &o) { v = o.v; return *this; }
#endif
    Ptr32(T *p) : v(bo1mem::Ptr32_Encode(bo1mem::ToVoid(p))) {}
    // allow Ptr32<const T> = Ptr32<T>
    template <class U> Ptr32(const Ptr32<U> &o) requires requires(U *u) { static_cast<T *>(u); } : v(o.v) {}

    template <class U> requires requires(U *u) { static_cast<T *>(u); }
    Ptr32 &operator=(const Ptr32<U> &o) { v = o.v; return *this; }
    Ptr32 &operator=(T *p) { v = bo1mem::Ptr32_Encode(bo1mem::ToVoid(p)); return *this; }

    T *get() const { return bo1mem::FromVoid<T>(bo1mem::Ptr32_Decode(v)); }
    explicit operator bool() const { return v != 0; }
    operator T *() const { return get(); }
    // C-style casts like (char *)asset->name or (unsigned __int8 *)varXModel->boneNames
    template <class U> explicit operator U *() const { return (U *)get(); }
    // (uintptr_t)/(size_t)ptr for hashing & sorting keeps native-address semantics.
    // (int)/(unsigned int)ptr stays a compile error on purpose: those are truncation sites.
    explicit operator uintptr_t() const { return (uintptr_t)get(); }
    explicit operator intptr_t() const { return (intptr_t)get(); }
    T *operator->() const { return get(); }

    Ptr32 &operator++() { *this = get() + 1; return *this; }
    Ptr32 operator++(int) { Ptr32 o = *this; *this = get() + 1; return o; }
    Ptr32 &operator--() { *this = get() - 1; return *this; }
    Ptr32 operator--(int) { Ptr32 o = *this; *this = get() - 1; return o; }
    Ptr32 &operator+=(ptrdiff_t n) { *this = get() + n; return *this; }
    Ptr32 &operator-=(ptrdiff_t n) { *this = get() - n; return *this; }

    uint32_t raw() const { return v; }
    void setRaw(uint32_t r) { v = r; }

    // Comparisons against raw pointers keep the loader's (T*)-1 / (T*)-2 checks working.
    // Templated so they beat the built-in T*==T* candidate (which needs a conversion on the Ptr32 side).
    template <class U> requires requires(U *u) { static_cast<const T *>(u); }
    friend bool operator==(const Ptr32 &a, U *b) { return a.get() == b; }
    template <class U> requires requires(U *u) { static_cast<const T *>(u); }
    friend bool operator!=(const Ptr32 &a, U *b) { return a.get() != b; }
    template <class U> requires requires(U *u) { static_cast<const T *>(u); }
    friend bool operator==(U *b, const Ptr32 &a) { return a.get() == b; }
    template <class U> requires requires(U *u) { static_cast<const T *>(u); }
    friend bool operator!=(U *b, const Ptr32 &a) { return a.get() != b; }
    friend bool operator==(const Ptr32 &a, const Ptr32 &b) { return a.v == b.v; }
    friend bool operator!=(const Ptr32 &a, const Ptr32 &b) { return a.v != b.v; }
    friend bool operator==(const Ptr32 &a, std::nullptr_t) { return a.v == 0; }
    friend bool operator!=(const Ptr32 &a, std::nullptr_t) { return a.v != 0; }
    // Ptr32<Base> vs Ptr32<Derived>: compare the decoded (adjusted) pointers
    template <class U> requires(!__is_same(T, U) && requires(T *a, U *b) { a == b; })
    bool operator==(const Ptr32<U> &b) const { return get() == b.get(); }
    template <class U> requires(!__is_same(T, U) && requires(T *a, U *b) { a == b; })
    bool operator!=(const Ptr32<U> &b) const { return get() != b.get(); }
};

// Ptr32<void> can't have operator-> / ++ on void; give it its own definition.
template <class T> requires(__is_same(T, void) || __is_same(T, const void) || __is_same(T, volatile void)) struct Ptr32<T>
{
    uint32_t v;
    Ptr32() = default;
#ifdef BO1_PTR32_VACHECK
    Ptr32(const Ptr32 &o) : v(o.v) {}
    Ptr32 &operator=(const Ptr32 &o) { v = o.v; return *this; }
#endif
    Ptr32(T *p) : v(bo1mem::Ptr32_Encode(p)) {}
    template <class U> Ptr32(const Ptr32<U> &o) : v(o.v) {}
    template <class U> Ptr32 &operator=(const Ptr32<U> &o) { v = o.v; return *this; }
    Ptr32 &operator=(T *p) { v = bo1mem::Ptr32_Encode(p); return *this; }
    T *get() const { return bo1mem::Ptr32_Decode(v); }
    explicit operator bool() const { return v != 0; }
    operator T *() const { return get(); }
    template <class U> explicit operator U *() const { return (U *)get(); }
    explicit operator uintptr_t() const { return (uintptr_t)get(); }
    explicit operator intptr_t() const { return (intptr_t)get(); }
    uint32_t raw() const { return v; }
    void setRaw(uint32_t r) { v = r; }
    friend bool operator==(const Ptr32 &a, const Ptr32 &b) { return a.v == b.v; }
    friend bool operator!=(const Ptr32 &a, const Ptr32 &b) { return a.v != b.v; }
    friend bool operator==(const Ptr32 &a, std::nullptr_t) { return a.v == 0; }
    friend bool operator!=(const Ptr32 &a, std::nullptr_t) { return a.v != 0; }
    template <class U> friend bool operator==(const Ptr32 &a, U *b) { return a.get() == (const volatile void *)b; }
    template <class U> friend bool operator!=(const Ptr32 &a, U *b) { return a.get() != (const volatile void *)b; }
    template <class U> friend bool operator==(U *b, const Ptr32 &a) { return a.get() == (const volatile void *)b; }
    template <class U> friend bool operator!=(U *b, const Ptr32 &a) { return a.get() != (const volatile void *)b; }
};

static_assert(sizeof(Ptr32<int>) == 4, "Ptr32 must stay 4 bytes");
static_assert(sizeof(Ptr32<void>) == 4, "Ptr32<void> must stay 4 bytes");
static_assert(__is_trivially_copyable(Ptr32<int>), "Ptr32 must be memcpy-able (fastfile in-place load)");

#define PTR32_RAW(field) ((field).v)
#define PTR32_ENCODE(p) (bo1mem::Ptr32_Encode(p))
#define PTR32_DECODE(v) (bo1mem::Ptr32_Decode(v))

#endif // BO1_PTR32

// Forward printf-style arguments, decaying Ptr32<T> to T* (variadic templates can't use the +(x) trick).
template <class T> inline T &&bo1_va(T &&x) { return static_cast<T &&>(x); }
#if BO1_PTR32
template <class T> inline T *bo1_va(const Ptr32<T> &p) { return p.get(); }
template <class T> inline T *bo1_va(Ptr32<T> &p) { return p.get(); }
#endif

// Atomic compare-exchange / exchange on a pointer slot that is either a native pointer or a Ptr32 (4-byte) slot.
// Decompiled code did these with _InterlockedCompareExchangePointer((void *volatile *)&slot, ...), which on a
// Ptr32 slot would swap 8 bytes. Returns the previous value as void *.
namespace bo1mem
{
    template <class S> struct IsPtr32 { static constexpr bool value = false; };
#if BO1_PTR32
    template <class T> struct IsPtr32<Ptr32<T>> { static constexpr bool value = true; };
#endif
}
template <class S, class A, class B> inline void *bo1_cas_ptr(S *slot, A newValue, B comparand)
{
#if BO1_PTR32
    if constexpr (bo1mem::IsPtr32<S>::value)
    {
        uint32_t expected = bo1mem::Ptr32_Encode((const void *)comparand);
        const uint32_t desired = bo1mem::Ptr32_Encode((const void *)newValue);
        __atomic_compare_exchange_n(&slot->v, &expected, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        return bo1mem::Ptr32_Decode(expected);
    }
    else
#endif
    {
#if defined(_MSC_VER) && !defined(__clang__)
        return _InterlockedCompareExchangePointer((void *volatile *)slot, (void *)newValue, (void *)comparand);
#else
        void *expected = (void *)comparand;
        __atomic_compare_exchange_n((void **)slot, &expected, (void *)newValue, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        return expected;
#endif
    }
}
template <class S, class A> inline void *bo1_xchg_ptr(S *slot, A newValue)
{
#if BO1_PTR32
    if constexpr (bo1mem::IsPtr32<S>::value)
        return bo1mem::Ptr32_Decode(__atomic_exchange_n(&slot->v, bo1mem::Ptr32_Encode((const void *)newValue), __ATOMIC_SEQ_CST));
    else
#endif
#if defined(_MSC_VER) && !defined(__clang__)
        return _InterlockedExchangePointer((void *volatile *)slot, (void *)newValue);
#else
        return __atomic_exchange_n((void **)slot, (void *)newValue, __ATOMIC_SEQ_CST);
#endif
}

// Pass a Ptr32 slot to a function that takes T ** as an in/out parameter (Com_Parse(&data), ...):
//   Com_Parse(bo1_pp(&s->ptr))
// The callee works on a native copy; it is written back to the slot at the end of the full expression.
// (The callee must not keep the T ** past the call.) On 32-bit builds bo1_pp(p) is just p.
#if BO1_PTR32
template <class T> struct Ptr32InOut
{
    Ptr32<T> *slot;
    T *tmp;
    explicit Ptr32InOut(Ptr32<T> *s) : slot(s), tmp(s->get()) {}
    Ptr32InOut(const Ptr32InOut &) = delete;
    ~Ptr32InOut() { *slot = tmp; }
    operator T **() { return &tmp; }
    template <class U> requires requires(T **t) { static_cast<U **>(t); } operator U **() { return &tmp; }
};
template <class T> inline Ptr32InOut<T> bo1_pp(Ptr32<T> *s) { return Ptr32InOut<T>(s); }
// (U **)&slot written by decompiled code (R_DebugAlloc((void **)&p->buf, ...), *(T **)&x = ...): on a Ptr32 slot
// that cast reads/writes 8 bytes. bo1_ppcast<U>(&slot) gives a U ** that works on a native copy and writes the
// slot back at the end of the full expression; on anything else it is the plain reinterpret_cast.
template <class U, class T> struct Ptr32InOutAs : Ptr32InOut<T>
{
    using Ptr32InOut<T>::Ptr32InOut;
    operator U **() { return (U **)(&this->tmp); }
    U *&operator*() { return *(U **)(&this->tmp); }
};
template <class U, class T> inline Ptr32InOutAs<U, T> bo1_ppcast(Ptr32<T> *s) { return Ptr32InOutAs<U, T>(s); }
template <class U, class T> inline Ptr32InOutAs<U, T> bo1_ppcast(const Ptr32<T> *s) { return Ptr32InOutAs<U, T>(const_cast<Ptr32<T> *>(s)); }
template <class U, class T> inline Ptr32InOutAs<U, T> bo1_ppcast(volatile Ptr32<T> *s) { return Ptr32InOutAs<U, T>(const_cast<Ptr32<T> *>(s)); }
#endif
template <class U, class S> inline U **bo1_ppcast(S *p) { return (U **)(p); }
// The raw 32 bits of a pointer-typed slot that the decompiled code uses as an integer (counts, sizes, flags
// stored in a field typed as a pointer). Never decode/encode those: a small int is not an address.
#if BO1_PTR32
template <class T> inline uint32_t &bo1_raw32(Ptr32<T> &p) { return p.v; }
#endif
template <class T> inline uint32_t &bo1_raw32(T *&p) { static_assert(sizeof(T *) == 4, "raw32 on a native 64-bit pointer"); return *reinterpret_cast<uint32_t *>(&p); }

// Pointer-typed field reached through a raw byte offset (field tables: base + pField->ofs). Struct pointer fields
// are 4-byte Ptr32 slots in every build that keeps retail layout, so view the bytes as Ptr32<T>, never as T *.
#if BO1_PTR32
template <class T> inline Ptr32<T> &bo1_fieldptr(void *p) { return *reinterpret_cast<Ptr32<T> *>(p); }
template <class T> inline const Ptr32<T> &bo1_fieldptr(const void *p) { return *reinterpret_cast<const Ptr32<T> *>(p); }
#else
template <class T> inline T *&bo1_fieldptr(void *p) { return *reinterpret_cast<T **>(p); }
template <class T> inline T *const &bo1_fieldptr(const void *p) { return *reinterpret_cast<T *const *>(p); }
#endif
template <class T> inline T *bo1_pp(T *p) { return p; }
