#include <portable/ptr32.h>
#include "compat.h"
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif

#include <sys/mman.h>
#include <pthread.h>
#include <time.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <condition_variable>
#include <unordered_map>

// ============================================================================
// 1. VirtualAlloc / VirtualFree (backed by mmap / munmap)
// ============================================================================
static std::mutex g_vmemMutex;
static std::unordered_map<void*, size_t> g_vmemSizes;

static constexpr uint32_t kMemCommit  = 0x00001000;
static constexpr uint32_t kMemReserve = 0x00002000;
static constexpr uint32_t kMemRelease = 0x00008000;

extern "C" void* Lin_VirtualAlloc(void* lpAddress, size_t dwSize, uint32_t flAllocationType, uint32_t flProtect) {
#if BO1_PTR32
    // 64-bit: every engine VirtualAlloc (PMem, Hunk, Z_VirtualAlloc) lands in the Ptr32 arena so
    // fastfile pointers encode as plain offsets.
    return bo1mem::Arena_VirtualAlloc(lpAddress, dwSize, flAllocationType, flProtect);
#endif
    (void)flProtect;
    if (dwSize == 0) return nullptr;

    if ((flAllocationType & kMemCommit) && !(flAllocationType & kMemReserve) && lpAddress) {
        mprotect(lpAddress, dwSize, PROT_READ | PROT_WRITE);
        return lpAddress;
    }

    int prot  = (flAllocationType & kMemCommit) ? (PROT_READ | PROT_WRITE) : PROT_NONE;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;

    void* ptr = mmap(lpAddress, dwSize, prot, flags, -1, 0);
    if (ptr == MAP_FAILED) {
        return nullptr;
    }

    std::lock_guard<std::mutex> lock(g_vmemMutex);
    g_vmemSizes[ptr] = dwSize;
    return ptr;
}

extern "C" int Lin_VirtualFree(void* lpAddress, size_t dwSize, uint32_t dwFreeType) {
    if (!lpAddress) return 0;
#if BO1_PTR32
    if (bo1mem::InArena(lpAddress))
        return bo1mem::Arena_VirtualFree(lpAddress, dwSize, dwFreeType);
#endif

    if (dwFreeType & kMemRelease) {
        size_t mappedSize = dwSize;
        {
            std::lock_guard<std::mutex> lock(g_vmemMutex);
            auto it = g_vmemSizes.find(lpAddress);
            if (it != g_vmemSizes.end()) {
                mappedSize = it->second;
                g_vmemSizes.erase(it);
            }
        }
        return (mappedSize > 0 && munmap(lpAddress, mappedSize) == 0) ? 1 : 0;
    }

    if (dwSize > 0) {
        madvise(lpAddress, dwSize, MADV_DONTNEED);
    }
    return 1;
}

// ============================================================================
// 2. Win32 Manual/Auto-Reset Events (backed by mutex + condition_variable)
// ============================================================================
struct LinEvent {
    std::mutex              mtx;
    std::condition_variable cv;
    bool                    manualReset = false;
    bool                    signaled    = false;
    uint64_t                pulses      = 0; // PulseEvent: releases the threads waiting then, without staying signaled
};

static constexpr uint32_t kWaitObject0 = 0x00000000;
static constexpr uint32_t kWaitTimeout = 0x00000102;
static constexpr uint32_t kWaitFailed  = 0xFFFFFFFF;
static constexpr uint32_t kInfinite    = 0xFFFFFFFF;

extern "C" void* Lin_CreateEvent(void* lpAttr, int bManualReset, int bInitialState, const char* lpName) {
    (void)lpAttr; (void)lpName;
    auto* ev = new LinEvent();
    ev->manualReset = (bManualReset != 0);
    ev->signaled    = (bInitialState != 0);
    return ev;
}

extern "C" int Lin_SetEvent(void* hEvent) {
    if (!hEvent) return 0;
    auto* ev = static_cast<LinEvent*>(hEvent);
    {
        std::lock_guard<std::mutex> lock(ev->mtx);
        ev->signaled = true;
    }
    if (ev->manualReset) ev->cv.notify_all();
    else                 ev->cv.notify_one();
    return 1;
}

// Windows' PulseEvent: the threads waiting at that moment go (all of them for a manual-reset event, one for an
// auto-reset one) and the event is left unsignaled. As SetEvent (what compat.h had) a manual-reset event stayed
// signaled, so every later timed wait returned at once: the job queue's idle workers never slept, two cores at 100%
extern "C" int Lin_PulseEvent(void* hEvent) {
    if (!hEvent) return 0;
    auto* ev = static_cast<LinEvent*>(hEvent);
    {
        std::lock_guard<std::mutex> lock(ev->mtx);
        ++ev->pulses;
        ev->signaled = false;
    }
    if (ev->manualReset) ev->cv.notify_all();
    else                 ev->cv.notify_one();
    return 1;
}

extern "C" int Lin_ResetEvent(void* hEvent) {
    if (!hEvent) return 0;
    auto* ev = static_cast<LinEvent*>(hEvent);
    std::lock_guard<std::mutex> lock(ev->mtx);
    ev->signaled = false;
    return 1;
}

extern "C" uint32_t Lin_WaitForSingleObject(void* hHandle, uint32_t dwMilliseconds) {
    if (!hHandle) return kWaitFailed;
    auto* ev = static_cast<LinEvent*>(hHandle);
    std::unique_lock<std::mutex> lock(ev->mtx);

    const uint64_t pulsesAtStart = ev->pulses;
    bool pulsed = false;
    auto pred = [&]() {
        if (ev->pulses != pulsesAtStart)
            pulsed = true;
        return ev->signaled || pulsed;
    };

    if (dwMilliseconds == kInfinite) {
        ev->cv.wait(lock, pred);
    } else if (dwMilliseconds == 0) {
        if (!ev->signaled) return kWaitTimeout;
    } else {
        if (!ev->cv.wait_for(lock, std::chrono::milliseconds(dwMilliseconds), pred)) {
            return kWaitTimeout;
        }
    }

    if (!ev->manualReset && !pulsed) {
        ev->signaled = false;
    }
    return kWaitObject0;
}

extern "C" void Lin_CloseEvent(void* hEvent) {
    delete static_cast<LinEvent*>(hEvent);
}

// ============================================================================
// 3. Win32 Thread Wrapper (backed by pthread)
// ============================================================================
using WinThreadProc = uint32_t (*)(void*);

struct ThreadTrampolineArgs {
    WinThreadProc fn;
    void*         param;
};

static void* ThreadTrampoline(void* raw) {
    auto* args = static_cast<ThreadTrampolineArgs*>(raw);
    WinThreadProc fn = args->fn;
    void* param      = args->param;
    delete args;
    fn(param);
    return nullptr;
}

extern "C" void* Lin_CreateThread(WinThreadProc startAddr, void* param, uint32_t* outThreadId) {
    auto* tid  = new pthread_t{};
    auto* args = new ThreadTrampolineArgs{ startAddr, param };

    if (pthread_create(tid, nullptr, ThreadTrampoline, args) != 0) {
        delete args;
        delete tid;
        return nullptr;
    }

    if (outThreadId) {
        *outThreadId = static_cast<uint32_t>((uintptr_t)(*tid));
    }
    return tid;
}

using WinStdThreadProc = uint32_t (__stdcall *)(void*);

struct LinThread {
    pthread_t               tid{};
    std::mutex              mtx;
    std::condition_variable cv;
    bool                    resumed = true;
    WinStdThreadProc        fn      = nullptr;
    void*                   param   = nullptr;
};

static void* ThreadTrampolineEx(void* raw) {
    auto* th = static_cast<LinThread*>(raw);
    {
        std::unique_lock<std::mutex> lock(th->mtx);
        th->cv.wait(lock, [th]() { return th->resumed; });
    }
    th->fn(th->param);
    return nullptr;
}

extern "C" void* Lin_CreateThreadEx(WinStdThreadProc startAddr, void* param, uint32_t creationFlags, uint32_t* outThreadId) {
    auto* th = new LinThread();
    th->resumed = ((creationFlags & 0x00000004u) == 0);
    th->fn      = startAddr;
    th->param   = param;

    if (pthread_create(&th->tid, nullptr, ThreadTrampolineEx, th) != 0) {
        delete th;
        return nullptr;
    }

    if (outThreadId) {
        *outThreadId = static_cast<uint32_t>((uintptr_t)(th->tid));
    }
    return th;
}

extern "C" uint32_t Lin_ResumeThread(void* hThread) {
    if (!hThread) return 0;
    auto* th = static_cast<LinThread*>(hThread);
    {
        std::lock_guard<std::mutex> lock(th->mtx);
        th->resumed = true;
    }
    th->cv.notify_all();
    return 1;
}

extern "C" uint32_t Lin_GetCurrentThreadId() {
    return static_cast<uint32_t>((uintptr_t)pthread_self());
}

// ============================================================================
// 4. Engine Sys_* Critical Sections, Events, Timing & Diagnostics
// ============================================================================
#include <win32/win_common.h>
#include <win32/win_main.h>
#include <win32/win_shared.h>
#include <win32/win_splash.h>
#include <win32/win_syscon.h>
#include <win32/win_mini_dumper.h>
#include <win32/win_wndproc.h>
#include <SDL3/SDL.h>
#include <cstdarg>
#include <cstdio>
#include <cmath>
#include <deque>
#include <unistd.h>

static std::recursive_mutex g_critSects[CRITSECT_COUNT];

void __cdecl Sys_EnterCriticalSection(CriticalSection critSect) {
    if (critSect >= 0 && critSect < CRITSECT_COUNT) {
        g_critSects[critSect].lock();
    }
}

void __cdecl Sys_LeaveCriticalSection(CriticalSection critSect) {
    if (critSect >= 0 && critSect < CRITSECT_COUNT) {
        g_critSects[critSect].unlock();
    }
}

bool __cdecl Sys_TryEnterCriticalSection(CriticalSection critSect) {
    if (critSect >= 0 && critSect < CRITSECT_COUNT) {
        return g_critSects[critSect].try_lock();
    }
    return false;
}

static std::mutex g_eventQueueMutex;
static std::deque<sysEvent_t> g_eventQueue;

void __cdecl Sys_QueEvent(unsigned int time, sysEventType_t type, int value, int value2, int ptrLength, void* ptr) {
    std::lock_guard<std::mutex> lock(g_eventQueueMutex);
    sysEvent_t ev{};
    ev.evTime = static_cast<int>(time);
    ev.evType = type;
    ev.evValue = value;
    ev.evValue2 = value2;
    ev.evPtrLength = ptrLength;
    ev.evPtr = ptr;
    g_eventQueue.push_back(ev);
}

sysEvent_t* __cdecl Sys_GetEvent(sysEvent_t* result) {
    if (!result) return nullptr;
    std::lock_guard<std::mutex> lock(g_eventQueueMutex);
    if (g_eventQueue.empty()) {
        std::memset(result, 0, sizeof(*result));
        result->evTime = static_cast<int>(Sys_MillisecondsRaw());
        result->evType = SE_NONE;
        return result;
    }
    *result = g_eventQueue.front();
    g_eventQueue.pop_front();
    return result;
}

unsigned int __cdecl Sys_MillisecondsRaw() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<unsigned int>(ts.tv_sec * 1000ULL + ts.tv_nsec / 1000000ULL);
}

void __cdecl Sys_SnapVector(float* v) {
    if (!v) return;
    v[0] = std::nearbyintf(v[0]);
    v[1] = std::nearbyintf(v[1]);
    v[2] = std::nearbyintf(v[2]);
}

void Sys_Error(char* error, ...) {
    va_list ap;
    va_start(ap, error);
    std::fprintf(stderr, "\n[Sys_Error] ");
    std::vfprintf(stderr, error ? error : "(null)", ap);
    std::fprintf(stderr, "\n");
    va_end(ap);
    std::fflush(stderr);
    std::_Exit(1);
}

void __cdecl Sys_Print(char* msg) {
    if (msg) {
        std::fputs(msg, stdout);
        std::fflush(stdout);
    }
}

static bool g_quitRequested = false;

void __cdecl Sys_SetQuitRequested() { g_quitRequested = true; }
bool __cdecl Sys_IsQuitRequested() { return g_quitRequested; }

#ifdef __ANDROID__
// a match the launcher started is over: back to the launcher (Com_Quit_f decides before its shutdown frees the dvars)
static bool s_quitToLauncher;
void Lin_NoteQuitTarget()
{
    extern bool g_bo1WasInGame;
    extern bool __cdecl Dvar_GetBool(const char *dvarName);
    s_quitToLauncher = g_bo1WasInGame && Dvar_GetBool("bo1_launcherchild");
    std::fprintf(stderr, "[BO1Zombies] quitting: %s\n", s_quitToLauncher ? "back to the launcher" : "closing");
}
#endif

void __cdecl Sys_Quit() {
#ifdef __ANDROID__
    // a match the launcher started is over: back to the launcher, as on the other systems (there the launcher is a
    // process of its own that waits for the game). Here the app starts again, at its launcher.
    {
        extern bool BO1And_RestartToLauncher();
        if (s_quitToLauncher && BO1And_RestartToLauncher())
        {
            std::fprintf(stderr, "[BO1Zombies] match over: restarting at the launcher\n");
            // the restart activity ends this process; in case it is slow
            SDL_Delay(3000);
        }
    }
#endif
    std::_Exit(0);
}

void __cdecl Sys_NormalExit() {
}

void __cdecl Sys_QuitWithLostDevice(int lostMs) {
    (void)lostMs;
    std::_Exit(0);
}

char* __cdecl Sys_GetClipboardData() {
    char* text = SDL_GetClipboardText();
    if (!text) return nullptr;
    char* dup = strdup(text);
    SDL_free(text);
    return dup;
}

void __cdecl Sys_LoadingKeepAlive() {}
void __cdecl Sys_DirectXFatalError() { Sys_Error(const_cast<char*>("DirectX fatal error")); }
void __cdecl Sys_OutOfMemErrorInternal(const char* filename, int line) {
    Sys_Error(const_cast<char*>("Out of memory at %s:%d"), filename ? filename : "?", line);
}

bool __cdecl Sys_IsHeadless() { return false; }
bool __cdecl Sys_IsHeadlessClient() { return false; }
void __cdecl Sys_HeadlessNoteHud(int, bool) {}
void __cdecl Sys_HeadlessTimeline(const char*) {}
void __cdecl Sys_HeadlessLevelNotify(const char*) {}
void __cdecl Sys_HeadlessLogAssert(const char* filename, int line, const char* message) {
    std::fprintf(stderr, "[ASSERT] %s:%d: %s\n", filename ? filename : "?", line, message ? message : "");
    std::fflush(stderr);
}

static dvar_t g_sysSseFallback = []() {
    dvar_t d{};
    d.name = "sys_SSE";
    d.current.enabled = false;
    d.latched.enabled = false;
    return d;
}();
const dvar_t* sys_SSE = &g_sysSseFallback;

void __cdecl Sys_ShowConsole() {}
void __cdecl Sys_HideSplashWindow() {}
void __cdecl Sys_DestroySplashWindow() {}
bool __cdecl Sys_IsMiniDumpStarted() { return false; }
void __cdecl Sys_OpenURL(const char*, int) {}
void __cdecl Sys_QuitAndStartProcess(const char*) { Sys_Quit(); }
void __cdecl Sys_UpdateHotkeyBlock() {}

int Lin_SystemMemoryMB() {
#if defined(__APPLE__)
    uint64_t bytes = 0;
    size_t len = sizeof(bytes);
    if (sysctlbyname("hw.memsize", &bytes, &len, nullptr, 0) == 0 && bytes)
        return (int)(bytes >> 20);
#else
    const long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGE_SIZE);
    if (pages > 0 && page > 0)
        return (int)(((uint64_t)pages * (uint64_t)page) >> 20);
#endif
    return 8192;
}

void __cdecl Sys_GetInfo(SysInfo* info) {
    if (!info) return;
    std::memset(info, 0, sizeof(*info));
    info->cpuGHz = 3.0;
    info->configureGHz = 3.0;
    long nprocs = sysconf(_SC_NPROCESSORS_ONLN);
    info->logicalCpuCount = (nprocs > 0) ? static_cast<int>(nprocs) : 4;
    info->physicalCpuCount = info->logicalCpuCount;
    info->sysMB = Lin_SystemMemoryMB();
    info->SSE = true;
    std::snprintf(info->gpuDescription, sizeof(info->gpuDescription), "DXVK-Native Vulkan");
    std::snprintf(info->cpuVendor, sizeof(info->cpuVendor), "Authentic");
    std::snprintf(info->cpuName, sizeof(info->cpuName), "Linux x86");
}

bool __cdecl Sys_HasConfigureChecksumChanged(int) { return false; }
bool __cdecl Sys_HasInfoChanged() { return false; }
void __cdecl Sys_ArchiveInfo(int) {}
unsigned int __cdecl Sys_FramePerfHitchMs() { return 0; }
unsigned int __cdecl Sys_HitchWatchBegin() { return 0; }
void __cdecl Sys_HitchWatchEnd() {}
void __cdecl Sys_Init() {}
