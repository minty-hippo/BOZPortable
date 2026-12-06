#pragma once
// arm64 (Apple Silicon): the few MMX intrinsics and MSVC builtins the engine uses that sse2neon does not provide.
#include <sse2neon.h>
#undef __int64
#define __int64 long long

static inline __m64 _mm_cvtsi32_si64(int a) { return vcreate_s64((uint64_t)(uint32_t)a); }
static inline __m64 _mm_setzero_si64(void) { return vdup_n_s64(0); }
static inline __m64 _m_punpcklbw(__m64 a, __m64 b)
{
    return vreinterpret_s64_u8(vzip1_u8(vreinterpret_u8_s64(a), vreinterpret_u8_s64(b)));
}
static inline __m64 _m_punpcklwd(__m64 a, __m64 b)
{
    return vreinterpret_s64_u16(vzip1_u16(vreinterpret_u16_s64(a), vreinterpret_u16_s64(b)));
}
static inline __m64 _m_packuswb(__m64 a, __m64 b)
{
    return vreinterpret_s64_u8(vqmovun_s16(vcombine_s16(vreinterpret_s16_s64(a), vreinterpret_s16_s64(b))));
}
static inline void _m_empty(void) {}
#define __rdtsc() _rdtsc()
#define _ReadWriteBarrier() __asm__ __volatile__("" ::: "memory")
