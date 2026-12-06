#pragma once
#include <x86intrin.h>
#include <cstdint>

#ifndef __debugbreak
#define __debugbreak() __builtin_trap()
#endif

template <typename T>
inline unsigned char Lin_BitScanReverse(T* index, uint32_t mask) {
    if (mask == 0) return 0;
    *index = static_cast<T>(31 - __builtin_clz(mask));
    return 1;
}
template <typename T>
inline unsigned char Lin_BitScanForward(T* index, uint32_t mask) {
    if (mask == 0) return 0;
    *index = static_cast<T>(__builtin_ctz(mask));
    return 1;
}
#define _BitScanReverse Lin_BitScanReverse
#define _BitScanForward Lin_BitScanForward
