#pragma once
// Force-included (/FI) into every Windows x64 translation unit.
//
// Pulls in <windows.h> first, then redirects the engine's VirtualAlloc/VirtualFree into the
// Ptr32 arena so PMem, Hunk and Z_VirtualAlloc memory encodes as plain 32-bit offsets.
// arena.cpp #undefs these to reach the real OS calls.
#if defined(_WIN64) && defined(__cplusplus)

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef __cplusplus
#include <algorithm>
#endif
#include <winsock2.h> // before windows.h, or winsock.h wins and win_net.cpp breaks
#include <windows.h>
#include <portable/ptr32.h>

#define VirtualAlloc(a, s, t, p) ::bo1mem::Arena_VirtualAlloc((a), (s), (uint32_t)(t), (uint32_t)(p))
#define VirtualFree(a, s, t) ::bo1mem::Arena_VirtualFree((a), (s), (uint32_t)(t))

#endif
#ifdef __cplusplus
#include <algorithm>
#endif
