// BOZportable native Vulkan renderer: shared internals.
//
// Direct3D 9 implemented on Vulkan 1.3, the way src/metal implements it on Metal: the engine's Direct3D 9 calls go
// straight to Vulkan (no DXVK). Design:
//  - every image lives in VK_IMAGE_LAYOUT_GENERAL (one transition at creation); render-to / sample-from hazards are
//    covered by a memory barrier whenever a rendering scope ends
//  - dynamic rendering + Vulkan 1.3 dynamic state (cull, depth, stencil, topology, viewport, scissor, bias, blend
//    constants): a pipeline is only shaders + vertex layout + blend / write masks + target formats, so there are few
//  - push descriptors (VK_KHR_push_descriptor): constants come from a per-submission ring, textures as combined
//    image samplers; no descriptor pools
//  - pipelines (and the GLSL -> SPIR-V compiles) on worker threads; a draw whose pipeline is not ready is skipped
//    instead of stalling the frame (r_asyncShaders); SPIR-V and the VkPipelineCache are kept on disk
//  - a timeline semaphore numbers the submissions; resources remember the last submission that used them
#pragma once

#if defined(_WIN32)
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
// elsewhere (Linux, Android): the Direct3D 9 types from DXVK-Native's headers, the window an SDL_Window (the HWND the
// game passes around there), the surface and instance extensions from SDL
#include <d3d9.h>
#include <vulkan/vulkan.h>
#if !defined(_WIN32)
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#endif

#if defined(_MSC_VER) || defined(_WIN32)
#include <intrin.h>
#elif defined(__x86_64__)
#include <x86intrin.h>
#endif
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "vk_shader.h"

// the per-draw timing of the frame stats (ten clock reads a draw): on by default on x86 (rdtsc is a few cycles), off
// on ARM (the counter read can be slow there) unless BO1_VK_DRAWPROF=1
extern bool g_vkDrawProf;

// a raw clock (CPU ticks on x86, the virtual counter on ARM64, nanoseconds elsewhere)
inline uint64_t RawTicks()
{
#if defined(__x86_64__) || defined(_M_X64)
    return __rdtsc();
#elif defined(__aarch64__)
    uint64_t v;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
    return v;
#else
    return (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count();
#endif
}

// the clock of the draw profile: 0 when it is off
inline uint64_t ProfTicks()
{
    if (!g_vkDrawProf)
        return 0;
#if defined(__x86_64__) || defined(_M_X64)
    return __rdtsc();
#elif defined(__aarch64__)
    uint64_t v;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
    return v;
#else
    return (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count();
#endif
}

// nanoseconds for the frame stats, as cheaply as the system allows (ARM64: the virtual counter and its frequency)
inline uint64_t ProfNs()
{
#if defined(__aarch64__)
    // a multiply, not a 128-bit divide (a library call: __udivmodti4 was 5% of the render thread)
    static const double nsPerTick = [] {
        uint64_t f;
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
        return 1e9 / (double)(f ? f : 1);
    }();
    return (uint64_t)((double)RawTicks() * nsPerTick);
#else
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}

// a finished temporary file over the real one (the caches): atomic on both systems
inline void BO1Vk_ReplaceFile(const std::string &from, const std::string &to)
{
#if defined(_WIN32)
    MoveFileExA(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING);
#else
    std::rename(from.c_str(), to.c_str());
#endif
}

namespace bo1vk
{
void Log(const char *fmt, ...);

// ---------------------------------------------------------------------------------------------------------------------
// formats
struct FormatInfo
{
    VkFormat vk = VK_FORMAT_UNDEFINED;
    uint32_t bytesPerBlock = 4; // bytes per pixel, or per 4x4 block
    uint32_t blockDim = 1;
    bool depth = false;
    bool stencil = false;
    VkComponentMapping swizzle = {}; // the view's swizzle for sampling (L8, A8, X8 ...)
    VkFormat srgb = VK_FORMAT_UNDEFINED; // the sRGB twin (SRGBTEXTURE / SRGBWRITEENABLE views)
    // block-compressed formats on a GPU without BC textures (most phone GPUs): the image is stored decoded (vk is then
    // RGBA8 / R8 / RG8) while the game keeps writing the compressed layout (bytesPerBlock / blockDim stay the BC ones);
    // UploadImage decodes. 0: no, 1..5: BC1..BC5
    uint8_t decode = 0;
};
const FormatInfo &GetFormat(D3DFORMAT f);
bool FormatSupported(D3DFORMAT f);
uint32_t RowPitch(D3DFORMAT f, uint32_t width);
uint32_t RowCount(D3DFORMAT f, uint32_t height);
bool IsShadowFormat(D3DFORMAT f);

// ---------------------------------------------------------------------------------------------------------------------
// memory: blocks per memory type, first-fit free lists
struct MemBlock;
struct Allocation
{
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize offset = 0, size = 0;
    uint8_t *mapped = nullptr;
    MemBlock *block = nullptr; // null: a dedicated allocation
};
bool MemAlloc(const VkMemoryRequirements &req, VkMemoryPropertyFlags want, VkMemoryPropertyFlags fallback, bool linear,
              Allocation &out);
void MemFree(Allocation &a);

// a buffer with its memory (host-visible ones are mapped)
struct BufferAlloc
{
    VkBuffer buf = VK_NULL_HANDLE;
    Allocation mem;
    VkDeviceSize size = 0;
    uint8_t *ptr = nullptr;
};
bool CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible, BufferAlloc &out);
void DestroyBuffer(BufferAlloc &b); // immediately (the caller knows the GPU is done with it)

// ---------------------------------------------------------------------------------------------------------------------
// the Vulkan device
struct Context
{
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    VkQueue queue = VK_NULL_HANDLE;
    VkQueue presentQueue = VK_NULL_HANDLE; // a second queue of the family where there is one, else the same
    VkPhysicalDeviceProperties props = {};
    VkPhysicalDeviceMemoryProperties memProps = {};
    bool decodeBC = false;   // no BC texture support (or main/vk_decode_bc): DXT / ATI1 / ATI2 decoded on upload
    bool d24s8 = false;      // VK_FORMAT_D24_UNORM_S8_UINT usable (not on AMD): else D32_SFLOAT_S8_UINT
    bool occlusionPrecise = false; // occlusion queries count samples (D3D9 does), not just "some"
    bool hostVisibleVram = false; // a big DEVICE_LOCAL | HOST_VISIBLE heap (resizable BAR): buffers live there
    VkSemaphore timeline = VK_NULL_HANDLE; // signalled with the submission number
    PFN_vkCmdPushDescriptorSetKHR pushDescriptorSet = nullptr;
    PFN_vkWaitForPresentKHR waitForPresent = nullptr; // VK_KHR_present_wait (null without it)
    VkPipelineCache pipelineCache = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;    // set 1: the samplers (push descriptors)
    VkDescriptorSetLayout uboSetLayout = VK_NULL_HANDLE; // set 0: the constants (dynamic uniform buffers)
    // foveated rendering (VK_KHR_fragment_shading_rate with a rate image): coarser shading away from a focus point
    bool fsr = false;
    VkExtent2D fsrTexel = { 16, 16 }; // the pixels one rate texel covers
    uint8_t fsrRateMid = 5, fsrRateOuter = 10; // the rates used (KHR encoding: log2 w << 2 | log2 h): 2x2, 4x4
    uint8_t fsrRateNear = 5; // (the ring just past the focus: 2x1 where the GPU has it)
    std::string cacheDir; // SPIR-V and pipeline cache files
    char deviceName[256] = {};
    bool dumpGlsl = false; // write each translated shader to cacheDir\glsl
    bool dbgNoCull = false, dbgNoDepth = false, dbgNoScissor = false, dbgStream0Only = false, dbgWorldAlways = false, dbgWorldRed = false, dbgWorldSimpleVs = false, dbgCopyIb = false, dbgSkipAfterWorld = false, dbgPosOnly = false, dbgCopyVb = false, dbgPushAlways = false; bool mergeDraws = true; // debug switches (main\vk_validate: nocull / nodepth)
};
extern Context g_vk;

// Direct3D 9 calls can come from more than one thread (the loading screen and video playback update textures while
// the render thread draws): everything that records GPU work or changes shared state takes this lock
// a recursive lock as cheap as a plain one: the owner's nested locks are a counter, the rest a std::mutex (the
// libc recursive mutex's unlock was ~5% of the Android render thread, a lock and unlock per Direct3D call)
class DevMutex
{
  public:
    void lock()
    {
        const uintptr_t self = Self();
        if (m_owner.load(std::memory_order_relaxed) == self)
        {
            ++m_depth;
            return;
        }
        // the render thread's biased path: no atomic read-modify-write and no barrier per Direct3D call (the store
        // release of a mutex's unlock waits for every store before it to drain, ~25% of the Steam Frame's render
        // thread at ~10 calls per draw). Another thread first revokes the bias (Revoke: membarrier makes this
        // thread's stores visible and its next check see the flag), then they share the mutex until Present
        if (self == m_bias.load(std::memory_order_relaxed))
        {
            const unsigned in = m_inside.load(std::memory_order_relaxed);
            if (in)
            {
                m_inside.store(in + 1, std::memory_order_relaxed);
                return;
            }
            m_inside.store(1, std::memory_order_relaxed);
            std::atomic_signal_fence(std::memory_order_seq_cst);
            if (!m_revoked.load(std::memory_order_relaxed))
            {
                ++m_fast;
                std::atomic_signal_fence(std::memory_order_seq_cst);
                return;
            }
            m_inside.store(0, std::memory_order_relaxed);
            ++m_slowBias;
        }
        if (!m_mx.try_lock())
        {
            m_contended.fetch_add(1, std::memory_order_relaxed);
            m_mx.lock();
        }
        m_owner.store(self, std::memory_order_relaxed);
        m_depth = 1;
        if (m_bias.load(std::memory_order_relaxed) && self != m_bias.load(std::memory_order_relaxed))
            Revoke();
    }
    bool try_lock()
    {
        const uintptr_t self = Self();
        if (m_owner.load(std::memory_order_relaxed) == self)
        {
            ++m_depth;
            return true;
        }
        if (self == m_bias.load(std::memory_order_relaxed) && m_inside.load(std::memory_order_relaxed))
        {
            m_inside.store(m_inside.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            return true;
        }
        if (self == m_bias.load(std::memory_order_relaxed))
        {
            lock(); // the bias owner only waits on a short revocation
            return true;
        }
        if (!m_mx.try_lock())
            return false;
        m_owner.store(self, std::memory_order_relaxed);
        m_depth = 1;
        if (m_bias.load(std::memory_order_relaxed))
            Revoke();
        return true;
    }
    void unlock()
    {
        if (m_owner.load(std::memory_order_relaxed) != Self())
        {
            // the bias owner leaving a biased section
            std::atomic_signal_fence(std::memory_order_seq_cst);
            m_inside.store(m_inside.load(std::memory_order_relaxed) - 1, std::memory_order_relaxed);
            return;
        }
        if (--m_depth == 0)
        {
            m_owner.store(0, std::memory_order_relaxed);
            m_mx.unlock();
        }
    }
    // the render thread asks for the bias (once a frame, from Present with the lock held): granted when the system
    // has process-wide barriers (Linux membarrier), and given back for the rest of the frame on any other thread's lock
    void Rearm();
    // times a thread found it held by another (frame stats)
    uint64_t TakeContended() { return m_contended.exchange(0, std::memory_order_relaxed); }
    // frame stats: the bias owner's locks without and with the mutex, and revocations
    void TakeBiasStats(uint64_t &fast, uint64_t &slow, uint64_t &revokes)
    {
        fast = m_fast;
        slow = m_slowBias;
        revokes = m_revokes.exchange(0, std::memory_order_relaxed);
        m_fast = m_slowBias = 0;
    }

  private:
    void Revoke(); // with the mutex held by a thread that is not the bias owner
    static uintptr_t Self()
    {
        static thread_local char t_id;
        return (uintptr_t)&t_id;
    }
    std::mutex m_mx;
    std::atomic<uintptr_t> m_owner{ 0 };
    unsigned m_depth = 0;
    std::atomic<uint64_t> m_contended{ 0 };
    alignas(64) std::atomic<uintptr_t> m_bias{ 0 }; // the thread with the bias
    std::atomic<unsigned> m_revoked{ 1 };          // written with the mutex held
    std::atomic<uint64_t> m_revokes{ 0 };
    alignas(64) std::atomic<unsigned> m_inside{ 0 }; // the bias owner's depth in biased sections (its own line)
    uint64_t m_fast = 0, m_slowBias = 0;               // the bias owner's own counters
};
extern DevMutex g_devMx;
// the queue: submissions (render thread, the upscaler through the interop lock) and presents (the presenter thread)
extern std::mutex g_queueMx;
// the GPU stopped (VK_ERROR_DEVICE_LOST): nothing waits for it any more, and Present ends the game with a message
extern std::atomic<bool> g_deviceLost;
// the last pipelines built (logged when the device is lost: a new shader on the GPU is the usual cause)
void NotePipelineBuilt(uint64_t vs, uint64_t ps);
void LogRecentPipelines();
void NoteDrawCrumb(); // the renderer's current material for the device-lost report (BO1Vk_SetDrawTag)
#define DEVLOCK std::lock_guard<::bo1vk::DevMutex> devLock_(::bo1vk::g_devMx)
bool EnsureContext();

// submissions: the number being recorded (first submission is 1), and the last one the GPU has finished
extern std::atomic<uint64_t> g_recording, g_completed;
// frame stats (vk_device.cpp prints them every 300 frames): GPU waits anywhere, memory allocations, buffers / images made
extern std::atomic<uint64_t> g_statWaitNs, g_statWaits, g_statAllocs, g_statBuffers, g_statImages;
uint64_t PollCompleted();
void WaitCompleted(uint64_t value);

// destroy once the GPU has finished the current submission (or a given one)
void DeferDestroy(std::function<void()> fn, uint64_t after = 0);
void RunDeferred(bool all);
void SavePipelineCache();

// per-submission linear memory (constants, user-pointer vertices, staging for uploads), recycled when finished
struct LinearSlice
{
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    uint8_t *ptr = nullptr;
};
bool LinearAlloc(VkDeviceSize size, VkDeviceSize align, LinearSlice &out);
void LinearRetire(uint64_t submission); // the slices handed out so far belong to this submission

// ---------------------------------------------------------------------------------------------------------------------
// a COM object: reference counted, deleted at zero
template <class Iface> class Unknown : public Iface
{
  public:
    virtual ~Unknown() = default;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(Iface))
        {
            *ppv = this;
            this->AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    // the device takes and drops a reference on every shader, texture and buffer it binds: a new reference needs no
    // ordering, and a dropped one only a release, with an acquire before the delete (the full barriers of ++ / -- were
    // ~4% of the Steam Frame's render thread)
    ULONG STDMETHODCALLTYPE AddRef() override { return m_refs.fetch_add(1, std::memory_order_relaxed) + 1; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG r = m_refs.fetch_sub(1, std::memory_order_release) - 1;
        if (r == 0)
        {
            std::atomic_thread_fence(std::memory_order_acquire);
            delete this;
        }
        return r;
    }

  protected:
    std::atomic<ULONG> m_refs{ 1 };
};

uint64_t HashBytes(const void *data, size_t n, uint64_t seed = 1469598103934665603ull);
inline uint64_t Mix(uint64_t h, uint64_t v)
{
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h;
}
} // namespace bo1vk
