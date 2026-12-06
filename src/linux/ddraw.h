#pragma once
#include "compat.h"

typedef struct _DDSCAPS2 {
    uint32_t dwCaps;
    uint32_t dwCaps2;
    uint32_t dwCaps3;
    uint32_t dwCaps4;
} DDSCAPS2;

struct IDirectDraw7 {
    long QueryInterface(const void*, void**) { return -1; }
    unsigned long AddRef() { return 1; }
    unsigned long Release() { return 0; }
    long SetCooperativeLevel(HWND, uint32_t) { return 0; }
    long GetAvailableVidMem(DDSCAPS2*, uint32_t* total, uint32_t* free) {
        if (total) *total = 512u * 1024u * 1024u;
        if (free)  *free  = 512u * 1024u * 1024u;
        return 0;
    }
};

static const GUID IID_IDirectDraw7_val = { 0x15e65ec0, 0x3b9c, 0x11d2, { 0xb9, 0x2f, 0x00, 0x60, 0x97, 0x97, 0xea, 0x5b } };
#define IID_IDirectDraw7 (*reinterpret_cast<const _GUID*>(&IID_IDirectDraw7_val))
inline long DirectDrawCreateEx(const void*, void** lplpDD, const void*, void*) {
    if (lplpDD) *lplpDD = nullptr;
    return -1;
}
