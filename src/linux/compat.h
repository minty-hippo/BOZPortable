#pragma once

#if !defined(_WIN32)

#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <cmath>
#include <math.h>
#include <cfloat>
#include <cctype>
#include <climits>
#include <cwchar>
#include <csetjmp>
#include <cstdarg>
#include <cerrno>
#include <unistd.h>
#include <pthread.h>
#if defined(__linux__)
#include <sched.h>
#endif
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <fcntl.h>
#if defined(__x86_64__) || defined(__i386__)
#include <x86intrin.h>
#elif defined(__aarch64__)
// Apple Silicon / ARM64 Linux: SSE intrinsics are provided by sse2neon (third_party/sse2neon).
#if __has_include(<sse2neon.h>)
// sse2neon (plus the MMX bits it lacks); it #defines __int64 as int64_t, which breaks the engine's "unsigned __int64"
#include "arm64shim/bo1_mmx_neon.h"
#else
#error "ARM64 build needs third_party/sse2neon/sse2neon.h (https://github.com/DLTcollab/sse2neon)"
#endif
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include <portable/ptr32.h>

// Pull in DXVK-Native's minimal Win32/COM definitions first
#include <windows.h>

#ifdef __cplusplus
#include <new>       // placement new (DemonWare containers, physics pools)
#include <algorithm> // std::min / std::max (pulled in by glibc headers on Linux, not by libc++)
#endif
#ifndef INVALID_FILE_ATTRIBUTES
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#endif
#ifndef EXCEPTION_CONTINUE_SEARCH
#define EXCEPTION_CONTINUE_SEARCH 0
#endif
#ifndef EXCEPTION_EXECUTE_HANDLER
#define EXCEPTION_EXECUTE_HANDLER 1
#endif

#if defined(__APPLE__)
// macOS has no separate LFS (*64) API: off_t is always 64-bit
#define stat64 stat
#define fstat64 fstat
#define lstat64 lstat
#define dirent64 dirent
#define readdir64 readdir
#define off64_t off_t
#define lseek64 lseek
#define open64 open
#define fopen64 fopen
#define ftello64 ftello
#define fseeko64 fseeko
#endif

// ----- Calling conventions & MSVC qualifiers -----
#ifndef __cdecl
#define __cdecl
#endif
#ifndef __stdcall
#define __stdcall
#endif
#ifndef __fastcall
#define __fastcall
#endif
#ifndef __thiscall
#define __thiscall
#endif
#ifndef __forceinline
#define __forceinline inline __attribute__((always_inline))
#endif
#ifndef __declspec
#if !defined(__clang__)
#define __declspec(x)
#endif
#endif
#ifndef __int64
#define __int64 long long
#endif

// ----- Structured Exception Handling (SEH) stubs -----
#ifndef __try
#define __try if (true)
#endif
#ifndef __except
#define __except(expr) if (false)
#endif
#ifndef __finally
#define __finally if (true)
#endif

// ----- Path & CRT string shims -----
#ifndef MAX_PATH
#define MAX_PATH PATH_MAX
#endif

#define _stricmp    strcasecmp
#define stricmp     strcasecmp
#define _strnicmp   strncasecmp
#define strnicmp    strncasecmp
#define _snprintf   snprintf
#define _vsnprintf  vsnprintf
#define _strdup     strdup
#define _alloca     alloca

inline char* _strlwr(char* s) {
    for (char* p = s; *p; ++p) {
        if (*p >= 'A' && *p <= 'Z') *p += ('a' - 'A');
    }
    return s;
}

inline char* _strupr(char* s) {
    for (char* p = s; *p; ++p) {
        if (*p >= 'a' && *p <= 'z') *p -= ('a' - 'A');
    }
    return s;
}

// ----- Atomic / Interlocked intrinsics -----
// Clang with -fms-extensions provides _Interlocked* as compiler builtins.
#if !defined(__clang__)
inline long _InterlockedIncrement(volatile long* v) {
    return __atomic_add_fetch(v, 1, __ATOMIC_SEQ_CST);
}
inline long _InterlockedDecrement(volatile long* v) {
    return __atomic_sub_fetch(v, 1, __ATOMIC_SEQ_CST);
}
inline long _InterlockedExchange(volatile long* target, long val) {
    return __atomic_exchange_n(target, val, __ATOMIC_SEQ_CST);
}
inline long _InterlockedExchangeAdd(volatile long* target, long val) {
    return __atomic_fetch_add(target, val, __ATOMIC_SEQ_CST);
}
inline long _InterlockedCompareExchange(volatile long* dest, long exch, long comp) {
    __atomic_compare_exchange_n(dest, &comp, exch, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return comp;
}
#endif

#define InterlockedIncrement        Lin_InterlockedIncrement
#define InterlockedDecrement        Lin_InterlockedDecrement
#define InterlockedExchange         Lin_InterlockedExchange
#define InterlockedExchangeAdd      Lin_InterlockedExchangeAdd
#define InterlockedCompareExchange  Lin_InterlockedCompareExchange

#define _InterlockedIncrement       Lin_InterlockedIncrement
#define _InterlockedDecrement       Lin_InterlockedDecrement
#define _InterlockedExchange        Lin_InterlockedExchange
#define _InterlockedExchangeAdd     Lin_InterlockedExchangeAdd
#define _InterlockedCompareExchange Lin_InterlockedCompareExchange

template <typename T>
inline T Lin_InterlockedIncrement(T volatile* v) {
    return __atomic_add_fetch(v, 1, __ATOMIC_SEQ_CST);
}
template <typename T>
inline T Lin_InterlockedDecrement(T volatile* v) {
    return __atomic_sub_fetch(v, 1, __ATOMIC_SEQ_CST);
}
template <typename T, typename V>
inline T Lin_InterlockedExchange(T volatile* target, V val) {
    return __atomic_exchange_n(target, static_cast<T>(val), __ATOMIC_SEQ_CST);
}
template <typename T, typename V>
inline T Lin_InterlockedExchangeAdd(T volatile* target, V val) {
    return __atomic_fetch_add(target, static_cast<T>(val), __ATOMIC_SEQ_CST);
}
template <typename T, typename V1, typename V2>
inline T Lin_InterlockedCompareExchange(T volatile* dest, V1 exch, V2 comp) {
    T expected = static_cast<T>(comp);
    __atomic_compare_exchange_n(dest, &expected, static_cast<T>(exch), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return expected;
}

// LP64 (Linux/macOS): the engine's `long` is MSVC's 32-bit long. Interlocked* through a (volatile long *) cast
// targets a 4-byte field, so on LP64 the operation must be 32 bits wide or it clobbers the next field.
#if defined(__LP64__)
inline long Lin_InterlockedIncrement(long volatile* v) { return __atomic_add_fetch((volatile int32_t*)v, 1, __ATOMIC_SEQ_CST); }
inline long Lin_InterlockedDecrement(long volatile* v) { return __atomic_sub_fetch((volatile int32_t*)v, 1, __ATOMIC_SEQ_CST); }
template <typename V> inline long Lin_InterlockedExchange(long volatile* t, V val) { return __atomic_exchange_n((volatile int32_t*)t, (int32_t)val, __ATOMIC_SEQ_CST); }
template <typename V> inline long Lin_InterlockedExchangeAdd(long volatile* t, V val) { return __atomic_fetch_add((volatile int32_t*)t, (int32_t)val, __ATOMIC_SEQ_CST); }
template <typename V1, typename V2> inline long Lin_InterlockedCompareExchange(long volatile* d, V1 exch, V2 comp)
{
    int32_t expected = (int32_t)comp;
    __atomic_compare_exchange_n((volatile int32_t*)d, &expected, (int32_t)exch, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return expected;
}
inline unsigned long Lin_InterlockedIncrement(unsigned long volatile* v) { return (uint32_t)__atomic_add_fetch((volatile uint32_t*)v, 1, __ATOMIC_SEQ_CST); }
inline unsigned long Lin_InterlockedDecrement(unsigned long volatile* v) { return (uint32_t)__atomic_sub_fetch((volatile uint32_t*)v, 1, __ATOMIC_SEQ_CST); }
template <typename V> inline unsigned long Lin_InterlockedExchangeAdd(unsigned long volatile* t, V val) { return __atomic_fetch_add((volatile uint32_t*)t, (uint32_t)val, __ATOMIC_SEQ_CST); }
#endif

#ifndef MemoryBarrier
#define MemoryBarrier() __sync_synchronize()
#endif

// ----- Winsock-to-POSIX socket shims -----
typedef int SOCKET;
#ifndef INVALID_SOCKET
#define INVALID_SOCKET (-1)
#endif
#ifndef SOCKET_ERROR
#define SOCKET_ERROR (-1)
#endif

#define closesocket(s)  close(s)
#define WSAGetLastError() (errno)
#define WSAEWOULDBLOCK  EWOULDBLOCK
#define WSAECONNRESET   ECONNRESET
#define WSAEADDRINUSE   EADDRINUSE
#define WSAEMSGSIZE     EMSGSIZE
#define WSAENETUNREACH  ENETUNREACH
#define WSAEHOSTUNREACH EHOSTUNREACH
#define WSAEINTR        EINTR

inline int ioctlsocket(SOCKET s, long cmd, unsigned long* argp) {
    (void)cmd;
    int flags = fcntl(s, F_GETFL, 0);
    if (flags == -1) return -1;
    if (argp && *argp) {
        return fcntl(s, F_SETFL, flags | O_NONBLOCK);
    }
    return fcntl(s, F_SETFL, flags & ~O_NONBLOCK);
}

// ----- Win32 Memory, Event & Thread Shims (implemented in lin_sys.cpp) -----
extern "C" {
    void*    Lin_VirtualAlloc(void* lpAddress, size_t dwSize, uint32_t flAllocationType, uint32_t flProtect);
    int      Lin_VirtualFree(void* lpAddress, size_t dwSize, uint32_t dwFreeType);
    void*    Lin_CreateEvent(void* lpAttr, int bManualReset, int bInitialState, const char* lpName);
    int      Lin_SetEvent(void* hEvent);
    int      Lin_ResetEvent(void* hEvent);
    uint32_t Lin_WaitForSingleObject(void* hHandle, uint32_t dwMilliseconds);
    void     Lin_CloseEvent(void* hEvent);
    uint32_t Lin_GetCurrentThreadId();
}

#define VirtualAlloc(a, s, t, p)     Lin_VirtualAlloc((a), (s), (t), (p))
#define VirtualFree(a, s, t)         Lin_VirtualFree((a), (s), (t))
#define CreateEventA(a, m, i, n)     Lin_CreateEvent((a), (m), (i), (n))
#define SetEvent(h)                  Lin_SetEvent((h))
#define ResetEvent(h)                Lin_ResetEvent((h))
#define WaitForSingleObject(h, ms)   Lin_WaitForSingleObject((h), (ms))
#define GetCurrentThreadId()         Lin_GetCurrentThreadId()

// ----- Misc Win32 helpers -----
#ifndef Sleep
#define Sleep(ms) usleep((ms) * 1000)
#endif
#ifndef ZeroMemory
#define ZeroMemory(dst, len) memset((dst), 0, (len))
#endif
#ifndef CopyMemory
#define CopyMemory(dst, src, len) memcpy((dst), (src), (len))
#endif

#ifndef PITCH
#define PITCH 0
#endif
#ifndef YAW
#define YAW 1
#endif
#ifndef ROLL
#define ROLL 2
#endif

// rand(): the engine assumes MSVC's 15-bit range (RAND_MAX 0x7FFF; it scales by 1/32768 in many places, e.g. the
// view kick when a zombie hits you). macOS / glibc return 31 bits, so those values came out 65536x too large (the camera
// spun when hit). Give the engine MSVC's range.
#include <cstdlib>
inline int bo1_rand15() { return std::rand() & 0x7FFF; }
namespace std { using ::bo1_rand15; }
#define rand() bo1_rand15()
#undef RAND_MAX
#define RAND_MAX 0x7FFF

// Avoid collision with glibc <stdlib.h> long int random(void) & C++20 <cmath> std::lerp
#define random   bo1_random
#define lerp     bo1_lerp
#define basename bo1_basename
#define index    bo1_index

// MSVC FILE underlying struct name used in Flex/Bison headers (cscr_yacc.h)
#define _iobuf FILE
union _LARGE_INTEGER {
    struct {
        uint32_t LowPart;
        int32_t  HighPart;
    };
    long long QuadPart;
};

#ifndef _countof
#define _countof(arr) (sizeof(arr) / sizeof((arr)[0]))
#endif
#ifndef _TRUNCATE
#define _TRUNCATE ((size_t)-1)
#endif
#ifndef LF_FACESIZE
#define LF_FACESIZE 32
#endif

#ifndef min
template <typename A, typename B>
inline auto min(A a, B b) { return a < b ? a : b; }
#endif
#ifndef max
template <typename A, typename B>
inline auto max(A a, B b) { return a > b ? a : b; }
#endif

// sprintf_s(buf, fmt) with no arguments takes fmt as a format, as on Windows: not a -Wformat-security error (the NDK
// makes it one by default)
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-security"
#endif
template <size_t N, typename... Args>
inline int sprintf_s(char (&buf)[N], const char* fmt, Args... args) {
    return snprintf(buf, N, fmt, bo1_va(args)...);
}
template <typename... Args>
inline int sprintf_s(char* buf, size_t sz, const char* fmt, Args... args) {
    return snprintf(buf, sz, fmt, bo1_va(args)...);
}
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
#define _vsnwprintf_s(buf, sz, count, fmt, ap) vswprintf((buf), (sz), (fmt), (ap))
#define _snwprintf_s(buf, sz, count, fmt, ...) swprintf((buf), (sz), (fmt), ##__VA_ARGS__)
#define _time64(t) static_cast<long long>(time(nullptr))
inline struct tm* _gmtime64(const long long* t) { time_t tt = t ? static_cast<time_t>(*t) : 0; return gmtime(&tt); }
inline struct tm* _localtime64(const long long* t) { time_t tt = t ? static_cast<time_t>(*t) : 0; return localtime(&tt); }
// at most what the number needs, as Windows' _itoa writes: 12 bytes ("-2147483648" and the 0) in decimal, 9 in hex.
// Callers size their buffers for that (16 bytes is common): a declared 32 was an overflow to Android's FORTIFY
inline char* _itoa(int val, char* buf, int radix) {
    if (radix == 16) snprintf(buf, 12, "%x", val);
    else snprintf(buf, 12, "%d", val);
    return buf;
}

typedef POINT tagPOINT;
typedef struct _SRWLOCK { void* Ptr; } SRWLOCK, *PSRWLOCK;
#define SRWLOCK_INIT { nullptr }
typedef struct _MEMORY_BASIC_INFORMATION {
    void* BaseAddress;
    void* AllocationBase;
    uint32_t AllocationProtect;
    size_t RegionSize;
    uint32_t State;
    uint32_t Protect;
    uint32_t Type;
} MEMORY_BASIC_INFORMATION, *PMEMORY_BASIC_INFORMATION;

inline int QueryPerformanceFrequency(_LARGE_INTEGER* lpFrequency) {
    if (lpFrequency) lpFrequency->QuadPart = 1000000000LL;
    return 1;
}
inline int QueryPerformanceFrequency(LARGE_INTEGER* lpFrequency) {
    if (lpFrequency) lpFrequency->QuadPart = 1000000000LL;
    return 1;
}
extern "C" int Lin_PulseEvent(void* hEvent); // lin_sys.cpp: Windows' semantics (not SetEvent's)
inline int PulseEvent(HANDLE hEvent) { return Lin_PulseEvent(hEvent); }
typedef unsigned int (__stdcall *LPTHREAD_START_ROUTINE)(void* lpThreadParameter);
extern "C" void* Lin_CreateThreadEx(LPTHREAD_START_ROUTINE startAddr, void* param, uint32_t creationFlags, uint32_t* outThreadId);
extern "C" uint32_t Lin_ResumeThread(void* hThread);
inline HANDLE CreateThread(void* attr, size_t stack, LPTHREAD_START_ROUTINE fn, void* param, uint32_t flags, uint32_t* tid) {
    (void)attr; (void)stack;
    return Lin_CreateThreadEx(fn, param, flags, tid);
}
inline uintptr_t SetThreadAffinityMask(HANDLE h, uintptr_t mask) { (void)h; (void)mask; return 1; }
inline int MessageBoxW(HWND hwnd, const wchar_t* text, const wchar_t* caption, uint32_t type) {
    (void)hwnd; (void)text; (void)caption; (void)type;
    return 1;
}

#ifndef _SYSTEMTIME_DEFINED
#define _SYSTEMTIME_DEFINED
typedef struct _SYSTEMTIME {
    uint16_t wYear;
    uint16_t wMonth;
    uint16_t wDayOfWeek;
    uint16_t wDay;
    uint16_t wHour;
    uint16_t wMinute;
    uint16_t wSecond;
    uint16_t wMilliseconds;
} SYSTEMTIME, *PSYSTEMTIME, *LPSYSTEMTIME;
#endif

#define __RADNT__ 1
// the signal mask is never saved: macOS's and bionic's setjmp save it with a system call each time, and the script VM
// sets a jump point for every thread it resumes (sigprocmask was ~1% of the Android render thread)
#if defined(__APPLE__) // jmp_buf is int[] on macOS
#define _setjmp(buf) ::_setjmp(reinterpret_cast<int*>(buf))
inline void Lin_LongJmp(void* buf, int val) { ::_longjmp(reinterpret_cast<int*>(buf), val); }
#elif defined(__ANDROID__) // bionic: jmp_buf is long[] (no glibc __jmp_buf_tag)
#define _setjmp(buf) ::_setjmp(reinterpret_cast<long*>(buf))
inline void Lin_LongJmp(void* buf, int val) { ::_longjmp(reinterpret_cast<long*>(buf), val); }
#else
#define _setjmp(buf) setjmp(reinterpret_cast<__jmp_buf_tag*>(buf))
inline void Lin_LongJmp(void* buf, int val) { ::longjmp(reinterpret_cast<__jmp_buf_tag*>(buf), val); }
#endif
#define longjmp(buf, val) Lin_LongJmp((buf), (val))
#ifndef STDAPI
#define STDAPI extern "C" long __stdcall
#endif
typedef long LRESULT;
typedef intptr_t LPARAM;
typedef uintptr_t WPARAM;

extern "C" FILE* Lin_FOpen(const char* path, const char* mode);
inline int fopen_s(FILE** pFile, const char* filename, const char* mode) {
    if (!pFile) return EINVAL;
    *pFile = Lin_FOpen(filename, mode);
    return *pFile ? 0 : errno;
}
inline int* _errno() { return &errno; }
inline long long _atoi64(const char* s) { return s ? atoll(s) : 0; }
inline char* _ctime64(const long long* t) { time_t tt = t ? static_cast<time_t>(*t) : 0; return ctime(&tt); }
inline void AcquireSRWLockExclusive(PSRWLOCK lock) { (void)lock; }
inline void ReleaseSRWLockExclusive(PSRWLOCK lock) { (void)lock; }
inline size_t VirtualQuery(const void* addr, PMEMORY_BASIC_INFORMATION buf, size_t len) {
    (void)addr; (void)buf; (void)len;
    return 0;
}
extern "C" void* Lin_CreateFileA(const char* name, uint32_t access, uint32_t share, void* sec, uint32_t disp, uint32_t flags, void* tmpl);
extern "C" uint32_t Lin_GetFileSize(void* h, uint32_t* high);
extern "C" uint32_t Lin_GetFileAttributesA(const char* path);
extern "C" uint32_t Lin_SetFilePointer(void* h, long dist, long* distHigh, uint32_t method);
extern "C" int Lin_ReadFile(void* h, void* buf, uint32_t bytes, uint32_t* readOut, void* ovRaw);
extern "C" int Lin_ReadFileEx(void* h, void* buf, uint32_t bytes, void* ovRaw, void (__stdcall *cb)(uint32_t, uint32_t, void*));
extern "C" int Lin_WriteFile(void* h, const void* buf, uint32_t bytes, uint32_t* writtenOut, void* ovRaw);
extern "C" int Lin_CloseHandle(void* h);

inline HANDLE CreateFileA(const char* name, uint32_t access, uint32_t share, void* sec, uint32_t disp, uint32_t flags, HANDLE tmpl) {
    return Lin_CreateFileA(name, access, share, sec, disp, flags, tmpl);
}
inline uint32_t GetFileSize(HANDLE h, uint32_t* high) { return Lin_GetFileSize(h, high); }
inline void* GetModuleHandleA(const char* name) { (void)name; return nullptr; }
// environment variables (the native Vulkan renderer's switches): setenv / getenv; a null value removes the variable
inline int SetEnvironmentVariableA(const char* name, const char* value) {
    return value ? setenv(name, value, 1) == 0 : unsetenv(name) == 0;
}
inline uint32_t GetEnvironmentVariableA(const char* name, char* buf, uint32_t size) {
    const char* v = getenv(name);
    if (!v) return 0;
    const uint32_t len = static_cast<uint32_t>(strlen(v));
    if (!buf || size <= len) return len + 1;
    memcpy(buf, v, len + 1);
    return len;
}
inline void* GetProcAddress(void* mod, const char* name) { (void)mod; (void)name; return nullptr; }
// the process's arguments joined as Windows has them (lin_main.cpp sets it before the engine starts; what reads it
// before the dvars exist: memory and asset pools for bo1_mod_zones, bo1_dlcassets ...)
extern const char *g_linCommandLine;
inline const char* GetCommandLineA() { return g_linCommandLine ? g_linCommandLine : ""; }
inline void ExitProcess(uint32_t code) { exit(static_cast<int>(code)); }
inline uint32_t GetLastError() { return static_cast<uint32_t>(errno); }
inline int DeleteFileA(const char* name) { return name ? (unlink(name) == 0 ? 1 : 0) : 0; }
inline HANDLE GetCurrentProcess() { return reinterpret_cast<HANDLE>(static_cast<intptr_t>(-1)); }
inline int ReleaseSemaphore(HANDLE h, long count, long* prev) { (void)h; (void)count; if (prev) *prev = 0; return 1; }
inline int ClientToScreen(HWND hwnd, POINT* pt) { (void)hwnd; (void)pt; return 1; }
extern "C" void Lin_GetDesktopSize(int* outW, int* outH);
extern "C" void Lin_GetWindowClientSize(int* outW, int* outH);
inline int GetSystemMetrics(int nIndex) {
    int w = 1920, h = 1080;
    Lin_GetDesktopSize(&w, &h);
    if (nIndex == 0 || nIndex == 78) return w;
    if (nIndex == 1 || nIndex == 79) return h;
    return 0;
}
inline long SetWindowLongA(HWND hwnd, int idx, long val) { (void)hwnd; (void)idx; (void)val; return 0; }
inline long GetWindowLongA(HWND hwnd, int idx) { (void)hwnd; (void)idx; return 0; }

#ifndef _FILETIME_
#define _FILETIME_
typedef struct _FILETIME {
    uint32_t dwLowDateTime;
    uint32_t dwHighDateTime;
} FILETIME, *PFILETIME, *LPFILETIME;
#endif

typedef struct _WIN32_FIND_DATAA {
    uint32_t dwFileAttributes;
    FILETIME ftCreationTime;
    FILETIME ftLastAccessTime;
    FILETIME ftLastWriteTime;
    uint32_t nFileSizeHigh;
    uint32_t nFileSizeLow;
    uint32_t dwReserved0;
    uint32_t dwReserved1;
    char     cFileName[260];
    char     cAlternateFileName[14];
} WIN32_FIND_DATAA, *PWIN32_FIND_DATAA, *LPWIN32_FIND_DATAA;
inline int FindClose(HANDLE h) { (void)h; return 1; }

typedef struct tagMONITORINFO {
    uint32_t cbSize;
    RECT     rcMonitor;
    RECT     rcWork;
    uint32_t dwFlags;
} MONITORINFO, *LPMONITORINFO;
#ifndef ARRAYSIZE
#define ARRAYSIZE(arr) (sizeof(arr) / sizeof((arr)[0]))
#endif
typedef uintptr_t DWORD_PTR;
#define InterlockedExchange64 __sync_lock_test_and_set

inline void OutputDebugStringA(const char* s) { (void)s; }
inline HWND GetActiveWindow() { return nullptr; }
inline int DestroyWindow(HWND hwnd) { (void)hwnd; return 1; }
inline HANDLE GetCurrentThread() { return (HANDLE)(uintptr_t)pthread_self(); } // pthread_t is a pointer on macOS
inline void RaiseException(uint32_t code, uint32_t flags, uint32_t nArgs, const uintptr_t* args) {
    (void)code; (void)flags; (void)nArgs; (void)args;
    abort();
}
inline uint32_t GetFileAttributesA(const char* path) {
    return Lin_GetFileAttributesA(path);
}
inline void* _aligned_malloc(size_t size, size_t alignment) {
    void* p = nullptr;
    if (alignment < sizeof(void*)) alignment = sizeof(void*);
    if (posix_memalign(&p, alignment, size) != 0) return nullptr;
    return p;
}
inline void _aligned_free(void* p) { free(p); }
inline int strcpy_s(char* dst, size_t sz, const char* src) {
    if (!dst || sz == 0) return EINVAL;
    if (!src) { dst[0] = '\0'; return EINVAL; }
    snprintf(dst, sz, "%s", src);
    return 0;
}
template <size_t N>
inline int strcpy_s(char (&dst)[N], const char* src) { return strcpy_s(dst, N, src); }
inline int strncpy_s(char* dst, size_t sz, const char* src, size_t count) {
    if (!dst || sz == 0) return EINVAL;
    if (!src) { dst[0] = '\0'; return EINVAL; }
    size_t n = (count == _TRUNCATE) ? (sz - 1) : min(sz - 1, count);
    strncpy(dst, src, n);
    dst[n] = '\0';
    return 0;
}
template <size_t N>
inline int strncpy_s(char (&dst)[N], const char* src, size_t count) { return strncpy_s(dst, N, src, count); }
template <typename... Args>
inline int _snprintf_s(char* buf, size_t sz, size_t count, const char* fmt, Args... args) {
    (void)count;
    return snprintf(buf, sz, fmt, bo1_va(args)...);
}
template <size_t N, typename... Args>
inline int _snprintf_s(char (&buf)[N], size_t count, const char* fmt, Args... args) {
    (void)count;
    return snprintf(buf, N, fmt, bo1_va(args)...);
}
#define sscanf_s sscanf

inline uint32_t SleepEx(uint32_t ms, int alertable) {
    if (alertable) return 0x000000C0u;
    if (ms != 0xFFFFFFFFu) usleep(ms * 1000);
    return 0;
}
struct OVERLAPPED;
typedef OVERLAPPED* LPOVERLAPPED;
typedef void (__stdcall *LPOVERLAPPED_COMPLETION_ROUTINE)(uint32_t, uint32_t, LPOVERLAPPED);
inline int ReadFileEx(HANDLE h, void* buf, uint32_t bytes, LPOVERLAPPED ov, LPOVERLAPPED_COMPLETION_ROUTINE cb) {
    return Lin_ReadFileEx(h, buf, bytes, ov, reinterpret_cast<void (__stdcall *)(uint32_t, uint32_t, void*)>(cb));
}
inline uint32_t SetFilePointer(HANDLE h, long dist, long* distHigh, uint32_t method) {
    return Lin_SetFilePointer(h, dist, distHigh, method);
}
inline char* _ui64toa(unsigned long long val, char* buf, int radix) {
    if (radix == 16) snprintf(buf, 64, "%llx", val);
    else snprintf(buf, 64, "%llu", val);
    return buf;
}
#define _strtoui64 strtoull
extern "C" void* BinkOpenDirectSound(uintptr_t param);
inline int ReadFile(HANDLE h, void* buf, uint32_t bytes, uint32_t* read, OVERLAPPED* ov) {
    return Lin_ReadFile(h, buf, bytes, read, ov);
}

#ifndef MONITOR_DEFAULTTOPRIMARY
#define MONITOR_DEFAULTTOPRIMARY 1
#endif
#ifndef MONITOR_DEFAULTTONEAREST
#define MONITOR_DEFAULTTONEAREST 2
#endif
#ifndef SM_CXSCREEN
#define SM_CXSCREEN 0
#endif
#ifndef SM_CYSCREEN
#define SM_CYSCREEN 1
#endif
#ifndef GWL_STYLE
#define GWL_STYLE (-16)
#endif
#ifndef GWL_EXSTYLE
#define GWL_EXSTYLE (-20)
#endif
#ifndef WS_POPUP
#define WS_POPUP 0x80000000L
#endif
#ifndef WS_VISIBLE
#define WS_VISIBLE 0x10000000L
#endif
#ifndef CREATE_SUSPENDED
#define CREATE_SUSPENDED 0x00000004
#endif
#ifndef MB_YESNO
#define MB_YESNO 0x00000004L
#endif
#ifndef IDYES
#define IDYES 6
#endif

typedef int (__stdcall *MONITORENUMPROC)(HMONITOR, HDC, RECT*, LPARAM);
inline int GetClientRect(HWND hwnd, RECT* rc) {
    (void)hwnd;
    if (rc) {
        int w = 1280, h = 720;
        Lin_GetWindowClientSize(&w, &h);
        rc->left = 0;
        rc->top = 0;
        rc->right = w;
        rc->bottom = h;
    }
    return 1;
}
inline int IsIconic(HWND hwnd) { (void)hwnd; return 0; }
inline HWND GetForegroundWindow() { return nullptr; }
inline int AdjustWindowRectEx(RECT* rc, uint32_t style, int menu, uint32_t exStyle) {
    (void)rc; (void)style; (void)menu; (void)exStyle; return 1;
}
inline int SetWindowPos(HWND hwnd, HWND after, int x, int y, int cx, int cy, uint32_t flags) {
    (void)hwnd; (void)after; (void)x; (void)y; (void)cx; (void)cy; (void)flags; return 1;
}
inline HMONITOR MonitorFromPoint(POINT pt, uint32_t flags) { (void)pt; (void)flags; return nullptr; }
inline int ShowWindow(HWND hwnd, int cmd) { (void)hwnd; (void)cmd; return 1; }
inline int DuplicateHandle(HANDLE sp, HANDLE sh, HANDLE tp, HANDLE* th, uint32_t acc, int inh, uint32_t opt) {
    (void)sp; (void)sh; (void)tp; (void)acc; (void)inh; (void)opt;
    if (th) *th = sh;
    return 1;
}
// the CPUs this process may run on. With one bit the engine believes it has one CPU (Win_InitThreads): no render thread
// (r_smp_backend), the game, the scene and every Vulkan call on one core. Linux and Android: the real set. macOS keeps
// one CPU for now (its renderer hasn't been tried with the render thread)
inline int GetProcessAffinityMask(HANDLE h, uintptr_t* procMask, uintptr_t* sysMask) {
    (void)h;
    uintptr_t mask = 1;
#if defined(__linux__) && !defined(__APPLE__)
    cpu_set_t set;
    CPU_ZERO(&set);
    if (!getenv("BO1_SINGLE_THREAD") && sched_getaffinity(0, sizeof(set), &set) == 0) {
        uintptr_t m = 0;
        for (int i = 0; i < (int)(sizeof(uintptr_t) * 8) && i < CPU_SETSIZE; ++i)
            if (CPU_ISSET(i, &set))
                m |= (uintptr_t)1 << i;
        if (m)
            mask = m;
    }
#endif
    if (procMask) *procMask = mask;
    if (sysMask) *sysMask = mask;
    return 1;
}
inline uint32_t SuspendThread(HANDLE h) { (void)h; return 0; }
inline uint32_t GetCurrentProcessorNumber() { return 0; }
inline HANDLE CreateSemaphoreA(void* attr, long initCount, long maxCount, const char* name) {
    (void)attr; (void)initCount; (void)maxCount; (void)name;
    static int dummySem;
    return &dummySem;
}
inline void GetSystemTimeAsFileTime(FILETIME* ft) { if (ft) memset(ft, 0, sizeof(*ft)); }
inline uint32_t GetCurrentDirectoryA(uint32_t len, char* buf) {
    if (!buf || len == 0) return 0;
    return getcwd(buf, len) ? static_cast<uint32_t>(strlen(buf)) : 0;
}
inline uintptr_t ShellExecuteA(HWND hwnd, const char* op, const char* file, const char* params, const char* dir, int show) {
    (void)hwnd; (void)op; (void)file; (void)params; (void)dir; (void)show;
    return 33;
}

#ifndef THREAD_PRIORITY_NORMAL
#define THREAD_PRIORITY_NORMAL 0
#endif
#ifndef THREAD_PRIORITY_ABOVE_NORMAL
#define THREAD_PRIORITY_ABOVE_NORMAL 1
#endif
#ifndef HIGH_PRIORITY_CLASS
#define HIGH_PRIORITY_CLASS 0x00000080
#endif
#ifndef ABOVE_NORMAL_PRIORITY_CLASS
#define ABOVE_NORMAL_PRIORITY_CLASS 0x00008000
#endif
typedef uint32_t* PULONG;
#define InterlockedExchangePointer(target, val) __atomic_exchange_n((target), (val), __ATOMIC_SEQ_CST)
#define InterlockedCompareExchangePointer(dest, exch, comp) \
    ([](void* volatile* d, void* e, void* c) -> void* { \
        __atomic_compare_exchange_n(d, &c, e, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); \
        return c; \
    }((void* volatile*)(dest), (void*)(exch), (void*)(comp)))

typedef int (__cdecl *_CoreCrtNonSecureSearchSortCompareFunction)(const void*, const void*);
inline void* _aligned_realloc(void* memblock, size_t size, size_t alignment) {
    (void)alignment;
    return realloc(memblock, size);
}
typedef pthread_mutex_t CRITICAL_SECTION, *LPCRITICAL_SECTION;
inline void InitializeCriticalSection(LPCRITICAL_SECTION cs) { pthread_mutex_init(cs, nullptr); }
inline void EnterCriticalSection(LPCRITICAL_SECTION cs) { pthread_mutex_lock(cs); }
inline void LeaveCriticalSection(LPCRITICAL_SECTION cs) { pthread_mutex_unlock(cs); }
inline void DeleteCriticalSection(LPCRITICAL_SECTION cs) { pthread_mutex_destroy(cs); }

typedef struct _SYSTEM_INFO {
    uint32_t dwOemId;
    uint32_t dwPageSize;
    void*    lpMinimumApplicationAddress;
    void*    lpMaximumApplicationAddress;
    uintptr_t dwActiveProcessorMask;
    uint32_t dwNumberOfProcessors;
    uint32_t dwProcessorType;
    uint32_t dwAllocationGranularity;
    uint16_t wProcessorLevel;
    uint16_t wProcessorRevision;
} SYSTEM_INFO, *LPSYSTEM_INFO;
inline void GetSystemInfo(LPSYSTEM_INFO info) {
    if (info) { memset(info, 0, sizeof(*info)); info->dwNumberOfProcessors = 4; info->dwPageSize = 4096; }
}

typedef MEMORYSTATUS _MEMORYSTATUS;
typedef MEMORYSTATUS* LPMEMORYSTATUS;
inline void GlobalMemoryStatus(LPMEMORYSTATUS ms) {
    if (ms) {
        memset(ms, 0, sizeof(*ms));
        ms->dwLength = sizeof(*ms);
        ms->dwTotalPhys = 1024u * 1024u * 1024u;
    }
}

typedef struct _devicemodeA {
    char     dmDeviceName[32];
    uint16_t dmSpecVersion;
    uint16_t dmDriverVersion;
    uint16_t dmSize;
    uint16_t dmDriverExtra;
    uint32_t dmFields;
    uint32_t dmPositionX;
    uint32_t dmPositionY;
    uint32_t dmDisplayOrientation;
    uint32_t dmDisplayFixedOutput;
    short    dmColor;
    short    dmDuplex;
    short    dmYResolution;
    short    dmTTOption;
    short    dmCollate;
    char     dmFormName[32];
    uint16_t dmLogPixels;
    uint32_t dmBitsPerPel;
    uint32_t dmPelsWidth;
    uint32_t dmPelsHeight;
    uint32_t dmDisplayFlags;
    uint32_t dmDisplayFrequency;
} DEVMODEA, *LPDEVMODEA;

typedef struct WSAData {
    uint16_t wVersion;
    uint16_t wHighVersion;
    char     szDescription[257];
    char     szSystemStatus[129];
    uint16_t iMaxSockets;
    uint16_t iMaxUdpDg;
    char*    lpVendorInfo;
} WSADATA, *LPWSADATA;

#ifndef THREAD_QUERY_LIMITED_INFORMATION
#define THREAD_QUERY_LIMITED_INFORMATION 0x0800
#endif
inline HANDLE OpenThread(uint32_t access, int inherit, uint32_t tid) { (void)access; (void)inherit; (void)tid; return nullptr; }
#ifndef LittleShort
inline short LittleShort(short l) { return l; }
#endif
#ifndef LittleLong
inline int LittleLong(int l) { return l; }
#endif

#define _putenv putenv
#define __readfsdword(x) static_cast<unsigned long>(Lin_GetCurrentThreadId())
inline int CreateDirectoryA(const char* path, void* sec) { (void)sec; return path ? (mkdir(path, 0755) == 0 ? 1 : 0) : 0; }
inline int localtime_s(struct tm* out, const time_t* t) { return (out && t && localtime_r(t, out)) ? 0 : EINVAL; }
inline int GetExitCodeThread(HANDLE h, uint32_t* code) { (void)h; if (code) *code = 0; return 1; }
#ifndef STILL_ACTIVE
#define STILL_ACTIVE 259
#endif
#define IDC_WAIT nullptr
#define IDC_ARROW nullptr
inline int GetProcessHandleCount(HANDLE h, uint32_t* count) { (void)h; if (count) *count = 1; return 1; }
inline int GetThreadTimes(HANDLE h, FILETIME* c, FILETIME* e, FILETIME* k, FILETIME* u) {
    (void)h; (void)c; (void)e; (void)k; (void)u; return 1;
}
inline int GetSystemTimes(FILETIME* i, FILETIME* k, FILETIME* u) { (void)i; (void)k; (void)u; return 1; }
inline int GetProcessTimes(HANDLE h, FILETIME* c, FILETIME* e, FILETIME* k, FILETIME* u) {
    (void)h; (void)c; (void)e; (void)k; (void)u; return 1;
}
typedef void* HGLOBAL;
inline int GetWindowTextA(HWND h, char* buf, int maxCount) { (void)h; if (buf && maxCount > 0) buf[0] = '\0'; return 0; }
inline long ChangeDisplaySettingsA(DEVMODEA* dm, uint32_t flags) { (void)dm; (void)flags; return 0; }
typedef int (__stdcall *WNDENUMPROC)(HWND, LPARAM);
inline HDC GetDC(HWND h) { (void)h; return nullptr; }
inline int ReleaseDC(HWND h, HDC dc) { (void)h; (void)dc; return 1; }
inline int SetDeviceGammaRamp(HDC dc, void* ramp) { (void)dc; (void)ramp; return 1; }
inline int OpenClipboard(HWND h) { (void)h; return 0; }
inline int EmptyClipboard() { return 0; }
inline HGLOBAL GlobalAlloc(uint32_t flags, size_t bytes) { (void)flags; return malloc(bytes); }
inline int CloseClipboard() { return 0; }
// BOZportable: Win32's display counter (show: +1, hide: -1, returns the new count). A constant 0 left RB_SwapBuffers'
// "until the count matches" loop spinning forever with the cursor hidden; clang removed that side-effect-free loop on
// Linux, but Apple clang (newer C++ forward-progress rules) kept it: the macOS game hung on a black screen at startup.
inline int ShowCursor(int show)
{
    static int count = 0;
    return show ? ++count : --count;
}
inline int IsDebuggerPresent() { return 0; }
inline int SetFileAttributesA(const char* name, uint32_t attr) { (void)name; (void)attr; return 1; }
inline HANDLE OpenProcess(uint32_t acc, int inh, uint32_t pid) { (void)acc; (void)inh; (void)pid; return nullptr; }
struct _TOKEN_PRIVILEGES { uint32_t PrivilegeCount; };

enum _CPU_SET_INFORMATION_TYPE { CpuSetInformation = 0 };
typedef struct _SYSTEM_CPU_SET_INFORMATION {
    uint32_t Size;
    _CPU_SET_INFORMATION_TYPE Type;
    struct {
        uint32_t Id;
        uint16_t Group;
        uint8_t  LogicalProcessorIndex;
        uint8_t  CoreIndex;
        uint8_t  LastLevelCacheIndex;
        uint8_t  NumaNodeIndex;
        uint8_t  EfficiencyClass;
    } CpuSet;
} SYSTEM_CPU_SET_INFORMATION, *PSYSTEM_CPU_SET_INFORMATION;

typedef void HFONT__;
typedef uint64_t DWORD64, *PDWORD64;
#ifndef THREAD_SUSPEND_RESUME
#define THREAD_SUSPEND_RESUME 0x0002
#endif
#ifndef THREAD_GET_CONTEXT
#define THREAD_GET_CONTEXT 0x0008
#endif
#ifndef CONTEXT_CONTROL
#define CONTEXT_CONTROL 0x00010001L
#endif
typedef struct _CONTEXT {
    uint32_t ContextFlags;
    uint32_t Eip;
    uint32_t Esp;
    uint32_t Ebp;
} CONTEXT, *PCONTEXT, *LPCONTEXT;
typedef struct _MEMORYSTATUSEX {
    uint32_t           dwLength;
    uint32_t           dwMemoryLoad;
    unsigned long long ullTotalPhys;
    unsigned long long ullAvailPhys;
    unsigned long long ullTotalPageFile;
    unsigned long long ullAvailPageFile;
    unsigned long long ullTotalVirtual;
    unsigned long long ullAvailVirtual;
    unsigned long long ullAvailExtendedVirtual;
} MEMORYSTATUSEX, *LPMEMORYSTATUSEX;
inline int GlobalMemoryStatusEx(LPMEMORYSTATUSEX ms) {
    if (ms) {
        memset(ms, 0, sizeof(*ms));
        ms->dwLength = sizeof(*ms);
        ms->ullTotalPhys = ms->ullAvailPhys = 1024ULL * 1024ULL * 1024ULL;
        ms->ullTotalVirtual = ms->ullAvailVirtual = 2048ULL * 1024ULL * 1024ULL;
    }
    return 1;
}
typedef struct tagMSG {
    HWND     hwnd;
    uint32_t message;
    WPARAM   wParam;
    LPARAM   lParam;
    uint32_t time;
    POINT    pt;
} MSG, *LPMSG;
inline void* LoadCursor(HANDLE hInst, const char* name) { (void)hInst; (void)name; return nullptr; }
inline HANDLE LoadLibraryA(const char* name) { (void)name; return nullptr; }
inline int IsProcessDPIAware() { return 1; }
inline int EnumDisplayMonitors(HDC hdc, const RECT* clip, MONITORENUMPROC fn, LPARAM data) {
    (void)hdc; (void)clip; (void)fn; (void)data; return 0;
}
inline HWND CreateWindowExA(uint32_t ex, const char* cls, const char* title, uint32_t style,
                            int x, int y, int w, int h, HWND parent, HANDLE menu, HANDLE inst, void* param) {
    (void)ex; (void)cls; (void)title; (void)style; (void)x; (void)y; (void)w; (void)h;
    (void)parent; (void)menu; (void)inst; (void)param;
    return nullptr;
}
inline int EnumThreadWindows(uint32_t tid, WNDENUMPROC fn, LPARAM data) { (void)tid; (void)fn; (void)data; return 0; }
inline void* GlobalLock(HGLOBAL hMem) { return hMem; }
inline int GlobalUnlock(HGLOBAL hMem) { (void)hMem; return 1; }
inline HANDLE SetClipboardData(uint32_t fmt, HANDLE hMem) { (void)fmt; return hMem; }

inline void* SetCursor(void* c) { return c; }
inline int GetThreadContext(HANDLE h, LPCONTEXT ctx) { (void)h; (void)ctx; return 0; }
inline int SystemTimeToFileTime(const SYSTEMTIME* st, LPFILETIME ft) { (void)st; if (ft) memset(ft, 0, sizeof(*ft)); return 1; }
inline long CompareFileTime(const FILETIME* ft1, const FILETIME* ft2) { (void)ft1; (void)ft2; return 0; }
inline int RemoveDirectoryA(const char* path) { return path ? (rmdir(path) == 0 ? 1 : 0) : 0; }
inline uint32_t GetFullPathNameA(const char* file, uint32_t nBuf, char* buf, char** filePart) {
    (void)filePart;
    if (!file || !buf || nBuf == 0) return 0;
    snprintf(buf, nBuf, "%s", file);
    return static_cast<uint32_t>(strlen(buf));
}
inline int PeekMessageA(LPMSG msg, HWND h, uint32_t minF, uint32_t maxF, uint32_t remove) {
    (void)msg; (void)h; (void)minF; (void)maxF; (void)remove; return 0;
}
inline int GetMessageA(LPMSG msg, HWND h, uint32_t minF, uint32_t maxF) {
    (void)msg; (void)h; (void)minF; (void)maxF; return 0;
}
inline int TranslateMessage(const MSG* msg) { (void)msg; return 0; }
inline LRESULT DispatchMessageA(const MSG* msg) { (void)msg; return 0; }

inline int GetWindowRect(HWND hwnd, RECT* rc) { (void)hwnd; if (rc) memset(rc, 0, sizeof(*rc)); return 1; }
inline int SetPriorityClass(HANDLE h, uint32_t cls) { (void)h; (void)cls; return 1; }
inline uint32_t GetCurrentProcessId() { return static_cast<uint32_t>(getpid()); }
inline uint32_t GetPriorityClass(HANDLE h) { (void)h; return 0x20; }
inline int QueryThreadCycleTime(HANDLE h, unsigned long long* cycleTime) { (void)h; if (cycleTime) *cycleTime = 0; return 1; }
inline int QueryProcessCycleTime(HANDLE h, unsigned long long* cycleTime) { (void)h; if (cycleTime) *cycleTime = 0; return 1; }
inline uint32_t GetModuleFileNameA(HANDLE hMod, char* buf, uint32_t size) {
    (void)hMod;
    if (!buf || size == 0) return 0;
#if defined(__APPLE__)
    uint32_t len = size;
    if (_NSGetExecutablePath(buf, &len) != 0) { buf[0] = '\0'; return 0; }
    char resolved[PATH_MAX];
    if (realpath(buf, resolved)) { strncpy(buf, resolved, size - 1); buf[size - 1] = '\0'; }
    return static_cast<uint32_t>(strlen(buf));
#else
    ssize_t n = readlink("/proc/self/exe", buf, size - 1);
    if (n <= 0) { buf[0] = '\0'; return 0; }
    buf[n] = '\0';
    return static_cast<uint32_t>(n);
#endif
}

inline HMONITOR MonitorFromWindow(HWND hwnd, uint32_t flags) { (void)hwnd; (void)flags; return nullptr; }
inline int GetMonitorInfoA(HMONITOR hMon, LPMONITORINFO lpmi) {
    (void)hMon;
    if (lpmi) {
        int w = 1920, h = 1080;
        Lin_GetDesktopSize(&w, &h);
        lpmi->rcMonitor = { 0, 0, w, h };
        lpmi->rcWork = { 0, 0, w, h };
        lpmi->dwFlags = 1;
    }
    return 1;
}
inline HWND GetDesktopWindow() { return nullptr; }
inline int MessageBoxA(HWND hwnd, const char* text, const char* caption, uint32_t type) { (void)hwnd; (void)text; (void)caption; (void)type; return 1; }
inline HANDLE FindFirstFileA(const char* name, LPWIN32_FIND_DATAA data) { (void)name; if (data) memset(data, 0, sizeof(*data)); return reinterpret_cast<HANDLE>(static_cast<intptr_t>(-1)); }
inline int FindNextFileA(HANDLE h, LPWIN32_FIND_DATAA data) { (void)h; (void)data; return 0; }
inline void AcquireSRWLockShared(PSRWLOCK lock) { (void)lock; }
inline void ReleaseSRWLockShared(PSRWLOCK lock) { (void)lock; }
inline char* strtok_s(char* str, const char* delim, char** ctx) { return strtok_r(str, delim, ctx); }
inline uint32_t ResumeThread(HANDLE h) { return Lin_ResumeThread(h); }
inline int TerminateThread(HANDLE h, uint32_t code) { (void)h; (void)code; return 1; }
inline void GetSystemTime(SYSTEMTIME* st) { if (st) memset(st, 0, sizeof(*st)); }
typedef void HWND__;
typedef void HINSTANCE__;
typedef void HMONITOR__;
typedef void HDC__;
typedef RECT tagRECT;
typedef long long LONG64;

struct OVERLAPPED {
    uintptr_t Internal;
    uintptr_t InternalHigh;
    uint32_t  Offset;
    uint32_t  OffsetHigh;
    HANDLE    hEvent;
};

struct _EXCEPTION_POINTERS;
typedef unsigned int (__stdcall *LPTHREAD_START_ROUTINE)(void* lpThreadParameter);

#ifndef MB_OK
#define MB_OK 0x00000000L
#endif

inline int CloseHandle(HANDLE h) { return Lin_CloseHandle(h); }
inline HANDLE CreateMutexA(void* attr, int initialOwner, const char* name) {
    (void)attr; (void)initialOwner; (void)name;
    static int dummyMutex;
    return &dummyMutex;
}
inline int ReleaseMutex(HANDLE h) { (void)h; return 1; }
inline int QueryPerformanceCounter(_LARGE_INTEGER* lpPerformanceCount) {
    if (lpPerformanceCount) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        lpPerformanceCount->QuadPart = static_cast<long long>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
    }
    return 1;
}
inline int QueryPerformanceCounter(LARGE_INTEGER* lpPerformanceCount) {
    return QueryPerformanceCounter(reinterpret_cast<_LARGE_INTEGER*>(lpPerformanceCount));
}
inline int SwitchToThread() { sched_yield(); return 1; }
inline int SetThreadPriority(HANDLE h, int prio) { (void)h; (void)prio; return 1; }
inline uint32_t SetThreadIdealProcessor(HANDLE h, uint32_t proc) { (void)h; (void)proc; return 0; }
inline int WriteFile(HANDLE h, const void* buf, uint32_t bytes, uint32_t* written, OVERLAPPED* ov) {
    return Lin_WriteFile(h, buf, bytes, written, ov);
}

#endif // !_WIN32