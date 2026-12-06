// Host unit test for Ptr32 + arena. Build: c++ -std=c++20 -I../../src ptr32_test.cpp ../../src/portable/arena.cpp
#include "portable/ptr32.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

struct XString { Ptr32<const char> name; int count; Ptr32<Ptr32<int>> table; Ptr32<int> arr[3]; };
static_assert(sizeof(XString) == 4 + 4 + 4 + 12, "layout must match 32-bit");

int main()
{
    using namespace bo1mem;
    assert(Arena_Init());
    // arena-resident memory encodes as an offset
    uint8_t *blk = (uint8_t *)Arena_VirtualAlloc(nullptr, 1 << 20, 0x1000, 4);
    assert(blk && InArena(blk));
    XString *x = (XString *)blk;
    memset(x, 0, sizeof(*x));
    assert(x->name == nullptr && !x->name);
    char *s = (char *)(blk + 64);
    strcpy(s, "zombie_theater");
    x->name = s;
    assert(x->name.raw() == (uint32_t)(s - (char *)g_arenaBase));
    assert(strcmp(x->name, "zombie_theater") == 0);
    // external pointers are interned and deduplicated
    static const char *lit = "default";
    x->name = lit;
    uint32_t r = x->name.raw();
    assert(r >= ARENA_SIZE);
    x->name = lit;
    assert(x->name.raw() == r && x->name.get() == lit);
    // loader sentinels survive raw round trips and compare against (T*)-1/-2
    x->name.setRaw(0xFFFFFFFF);
    assert(x->name == (const char *)-1);
    x->name.setRaw(0xFFFFFFFE);
    assert(x->name == (const char *)-2 && x->name != (const char *)-1);
    // pointer-to-pointer, arithmetic, indexing
    Ptr32<int> *slots = (Ptr32<int> *)(blk + 256);
    int *vals = (int *)(blk + 512);
    for (int i = 0; i < 4; ++i) { vals[i] = i * 10; slots[i] = &vals[i]; }
    x->table = slots;
    assert(*x->table[2] == 20);
    Ptr32<int> it = vals;
    ++it; it += 2;
    assert(*it == 30 && it - vals == 3);
    assert((char *)x->table == (char *)slots);
    // in-place "fastfile" patch: write a raw offset like DB_ConvertOffsetToPointer does
    *(uint32_t *)&x->arr[1] = PTR32_ENCODE(&vals[1]);
    assert(x->arr[1][0] == 10);
    // malloc + threads hammering the external table
    std::vector<std::thread> th;
    static int ext[4096];
    for (int t = 0; t < 4; ++t)
        th.emplace_back([t] {
            for (int i = 0; i < 4096; ++i) {
                Ptr32<int> p = &ext[i];
                assert(p.get() == &ext[i]);
                void *m = Arena_Malloc(16 + (i * 37 + t) % 9000);
                assert(InArena(m));
                Arena_Free(m);
            }
        });
    for (auto &t : th) t.join();
    void *big = Arena_Malloc(5 << 20);
    assert(InArena(big)); memset(big, 0xAB, 5 << 20); Arena_Free(big);
    printf("ptr32 ok: ext=%u committed=%zu KB\n", Ptr32_ExternalCount(), Arena_Committed() >> 10);
    return 0;
}
