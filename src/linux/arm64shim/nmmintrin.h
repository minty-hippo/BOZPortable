#pragma once
// arm64 (Apple Silicon): x86 SSE intrinsics come from sse2neon
#include <sse2neon.h>
#undef __int64
#define __int64 long long
