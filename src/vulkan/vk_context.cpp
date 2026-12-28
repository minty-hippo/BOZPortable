#include <thread>
#if defined(__linux__)
#include <linux/membarrier.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
#include <map>
// BOZportable native Vulkan renderer: the Vulkan instance and device, formats, memory, submission tracking.
#include <chrono>
#include "vk_internal.h"
#if defined(BO1Z_HAS_OPENXR)
#include "../vr/bo1_xr_vk.h"
#endif
#include <string>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>

void Com_Printf(int channel, const char *fmt, ...);

#ifdef __ANDROID__
void BO1And_VkLoadDevice(VkDevice dev); // android/and_vk.cpp
#endif

#if defined(__x86_64__) || defined(_M_X64)
bool g_vkDrawProf = true;
#else
bool g_vkDrawProf = false;
#endif

namespace bo1vk
{
void Log(const char *fmt, ...)
{
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    Com_Printf(8, "[vulkan] %s\n", buf);
}

uint64_t HashBytes(const void *data, size_t n, uint64_t h)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < n; ++i)
        h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

Context g_vk;
DevMutex g_devMx;

#if defined(__linux__)
// a process-wide barrier: every thread of the game runs a full memory barrier before this returns (registered once)
static int Membarrier(int cmd)
{
    return (int)syscall(__NR_membarrier, cmd, 0, 0);
}
static bool BiasSupported()
{
    static const bool ok = [] {
        if (getenv("BO1_VK_NOBIAS"))
            return false;
        const int cmds = Membarrier(MEMBARRIER_CMD_QUERY);
        if (cmds < 0 || !(cmds & MEMBARRIER_CMD_PRIVATE_EXPEDITED))
            return false;
        return Membarrier(MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED) == 0;
    }();
    return ok;
}
static void ProcessBarrier()
{
    Membarrier(MEMBARRIER_CMD_PRIVATE_EXPEDITED);
}
#elif defined(_WIN32)
// Windows' process-wide barrier: every processor running a thread of the game flushes its writes and runs a full
// barrier (FlushProcessWriteBuffers: what .NET's garbage collector uses for the same handshake)
static bool BiasSupported()
{
    static const bool ok = !getenv("BO1_VK_NOBIAS");
    return ok;
}
static void ProcessBarrier()
{
    FlushProcessWriteBuffers();
}
#else
static bool BiasSupported() { return false; }
static void ProcessBarrier() {}
#endif

void DevMutex::Rearm()
{
    // the caller holds the lock: as the mutex's owner (a biased lock's caller is already the bias owner and unrevoked)
    const uintptr_t self = Self();
    if (m_owner.load(std::memory_order_relaxed) != self)
        return;
    if (!m_bias.load(std::memory_order_relaxed))
    {
        if (!BiasSupported())
            return;
        m_bias.store(self, std::memory_order_relaxed);
    }
    if (m_bias.load(std::memory_order_relaxed) == self)
        m_revoked.store(0, std::memory_order_relaxed); // published by the mutex's unlock
}

void DevMutex::Revoke()
{
    // another thread holds the mutex: the bias owner's next lock takes the mutex too, once it is out of the section
    // it may be in (its stores in there visible to this thread after the second barrier)
    if (m_revoked.load(std::memory_order_relaxed))
        return;
    m_revoked.store(1, std::memory_order_seq_cst);
    ProcessBarrier();
    for (int spin = 0; m_inside.load(std::memory_order_relaxed); ++spin)
    {
        if (spin < 64)
            std::this_thread::yield();
        else
            std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    ProcessBarrier();
    std::atomic_thread_fence(std::memory_order_seq_cst);
    m_revokes.fetch_add(1, std::memory_order_relaxed);
}

std::mutex g_queueMx;
std::atomic<bool> g_deviceLost{ false };

static std::mutex s_recentMx;
static uint64_t s_recentPipes[16][2];
static unsigned s_recentNext;

void NotePipelineBuilt(uint64_t vs, uint64_t ps)
{
    std::lock_guard<std::mutex> lk(s_recentMx);
    s_recentPipes[s_recentNext % 16][0] = vs;
    s_recentPipes[s_recentNext % 16][1] = ps;
    ++s_recentNext;
}

void LogUnfinishedDraws();
void LogRecentPipelines()
{
    LogUnfinishedDraws();
    std::lock_guard<std::mutex> lk(s_recentMx);
    const unsigned n = s_recentNext < 16 ? s_recentNext : 16;
    for (unsigned k = 0; k < n; ++k)
    {
        const unsigned i = (s_recentNext - n + k) % 16;
        Log("recent pipeline %u: vs %016llx ps %016llx", k, (unsigned long long)s_recentPipes[i][0],
            (unsigned long long)s_recentPipes[i][1]);
    }
}
std::atomic<uint64_t> g_recording{ 1 }, g_completed{ 0 };

// breadcrumbs for a device lost: the materials the draws came from (the renderer names its material, R_SetMaterial),
// with the submission that recorded them. After a device lost, the ones of the submissions the GPU never finished say
// what it was drawing when it stopped.
static const char *volatile s_drawTag;
struct DrawCrumb
{
    uint64_t submission;
    const char *tag;
};
static DrawCrumb s_crumbs[1024];
static unsigned s_crumbNext;
static const char *s_lastCrumb;
static uint64_t s_lastCrumbSub;

void SetDrawTag(const char *tag)
{
    s_drawTag = tag;
}

void NoteDrawCrumb()
{
    const char *tag = s_drawTag;
    const uint64_t sub = g_recording.load();
    if (!tag || (tag == s_lastCrumb && sub == s_lastCrumbSub))
        return;
    s_lastCrumb = tag;
    s_lastCrumbSub = sub;
    s_crumbs[s_crumbNext++ % 1024] = { sub, tag };
}

void LogUnfinishedDraws()
{
    const uint64_t done = g_completed.load();
    const unsigned n = s_crumbNext < 1024 ? s_crumbNext : 1024;
    unsigned shown = 0;
    Log("completed submission %llu, recording %llu; the draws of the unfinished submissions (oldest first):",
        (unsigned long long)done, (unsigned long long)g_recording.load());
    for (unsigned k = 0; k < n && shown < 120; ++k)
    {
        const DrawCrumb &c = s_crumbs[(s_crumbNext - n + k) % 1024];
        if (c.submission > done && c.tag)
        {
            Log("  submission %llu: %s", (unsigned long long)c.submission, c.tag);
            ++shown;
        }
    }
    if (!shown)
        Log("  (none recorded)");
}
std::atomic<uint64_t> g_statWaitNs{ 0 }, g_statWaits{ 0 }, g_statAllocs{ 0 }, g_statBuffers{ 0 }, g_statImages{ 0 };

// ---------------------------------------------------------------------------------------------------------------------
// formats
static VkComponentMapping Swz(VkComponentSwizzle r, VkComponentSwizzle g, VkComponentSwizzle b, VkComponentSwizzle a)
{
    return { r, g, b, a };
}

const FormatInfo &GetFormat(D3DFORMAT f)
{
    static std::unordered_map<uint32_t, FormatInfo> table;
    static std::once_flag once;
    std::call_once(once, [] {
        const auto I = VK_COMPONENT_SWIZZLE_IDENTITY, R = VK_COMPONENT_SWIZZLE_R, G = VK_COMPONENT_SWIZZLE_G,
                   ONE = VK_COMPONENT_SWIZZLE_ONE, ZERO = VK_COMPONENT_SWIZZLE_ZERO;
        auto add = [&](D3DFORMAT d, VkFormat v, uint32_t bpb, uint32_t dim, VkComponentMapping sw = {}, VkFormat srgb = VK_FORMAT_UNDEFINED) {
            FormatInfo fi;
            fi.vk = v;
            fi.bytesPerBlock = bpb;
            fi.blockDim = dim;
            fi.swizzle = sw;
            fi.srgb = srgb;
            table[(uint32_t)d] = fi;
        };
        add(D3DFMT_A8R8G8B8, VK_FORMAT_B8G8R8A8_UNORM, 4, 1, {}, VK_FORMAT_B8G8R8A8_SRGB);
        add(D3DFMT_X8R8G8B8, VK_FORMAT_B8G8R8A8_UNORM, 4, 1, Swz(I, I, I, ONE), VK_FORMAT_B8G8R8A8_SRGB);
        add(D3DFMT_A8B8G8R8, VK_FORMAT_R8G8B8A8_UNORM, 4, 1, {}, VK_FORMAT_R8G8B8A8_SRGB);
        add(D3DFMT_X8B8G8R8, VK_FORMAT_R8G8B8A8_UNORM, 4, 1, Swz(I, I, I, ONE), VK_FORMAT_R8G8B8A8_SRGB);
        add(D3DFMT_R5G6B5, VK_FORMAT_R5G6B5_UNORM_PACK16, 2, 1);
        add(D3DFMT_A1R5G5B5, VK_FORMAT_A1R5G5B5_UNORM_PACK16, 2, 1);
        add(D3DFMT_A4R4G4B4, VK_FORMAT_A4R4G4B4_UNORM_PACK16, 2, 1);
        add(D3DFMT_A2R10G10B10, VK_FORMAT_A2R10G10B10_UNORM_PACK32, 4, 1);
        add(D3DFMT_A2B10G10R10, VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, 1);
        add(D3DFMT_A8, VK_FORMAT_R8_UNORM, 1, 1, Swz(ZERO, ZERO, ZERO, R));
        add(D3DFMT_L8, VK_FORMAT_R8_UNORM, 1, 1, Swz(R, R, R, ONE));
        add(D3DFMT_A8L8, VK_FORMAT_R8G8_UNORM, 2, 1, Swz(R, R, R, G));
        add(D3DFMT_L16, VK_FORMAT_R16_UNORM, 2, 1, Swz(R, R, R, ONE));
        add(D3DFMT_V8U8, VK_FORMAT_R8G8_SNORM, 2, 1, Swz(I, I, ONE, ONE));
        add(D3DFMT_G16R16, VK_FORMAT_R16G16_UNORM, 4, 1, Swz(I, I, ONE, ONE));
        add(D3DFMT_A16B16G16R16, VK_FORMAT_R16G16B16A16_UNORM, 8, 1);
        add(D3DFMT_R16F, VK_FORMAT_R16_SFLOAT, 2, 1, Swz(I, ONE, ONE, ONE));
        add(D3DFMT_G16R16F, VK_FORMAT_R16G16_SFLOAT, 4, 1, Swz(I, I, ONE, ONE));
        add(D3DFMT_A16B16G16R16F, VK_FORMAT_R16G16B16A16_SFLOAT, 8, 1);
        add(D3DFMT_R32F, VK_FORMAT_R32_SFLOAT, 4, 1, Swz(I, ONE, ONE, ONE));
        add(D3DFMT_G32R32F, VK_FORMAT_R32G32_SFLOAT, 8, 1, Swz(I, I, ONE, ONE));
        add(D3DFMT_A32B32G32R32F, VK_FORMAT_R32G32B32A32_SFLOAT, 16, 1);
        if (!g_vk.decodeBC)
        {
            add(D3DFMT_DXT1, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 8, 4, {}, VK_FORMAT_BC1_RGBA_SRGB_BLOCK);
            add(D3DFMT_DXT2, VK_FORMAT_BC2_UNORM_BLOCK, 16, 4, {}, VK_FORMAT_BC2_SRGB_BLOCK);
            add(D3DFMT_DXT3, VK_FORMAT_BC2_UNORM_BLOCK, 16, 4, {}, VK_FORMAT_BC2_SRGB_BLOCK);
            add(D3DFMT_DXT4, VK_FORMAT_BC3_UNORM_BLOCK, 16, 4, {}, VK_FORMAT_BC3_SRGB_BLOCK);
            add(D3DFMT_DXT5, VK_FORMAT_BC3_UNORM_BLOCK, 16, 4, {}, VK_FORMAT_BC3_SRGB_BLOCK);
            add((D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '1'), VK_FORMAT_BC4_UNORM_BLOCK, 8, 4, Swz(R, R, R, R));
            add((D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '2'), VK_FORMAT_BC5_UNORM_BLOCK, 16, 4, Swz(I, I, ONE, ONE));
        }
        else
        {
            // no BC textures on this GPU: stored decoded (the game's view of the format is unchanged)
            auto dec = [&](D3DFORMAT d, VkFormat v, uint32_t bpb, uint8_t kind, VkComponentMapping sw, VkFormat srgb) {
                add(d, v, bpb, 4, sw, srgb);
                table[(uint32_t)d].decode = kind;
            };
            dec(D3DFMT_DXT1, VK_FORMAT_R8G8B8A8_UNORM, 8, 1, {}, VK_FORMAT_R8G8B8A8_SRGB);
            dec(D3DFMT_DXT2, VK_FORMAT_R8G8B8A8_UNORM, 16, 2, {}, VK_FORMAT_R8G8B8A8_SRGB);
            dec(D3DFMT_DXT3, VK_FORMAT_R8G8B8A8_UNORM, 16, 2, {}, VK_FORMAT_R8G8B8A8_SRGB);
            dec(D3DFMT_DXT4, VK_FORMAT_R8G8B8A8_UNORM, 16, 3, {}, VK_FORMAT_R8G8B8A8_SRGB);
            dec(D3DFMT_DXT5, VK_FORMAT_R8G8B8A8_UNORM, 16, 3, {}, VK_FORMAT_R8G8B8A8_SRGB);
            dec((D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '1'), VK_FORMAT_R8_UNORM, 8, 4, Swz(R, R, R, R), VK_FORMAT_UNDEFINED);
            dec((D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '2'), VK_FORMAT_R8G8_UNORM, 16, 5, Swz(I, I, ONE, ONE),
                VK_FORMAT_UNDEFINED);
        }
        // depth: D24S8 where the GPU has it (not AMD), else 32-bit float + stencil
        const VkFormat d24 = g_vk.d24s8 ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
        for (D3DFORMAT d : { D3DFMT_D24S8, D3DFMT_D24X8, D3DFMT_D24FS8, D3DFMT_D32, D3DFMT_D32F_LOCKABLE,
                             (D3DFORMAT)MAKEFOURCC('I', 'N', 'T', 'Z'), (D3DFORMAT)MAKEFOURCC('D', 'F', '2', '4') })
        {
            add(d, d24, 4, 1, Swz(R, R, R, R));
            table[(uint32_t)d].depth = table[(uint32_t)d].stencil = true;
        }
        for (D3DFORMAT d : { D3DFMT_D16, D3DFMT_D16_LOCKABLE, (D3DFORMAT)MAKEFOURCC('D', 'F', '1', '6') })
        {
            add(d, VK_FORMAT_D16_UNORM, 2, 1, Swz(R, R, R, R));
            table[(uint32_t)d].depth = true;
        }
        // NULL: a render target with no memory (depth-only passes)
        add((D3DFORMAT)MAKEFOURCC('N', 'U', 'L', 'L'), VK_FORMAT_UNDEFINED, 0, 1);
    });
    static const FormatInfo kUnknown;
    auto it = table.find((uint32_t)f);
    return it != table.end() ? it->second : kUnknown;
}

bool FormatSupported(D3DFORMAT f)
{
    return GetFormat(f).vk != VK_FORMAT_UNDEFINED || f == (D3DFORMAT)MAKEFOURCC('N', 'U', 'L', 'L');
}

uint32_t RowPitch(D3DFORMAT f, uint32_t width)
{
    const FormatInfo &fi = GetFormat(f);
    const uint32_t blocks = (width + fi.blockDim - 1) / fi.blockDim;
    return std::max(1u, blocks) * std::max(1u, fi.bytesPerBlock);
}

uint32_t RowCount(D3DFORMAT f, uint32_t height)
{
    const FormatInfo &fi = GetFormat(f);
    return std::max(1u, (height + fi.blockDim - 1) / fi.blockDim);
}

bool IsShadowFormat(D3DFORMAT f)
{
    // the depth formats Direct3D 9 drivers sample with a hardware comparison (INTZ / DF24 / DF16 read raw depth)
    return f == D3DFMT_D24S8 || f == D3DFMT_D24X8 || f == D3DFMT_D16 || f == D3DFMT_D24FS8;
}

// ---------------------------------------------------------------------------------------------------------------------
// memory
struct MemBlock
{
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    uint32_t type = 0;
    bool linear = false;
    uint8_t *mapped = nullptr;
    std::map<VkDeviceSize, VkDeviceSize> free; // offset -> size
    VkDeviceSize used = 0;
};
static std::mutex s_memMx;
static std::vector<std::unique_ptr<MemBlock>> s_blocks;

static int FindMemoryType(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < g_vk.memProps.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (g_vk.memProps.memoryTypes[i].propertyFlags & want) == want)
            return (int)i;
    return -1;
}

static bool AllocFromBlocks(const VkMemoryRequirements &req, uint32_t type, bool linear, Allocation &out)
{
    for (auto &b : s_blocks)
    {
        if (b->type != type || b->linear != linear)
            continue;
        for (auto it = b->free.begin(); it != b->free.end(); ++it)
        {
            const VkDeviceSize start = (it->first + req.alignment - 1) / req.alignment * req.alignment;
            const VkDeviceSize end = it->first + it->second;
            if (start + req.size > end)
                continue;
            const VkDeviceSize fOff = it->first, fEnd = end;
            b->free.erase(it);
            if (start > fOff)
                b->free[fOff] = start - fOff;
            if (fEnd > start + req.size)
                b->free[start + req.size] = fEnd - (start + req.size);
            out.mem = b->mem;
            out.offset = start;
            out.size = req.size;
            out.block = b.get();
            out.mapped = b->mapped ? b->mapped + start : nullptr;
            b->used += req.size;
            return true;
        }
    }
    return false;
}

bool MemAlloc(const VkMemoryRequirements &req, VkMemoryPropertyFlags want, VkMemoryPropertyFlags fallback, bool linear,
              Allocation &out)
{
    out = Allocation();
    int type = FindMemoryType(req.memoryTypeBits, want);
    if (type < 0 && fallback)
        type = FindMemoryType(req.memoryTypeBits, fallback);
    if (type < 0)
        return false;
    const bool host = (g_vk.memProps.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
    const VkDeviceSize blockSize = host ? (32ull << 20) : (64ull << 20);
    std::lock_guard<std::mutex> lock(s_memMx);
    if (req.size <= blockSize / 2)
    {
        if (AllocFromBlocks(req, (uint32_t)type, linear, out))
            return true;
        auto b = std::make_unique<MemBlock>();
        VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        ai.allocationSize = blockSize;
        ai.memoryTypeIndex = (uint32_t)type;
        if ((++g_statAllocs, vkAllocateMemory(g_vk.dev, &ai, nullptr, &b->mem)) == VK_SUCCESS)
        {
            b->size = blockSize;
            b->type = (uint32_t)type;
            b->linear = linear;
            b->free[0] = blockSize;
            if (host)
                vkMapMemory(g_vk.dev, b->mem, 0, VK_WHOLE_SIZE, 0, (void **)&b->mapped);
            s_blocks.push_back(std::move(b));
            if (AllocFromBlocks(req, (uint32_t)type, linear, out))
                return true;
        }
    }
    // a dedicated allocation (big, or no room for a new block)
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = (uint32_t)type;
    ++g_statAllocs;
    if (vkAllocateMemory(g_vk.dev, &ai, nullptr, &out.mem) != VK_SUCCESS)
        return false;
    out.offset = 0;
    out.size = req.size;
    if (host)
        vkMapMemory(g_vk.dev, out.mem, 0, VK_WHOLE_SIZE, 0, (void **)&out.mapped);
    return true;
}

void MemFree(Allocation &a)
{
    if (!a.mem)
        return;
    if (!a.block)
    {
        vkFreeMemory(g_vk.dev, a.mem, nullptr);
        a = Allocation();
        return;
    }
    std::lock_guard<std::mutex> lock(s_memMx);
    MemBlock *b = a.block;
    VkDeviceSize off = a.offset, size = a.size;
    b->used -= size;
    // merge with the neighbours
    auto next = b->free.lower_bound(off);
    if (next != b->free.end() && off + size == next->first)
    {
        size += next->second;
        next = b->free.erase(next);
    }
    if (next != b->free.begin())
    {
        auto prev = std::prev(next);
        if (prev->first + prev->second == off)
        {
            off = prev->first;
            size += prev->second;
            b->free.erase(prev);
        }
    }
    b->free[off] = size;
    a = Allocation();
}

bool CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible, BufferAlloc &out)
{
    out = BufferAlloc();
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = std::max<VkDeviceSize>(size, 16);
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ++g_statBuffers;
    if (vkCreateBuffer(g_vk.dev, &bi, nullptr, &out.buf) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(g_vk.dev, out.buf, &req);
    bool ok;
    if (hostVisible)
    {
        // resizable BAR: buffers in VRAM the CPU writes directly; else system memory the GPU reads over PCIe
        const VkMemoryPropertyFlags coherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        // an integrated GPU (phones, handhelds: one memory for both): CPU-cached memory where there is some. Buffers
        // are read back by the CPU (a renamed buffer keeps its old contents: a copy of the whole buffer), and reads of
        // uncached memory are slow there - on Adreno that copy alone was 40% of the render thread
        ok = false;
        if (g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU)
            ok = MemAlloc(req, coherent | VK_MEMORY_PROPERTY_HOST_CACHED_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                          coherent | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, true, out.mem);
        if (!ok)
            ok = g_vk.hostVisibleVram ? MemAlloc(req, coherent | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, coherent, true, out.mem)
                                      : MemAlloc(req, coherent, 0, true, out.mem);
    }
    else
        ok = MemAlloc(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, true, out.mem);
    if (!ok || vkBindBufferMemory(g_vk.dev, out.buf, out.mem.mem, out.mem.offset) != VK_SUCCESS)
    {
        vkDestroyBuffer(g_vk.dev, out.buf, nullptr);
        MemFree(out.mem);
        out = BufferAlloc();
        return false;
    }
    out.size = size;
    out.ptr = out.mem.mapped;
    return true;
}

void DestroyBuffer(BufferAlloc &b)
{
    if (b.buf)
        vkDestroyBuffer(g_vk.dev, b.buf, nullptr);
    MemFree(b.mem);
    b = BufferAlloc();
}

// ---------------------------------------------------------------------------------------------------------------------
// submissions and deferred destruction
uint64_t PollCompleted()
{
    // asking the driver is a kernel call on some systems (an ioctl on Adreno: buffer locks asking for every lock were
    // 46% of the render thread there): ask at most every 200 us, else the last answer (older is safe: lower, so
    // buffers are renamed rather than overwritten)
    static std::atomic<uint64_t> s_lastAsk{ 0 };
    // (the clock itself only every 8th call: reading it is slow on some ARM systems, the Steam Frame's among them)
    static thread_local unsigned t_calls;
    if (++t_calls & 7)
        return g_completed.load();
    const uint64_t now = ProfNs();
    const uint64_t last = s_lastAsk.load(std::memory_order_relaxed);
    if (now - last < 200000ull && now >= last)
        return g_completed.load();
    s_lastAsk.store(now, std::memory_order_relaxed);
    uint64_t v = 0;
    if (g_vk.timeline && vkGetSemaphoreCounterValue(g_vk.dev, g_vk.timeline, &v) == VK_SUCCESS)
    {
        uint64_t cur = g_completed.load();
        while (v > cur && !g_completed.compare_exchange_weak(cur, v))
            ;
    }
    return g_completed.load();
}

void WaitCompleted(uint64_t value)
{
    if (value == 0 || g_deviceLost || PollCompleted() >= value)
        return;
    // a value that was never submitted would never signal: wait for the last submission instead
    const uint64_t submitted = g_recording.load() - 1;
    if (value > submitted)
    {
        static int s_logged;
        if (s_logged++ < 3)
            Log("wait for submission %llu, which isn't submitted yet (last %llu)", (unsigned long long)value,
                (unsigned long long)submitted);
        value = submitted;
        if (value == 0 || PollCompleted() >= value)
            return;
    }
    VkSemaphoreWaitInfo wi = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
    wi.semaphoreCount = 1;
    wi.pSemaphores = &g_vk.timeline;
    wi.pValues = &value;
    const auto w0 = std::chrono::steady_clock::now();
    // waits in slices: a lost device never signals
    for (;;)
    {
        const VkResult wr = vkWaitSemaphores(g_vk.dev, &wi, 500000000ull);
        if (wr == VK_SUCCESS)
            break;
        if (wr == VK_ERROR_DEVICE_LOST || g_deviceLost)
        {
            g_deviceLost = true;
            break;
        }
    }
    g_statWaitNs += (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - w0).count();
    ++g_statWaits;
    // waited for it: done (no need to ask the driver)
    if (!g_deviceLost)
    {
        uint64_t cur = g_completed.load();
        while (value > cur && !g_completed.compare_exchange_weak(cur, value))
            ;
    }
}

struct Deferred
{
    uint64_t after;
    std::function<void()> fn;
};
static std::mutex s_defMx;
static std::deque<Deferred> s_deferred;

void DeferDestroy(std::function<void()> fn, uint64_t after)
{
    if (!after)
        after = g_recording.load();
    std::lock_guard<std::mutex> lock(s_defMx);
    s_deferred.push_back({ after, std::move(fn) });
}

void RunDeferred(bool all)
{
    const uint64_t done = PollCompleted();
    std::vector<std::function<void()>> run;
    {
        std::lock_guard<std::mutex> lock(s_defMx);
        for (auto it = s_deferred.begin(); it != s_deferred.end();)
        {
            if (all || it->after <= done)
            {
                run.push_back(std::move(it->fn));
                it = s_deferred.erase(it);
            }
            else
                ++it;
        }
    }
    for (auto &f : run)
        f();
}

// per-submission linear memory: 8 MB chunks, recycled once their submission is finished
struct LinearChunk
{
    BufferAlloc b;
    VkDeviceSize used = 0;
    uint64_t submission = 0; // 0: in use by the recording submission
    bool dedicated = false;
};
static std::mutex s_linMx;
static std::vector<std::unique_ptr<LinearChunk>> s_chunks;
static LinearChunk *s_cur = nullptr;
static std::vector<LinearChunk *> s_curList;
static const VkDeviceSize kChunk = 8ull << 20;

bool LinearAlloc(VkDeviceSize size, VkDeviceSize align, LinearSlice &out)
{
    std::lock_guard<std::mutex> lock(s_linMx);
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                     VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                     VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (size > kChunk / 2)
    {
        auto c = std::make_unique<LinearChunk>();
        if (!CreateBuffer(size, usage, true, c->b))
            return false;
        c->dedicated = true;
        c->used = size;
        out.buf = c->b.buf;
        out.offset = 0;
        out.ptr = c->b.ptr;
        s_curList.push_back(c.get());
        s_chunks.push_back(std::move(c));
        return true;
    }
    if (s_cur)
    {
        const VkDeviceSize off = (s_cur->used + align - 1) / align * align;
        if (off + size <= kChunk)
        {
            s_cur->used = off + size;
            out.buf = s_cur->b.buf;
            out.offset = off;
            out.ptr = s_cur->b.ptr + off;
            return true;
        }
    }
    // a free chunk, else a new one
    const uint64_t done = PollCompleted();
    s_cur = nullptr;
    for (auto &c : s_chunks)
        if (!c->dedicated && c->submission && c->submission <= done)
        {
            s_cur = c.get();
            break;
        }
    if (!s_cur)
    {
        auto c = std::make_unique<LinearChunk>();
        if (!CreateBuffer(kChunk, usage, true, c->b))
            return false;
        s_cur = c.get();
        s_chunks.push_back(std::move(c));
    }
    s_cur->submission = 0;
    s_cur->used = size;
    s_curList.push_back(s_cur);
    out.buf = s_cur->b.buf;
    out.offset = 0;
    out.ptr = s_cur->b.ptr;
    return true;
}

void LinearRetire(uint64_t submission)
{
    std::lock_guard<std::mutex> lock(s_linMx);
    for (LinearChunk *c : s_curList)
        c->submission = submission;
    s_curList.clear();
    s_cur = nullptr;
    // dedicated chunks go once finished
    const uint64_t done = PollCompleted();
    for (auto it = s_chunks.begin(); it != s_chunks.end();)
    {
        if ((*it)->dedicated && (*it)->submission && (*it)->submission <= done)
        {
            DestroyBuffer((*it)->b);
            it = s_chunks.erase(it);
        }
        else
            ++it;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// instance and device
static bool HasExt(const std::vector<VkExtensionProperties> &exts, const char *name)
{
    for (auto &e : exts)
        if (!strcmp(e.extensionName, name))
            return true;
    return false;
}

static std::string CacheDir()
{
    char path[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::filesystem::path p(path);
    p = p.parent_path() / "main" / "vkcache";
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
    return p.string();
}

static void LoadPipelineCache()
{
    std::vector<char> data;
    if (FILE *f = fopen((g_vk.cacheDir + "/pipelines.bin").c_str(), "rb"))
    {
        fseek(f, 0, SEEK_END);
        const long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (n > 0)
        {
            data.resize((size_t)n);
            if (fread(data.data(), 1, (size_t)n, f) != (size_t)n)
                data.clear();
        }
        fclose(f);
    }
    VkPipelineCacheCreateInfo ci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
    ci.initialDataSize = data.size();
    ci.pInitialData = data.empty() ? nullptr : data.data();
    if (vkCreatePipelineCache(g_vk.dev, &ci, nullptr, &g_vk.pipelineCache) != VK_SUCCESS)
    {
        ci.initialDataSize = 0; // stale (another driver): start empty
        ci.pInitialData = nullptr;
        vkCreatePipelineCache(g_vk.dev, &ci, nullptr, &g_vk.pipelineCache);
    }
    Log("pipeline cache: %zu KB from disk", data.size() / 1024);
}

void SavePipelineCache()
{
    if (!g_vk.pipelineCache)
        return;
    size_t n = 0;
    if (vkGetPipelineCacheData(g_vk.dev, g_vk.pipelineCache, &n, nullptr) != VK_SUCCESS || !n)
        return;
    std::vector<char> data(n);
    if (vkGetPipelineCacheData(g_vk.dev, g_vk.pipelineCache, &n, data.data()) != VK_SUCCESS)
        return;
    const std::string tmp = g_vk.cacheDir + "/pipelines.tmp";
    if (FILE *f = fopen(tmp.c_str(), "wb"))
    {
        fwrite(data.data(), 1, n, f);
        fclose(f);
        BO1Vk_ReplaceFile(tmp, g_vk.cacheDir + "/pipelines.bin");
    }
}

// an environment variable as Windows has it (getenv reads the C runtime's copy, which SetEnvironmentVariable misses)
static std::string EnvVar(const char *name)
{
    char buf[512] = {};
    const DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    return n && n < sizeof(buf) ? std::string(buf, n) : std::string();
}

// validation (BO1_VK_VALIDATE, or a main\vk_validate file next to the game): its errors go to the game's log
static VKAPI_ATTR VkBool32 VKAPI_CALL ValidationMessage(VkDebugUtilsMessageSeverityFlagBitsEXT sev,
                                                        VkDebugUtilsMessageTypeFlagsEXT,
                                                        const VkDebugUtilsMessengerCallbackDataEXT *d, void *)
{
    // each kind of message (its id) a few times, so one repeated error does not hide the others
    static std::mutex mx;
    static std::map<int32_t, int> seen;
    static int total = 0;
    if (!(sev & (VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)))
        return VK_FALSE;
    std::lock_guard<std::mutex> lk(mx);
    int &n = seen[d->messageIdNumber];
    ++n;
    if (n == 10 || n == 100 || n == 1000 || n == 10000)
        Log("validation [%s]: seen %d times", d->pMessageIdName ? d->pMessageIdName : "?", n);
    if (n > 3 || total >= 600)
        return VK_FALSE;
    ++total;
    Log("validation%s [%s x%d]: %.1200s", (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ? "" : " (warning)",
        d->pMessageIdName ? d->pMessageIdName : "?", n, d->pMessage ? d->pMessage : "");
    return VK_FALSE;
}

static bool s_validateSync;
static bool ValidationWanted()
{
    if (!EnvVar("BO1_VK_VALIDATE").empty())
        return true;
    char exe[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string dir = exe;
    dir = dir.substr(0, dir.find_last_of("\\/") + 1);
    const std::string path = dir + "main/vk_validate";
    FILE *f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    // "gpu" in the file: also check what shaders read and write (GPU-assisted validation, slow)
    char buf[64] = {};
    fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    g_vk.dumpGlsl = strstr(buf, "glsl") != nullptr;
    g_vk.dbgNoCull = strstr(buf, "nocull") != nullptr;
    g_vk.dbgNoDepth = strstr(buf, "nodepth") != nullptr;
    g_vk.dbgNoScissor = strstr(buf, "noscissor") != nullptr;
    g_vk.dbgStream0Only = strstr(buf, "stream0") != nullptr;
    g_vk.dbgWorldAlways = strstr(buf, "worldalways") != nullptr;
    g_vk.dbgWorldRed = strstr(buf, "worldred") != nullptr;
    g_vk.dbgWorldSimpleVs = strstr(buf, "simplevs") != nullptr;
    g_vk.dbgCopyIb = strstr(buf, "copyib") != nullptr;
    g_vk.dbgSkipAfterWorld = strstr(buf, "skipafter") != nullptr;
    g_vk.dbgPosOnly = strstr(buf, "posonly") != nullptr;
    g_vk.dbgCopyVb = strstr(buf, "copyvb") != nullptr;
    g_vk.dbgPushAlways = strstr(buf, "pushalways") != nullptr;
    if (strstr(buf, "gpu"))
        SetEnvironmentVariableA("VK_KHRONOS_VALIDATION_VALIDATE_GPU_BASED", "GPU_BASED_GPU_ASSISTED");
    // "sync": also synchronization validation (hazards between reads and writes on the GPU)
    s_validateSync = strstr(buf, "sync") != nullptr;
    return true;
}

bool EnsureContext()
{
    if (g_vk.dev)
        return true;
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "BOZportable";
    app.pEngineName = "BOZportable";
    app.apiVersion = VK_API_VERSION_1_3;
    // the window system's extensions, then (with validation) debug utils
    std::vector<const char *> instExts;
#if defined(_WIN32)
    instExts = { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME };
#else
    {
        Uint32 n = 0;
        const char *const *sdlExts = SDL_Vulkan_GetInstanceExtensions(&n);
        if (!sdlExts)
        {
            Log("SDL has no Vulkan instance extensions (%s)", SDL_GetError());
            return false;
        }
        instExts.assign(sdlExts, sdlExts + n);
    }
#endif
    const uint32_t baseExts = (uint32_t)instExts.size();
    instExts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = baseExts;
    ici.ppEnabledExtensionNames = instExts.data();
    const char *validation = "VK_LAYER_KHRONOS_validation";
    const bool validate = ValidationWanted();
    VkValidationFeatureEnableEXT syncFeature = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
    VkValidationFeaturesEXT features = { VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT };
    if (validate)
    {
        ici.enabledLayerCount = 1;
        ici.ppEnabledLayerNames = &validation;
        ici.enabledExtensionCount = baseExts + 1;
        if (s_validateSync)
        {
            features.enabledValidationFeatureCount = 1;
            features.pEnabledValidationFeatures = &syncFeature;
            ici.pNext = &features;
        }
    }
#if defined(BO1Z_HAS_OPENXR)
    // VR: the instance made through the headset's runtime (it adds the extensions it needs)
    const bool xr = bo1xr::Enabled();
    auto createInstance = [xr](const VkInstanceCreateInfo *ci, VkInstance *out) {
        return xr ? bo1xr::CreateVkInstance(ci, out) : vkCreateInstance(ci, nullptr, out);
    };
#else
    auto createInstance = [](const VkInstanceCreateInfo *ci, VkInstance *out) { return vkCreateInstance(ci, nullptr, out); };
#endif
    if (createInstance(&ici, &g_vk.instance) != VK_SUCCESS && validate)
    {
        Log("validation layer unavailable (install the Vulkan SDK)");
        ici.enabledLayerCount = 0;
        ici.enabledExtensionCount = baseExts;
        ici.pNext = nullptr;
        g_vk.instance = VK_NULL_HANDLE;
        createInstance(&ici, &g_vk.instance);
    }
    if (!g_vk.instance)
    {
        Log("no Vulkan 1.3 instance");
        return false;
    }
    if (validate && ici.enabledLayerCount)
    {
        auto create = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g_vk.instance, "vkCreateDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerCreateInfoEXT mi = { VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
        mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
        mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
        mi.pfnUserCallback = ValidationMessage;
        VkDebugUtilsMessengerEXT m = VK_NULL_HANDLE;
        if (create)
            create(g_vk.instance, &mi, nullptr, &m);
        Log("validation layer on%s", s_validateSync ? " (with synchronization validation)" : "");
    }
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(g_vk.instance, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(g_vk.instance, &n, devs.data());
    // the GPU the launcher's Graphics Device picked (DXVK_FILTER_DEVICE_NAME, as for DXVK), else discrete first
    const std::string filterStr = EnvVar("DXVK_FILTER_DEVICE_NAME");
    const char *filter = filterStr.empty() ? nullptr : filterStr.c_str();
    int best = -1, bestScore = -1;
    for (uint32_t i = 0; i < n; ++i)
    {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(devs[i], &p);
        if (p.apiVersion < VK_API_VERSION_1_3)
            continue;
        uint32_t ne = 0;
        vkEnumerateDeviceExtensionProperties(devs[i], nullptr, &ne, nullptr);
        std::vector<VkExtensionProperties> exts(ne);
        vkEnumerateDeviceExtensionProperties(devs[i], nullptr, &ne, exts.data());
        if (!HasExt(exts, VK_KHR_SWAPCHAIN_EXTENSION_NAME) || !HasExt(exts, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME))
            continue;
        int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        if (filter && *filter && strstr(p.deviceName, filter))
            score += 10;
        if (score > bestScore)
            best = (int)i, bestScore = score;
    }
#if defined(BO1Z_HAS_OPENXR)
    // VR: the GPU the headset's runtime drives
    if (xr)
        if (VkPhysicalDevice xp = bo1xr::PhysicalDevice(g_vk.instance))
            for (uint32_t i = 0; i < n; ++i)
                if (devs[i] == xp)
                    best = (int)i;
#endif
    if (best < 0)
    {
        Log("no GPU with Vulkan 1.3, swapchain and push descriptors");
        return false;
    }
    g_vk.phys = devs[best];
    vkGetPhysicalDeviceProperties(g_vk.phys, &g_vk.props);
    vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &g_vk.memProps);
    snprintf(g_vk.deviceName, sizeof(g_vk.deviceName), "%s", g_vk.props.deviceName);

    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &nq, nullptr);
    std::vector<VkQueueFamilyProperties> qf(nq);
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &nq, qf.data());
    g_vk.queueFamily = UINT32_MAX;
    for (uint32_t i = 0; i < nq; ++i)
        if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
        {
            g_vk.queueFamily = i;
            break;
        }
    if (g_vk.queueFamily == UINT32_MAX)
        return false;
    const uint32_t familyQueues = qf[g_vk.queueFamily].queueCount;

    VkPhysicalDeviceFeatures supported = {};
    vkGetPhysicalDeviceFeatures(g_vk.phys, &supported);
    VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    f13.dynamicRendering = VK_TRUE;
    f13.synchronization2 = VK_TRUE;
    f13.shaderDemoteToHelperInvocation = VK_TRUE; // discard (required by Vulkan 1.3)
    f13.shaderTerminateInvocation = VK_TRUE;
    // Direct3D 9 reads outside a buffer (relative constant indexing, vertices past a stream's end) give zeros, not a
    // GPU fault: robust access, as DXVK enables
    VkPhysicalDeviceVulkan13Features s13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceVulkan12Features s12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT sMutable = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT };
    uint32_t nDevExt = 0;
    vkEnumerateDeviceExtensionProperties(g_vk.phys, nullptr, &nDevExt, nullptr);
    std::vector<VkExtensionProperties> devExtAll(nDevExt);
    vkEnumerateDeviceExtensionProperties(g_vk.phys, nullptr, &nDevExt, devExtAll.data());
    const bool haveMutable = HasExt(devExtAll, VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME);
    {
        // groundwork for a VR build (stereo, foveation): what this GPU offers, logged once
        static const char *const kVr[] = { "VK_KHR_multiview", "VK_EXT_fragment_density_map",
                                           "VK_EXT_fragment_density_map2", "VK_QCOM_fragment_density_map_offset",
                                           "VK_EXT_fragment_density_map_offset", "VK_KHR_fragment_shading_rate",
                                           "VK_QCOM_render_pass_transform", "VK_QCOM_multiview_per_view_viewports",
                                           "VK_QCOM_multiview_per_view_render_areas", "VK_KHR_timeline_semaphore",
                                           "VK_EXT_external_memory_dma_buf", "VK_KHR_external_memory_fd",
                                           "VK_ANDROID_external_memory_android_hardware_buffer" };
        std::string have, missing;
        for (const char *e : kVr)
            (HasExt(devExtAll, e) ? have : missing) += std::string(" ") + e;
        VkPhysicalDeviceMultiviewProperties mvp = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES };
        VkPhysicalDeviceProperties2 pp2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
        pp2.pNext = &mvp;
        vkGetPhysicalDeviceProperties2(g_vk.phys, &pp2);
        VkPhysicalDeviceMultiviewFeatures mvf = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES };
        VkPhysicalDeviceFeatures2 ff2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        ff2.pNext = &mvf;
        vkGetPhysicalDeviceFeatures2(g_vk.phys, &ff2);
        Log("VR groundwork: multiview %s (%u views), geometry shader %s; has:%s; lacks:%s", mvf.multiview ? "yes" : "no",
            mvp.maxMultiviewViewCount, ff2.features.geometryShader ? "yes" : "no", have.c_str(), missing.c_str());
    }
    // present wait (vsync off in a window: wait until the last frame is on screen, see Device::Present)
    const bool havePresentWait = HasExt(devExtAll, VK_KHR_PRESENT_ID_EXTENSION_NAME) &&
                                 HasExt(devExtAll, VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
    VkPhysicalDevicePresentIdFeaturesKHR sPid = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR };
    VkPhysicalDevicePresentWaitFeaturesKHR sPwait = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR };
    VkPhysicalDeviceFeatures2 sf2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    sf2.pNext = &s12;
    if (havePresentWait)
    {
        sPid.pNext = &sPwait;
        sPwait.pNext = &s12;
        sf2.pNext = &sPid;
    }
    s12.pNext = &s13;
    s13.pNext = haveMutable ? &sMutable : nullptr;
    vkGetPhysicalDeviceFeatures2(g_vk.phys, &sf2);
    f13.robustImageAccess = s13.robustImageAccess;
    static bool noRobust = false;
    {
        char exe[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        std::string dir = exe;
        dir = dir.substr(0, dir.find_last_of("\\/") + 1);
        if (FILE *f = fopen((dir + "main/vk_validate").c_str(), "rb"))
        {
            char b[64] = {};
            fread(b, 1, sizeof(b) - 1, f);
            fclose(f);
            noRobust = strstr(b, "norobust") != nullptr;
        }
    }
    if (noRobust)
    {
        f13.robustImageAccess = VK_FALSE;
        Log("debug: robust access off");
    }
    VkPhysicalDeviceVulkan12Features f12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    f12.timelineSemaphore = VK_TRUE;
    f12.pNext = &f13;
    // what Intel XeSS needs of the device (the upscaler runs on this one), where the GPU has it
    f12.shaderInt8 = s12.shaderInt8;
    f12.scalarBlockLayout = s12.scalarBlockLayout;
    f13.shaderIntegerDotProduct = s13.shaderIntegerDotProduct;
    VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT fMutable = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT };
    fMutable.mutableDescriptorType = sMutable.mutableDescriptorType;
    if (haveMutable && sMutable.mutableDescriptorType)
        f13.pNext = &fMutable;
    VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    f2.pNext = &f12;
    const bool presentWaitOn = havePresentWait && sPid.presentId && sPwait.presentWait;
    VkPhysicalDevicePresentIdFeaturesKHR fPid = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR };
    VkPhysicalDevicePresentWaitFeaturesKHR fPwait = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR };
    if (presentWaitOn)
    {
        fPid.presentId = VK_TRUE;
        fPwait.presentWait = VK_TRUE;
        fPid.pNext = &fPwait;
        fPwait.pNext = &f12;
        f2.pNext = &fPid;
    }
    f2.features.samplerAnisotropy = supported.samplerAnisotropy;
    f2.features.fillModeNonSolid = supported.fillModeNonSolid;
    f2.features.independentBlend = supported.independentBlend;
    f2.features.depthBiasClamp = supported.depthBiasClamp;
    f2.features.textureCompressionBC = supported.textureCompressionBC;
    f2.features.largePoints = supported.largePoints;
    f2.features.occlusionQueryPrecise = supported.occlusionQueryPrecise;
    g_vk.occlusionPrecise = supported.occlusionQueryPrecise != VK_FALSE;
    f2.features.alphaToOne = VK_FALSE;
    f2.features.robustBufferAccess = noRobust ? VK_FALSE : supported.robustBufferAccess;
    f2.features.shaderStorageImageWriteWithoutFormat = supported.shaderStorageImageWriteWithoutFormat;
    f2.features.shaderStorageImageReadWithoutFormat = supported.shaderStorageImageReadWithoutFormat;
    f2.features.shaderStorageImageExtendedFormats = supported.shaderStorageImageExtendedFormats;
    // foveated rendering: a shading-rate image on the scene's passes (VK_KHR_fragment_shading_rate)
    VkPhysicalDeviceFragmentShadingRateFeaturesKHR fFsr = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR };
    if (HasExt(devExtAll, VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME))
    {
        VkPhysicalDeviceFragmentShadingRateFeaturesKHR q = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR };
        VkPhysicalDeviceFeatures2 qf = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        qf.pNext = &q;
        vkGetPhysicalDeviceFeatures2(g_vk.phys, &qf);
        VkPhysicalDeviceFragmentShadingRatePropertiesKHR fp = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_PROPERTIES_KHR };
        VkPhysicalDeviceProperties2 pp = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
        pp.pNext = &fp;
        vkGetPhysicalDeviceProperties2(g_vk.phys, &pp);
        auto getRates = (PFN_vkGetPhysicalDeviceFragmentShadingRatesKHR)vkGetInstanceProcAddr(
            g_vk.instance, "vkGetPhysicalDeviceFragmentShadingRatesKHR");
        bool has2 = false, has4 = false, has21 = false;
        if (getRates)
        {
            uint32_t n = 0;
            getRates(g_vk.phys, &n, nullptr);
            std::vector<VkPhysicalDeviceFragmentShadingRateKHR> rates(n, { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_KHR });
            getRates(g_vk.phys, &n, rates.data());
            for (const auto &r : rates)
            {
                if (!(r.sampleCounts & VK_SAMPLE_COUNT_1_BIT))
                    continue;
                has2 |= r.fragmentSize.width == 2 && r.fragmentSize.height == 2;
                has4 |= r.fragmentSize.width == 4 && r.fragmentSize.height == 4;
                has21 |= r.fragmentSize.width == 2 && r.fragmentSize.height == 1;
            }
        }
        if (q.pipelineFragmentShadingRate && q.attachmentFragmentShadingRate && has2)
        {
            g_vk.fsr = true;
            fFsr.pipelineFragmentShadingRate = VK_TRUE;
            fFsr.attachmentFragmentShadingRate = VK_TRUE;
            fFsr.pNext = f2.pNext;
            f2.pNext = &fFsr;
            // the largest rate texel the GPU takes (fewer texels to write), at most 32
            const VkExtent2D mx = fp.maxFragmentShadingRateAttachmentTexelSize;
            g_vk.fsrTexel = { std::min(32u, std::max(1u, mx.width)), std::min(32u, std::max(1u, mx.height)) };
            g_vk.fsrRateMid = 5;
            g_vk.fsrRateOuter = has4 ? 10 : 5;
            // (just past the focus: 2x1, half the shading and hardly seen; else the middle rate from there)
            g_vk.fsrRateNear = has21 ? 4 : 5;
        }
        Log("foveated rendering (shading rate image): %s; texel %ux%u, 4x4 %s", g_vk.fsr ? "yes" : "no",
            g_vk.fsrTexel.width, g_vk.fsrTexel.height, has4 ? "yes" : "no");
    }
    // a second queue of the family for presents where there is one (the presenter thread then never holds up a submit)
    const float prio[2] = { 1.0f, 1.0f };
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qci.queueFamilyIndex = g_vk.queueFamily;
    qci.queueCount = familyQueues >= 2 ? 2 : 1;
    qci.pQueuePriorities = prio;
    const bool mutableOn = haveMutable && sMutable.mutableDescriptorType;
    std::vector<const char *> devExts = { VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME };
    if (mutableOn)
        devExts.push_back(VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME);
    if (g_vk.fsr)
        devExts.push_back(VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME);
    if (presentWaitOn)
    {
        devExts.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
        devExts.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
    }
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    dci.pNext = &f2;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = (uint32_t)devExts.size();
    dci.ppEnabledExtensionNames = devExts.data();
    // the upscaler reads this to know whether XeSS's temporal pass can run on the device (as with bo1z_vklayer)
    const bool xessComplete = supported.shaderStorageImageWriteWithoutFormat && s12.shaderInt8 && s12.scalarBlockLayout &&
                              s13.shaderIntegerDotProduct && mutableOn;
    SetEnvironmentVariableA("BO1Z_VKLAYER_XESS", xessComplete ? "1" : "partial");
#if defined(BO1Z_HAS_OPENXR)
    const VkResult devResult = xr ? bo1xr::CreateVkDevice(g_vk.phys, &dci, &g_vk.dev) : vkCreateDevice(g_vk.phys, &dci, nullptr, &g_vk.dev);
#else
    const VkResult devResult = vkCreateDevice(g_vk.phys, &dci, nullptr, &g_vk.dev);
#endif
    if (devResult != VK_SUCCESS)
    {
        Log("could not create the Vulkan device on %s", g_vk.deviceName);
        return false;
    }
#ifdef __ANDROID__
    ::BO1And_VkLoadDevice(g_vk.dev); // android/and_vk.cpp: the 1.2 / 1.3 calls Android doesn't export
#endif
    vkGetDeviceQueue(g_vk.dev, g_vk.queueFamily, 0, &g_vk.queue);
    g_vk.presentQueue = g_vk.queue;
    if (familyQueues >= 2)
        vkGetDeviceQueue(g_vk.dev, g_vk.queueFamily, 1, &g_vk.presentQueue);
    Log("present queue: %s", g_vk.presentQueue != g_vk.queue ? "its own" : "shared with the draws");
#if defined(BO1Z_HAS_OPENXR)
    // VR: the headset's session on this device, on the draws' queue (its images are written by the draws)
    if (xr)
        bo1xr::SetQueueLock(&g_queueMx);
    if (xr)
        Log("VR session: %s", bo1xr::CreateSession(g_vk.instance, g_vk.phys, g_vk.dev, g_vk.queueFamily, 0) ? "made" : "failed");
#endif
    g_vk.pushDescriptorSet = (PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(g_vk.dev, "vkCmdPushDescriptorSetKHR");
    if (presentWaitOn)
        g_vk.waitForPresent = (PFN_vkWaitForPresentKHR)vkGetDeviceProcAddr(g_vk.dev, "vkWaitForPresentKHR");
    Log("present wait: %s", g_vk.waitForPresent ? "yes" : havePresentWait ? "extensions without the features" : "no");

    // BC textures (DXT): every desktop GPU; most phone GPUs (Adreno, Mali, PowerVR) have none. main/vk_decode_bc tests
    // the decoded path on a desktop
    {
        char exe[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        std::string dir = exe;
        dir = dir.substr(0, dir.find_last_of("\\/") + 1);
        std::error_code ec;
        const bool forced = std::filesystem::exists(dir + "main/vk_decode_bc", ec);
        g_vk.decodeBC = !supported.textureCompressionBC || forced;
        if (g_vk.decodeBC)
            Log("BC (DXT) textures: %s; decoded to RGBA on upload", forced ? "decoding forced (main/vk_decode_bc)" : "not supported");
    }
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, VK_FORMAT_D24_UNORM_S8_UINT, &fp);
    g_vk.d24s8 = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) &&
                 (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
    // resizable BAR: a device-local, host-visible heap bigger than the old 256 MB window
    for (uint32_t i = 0; i < g_vk.memProps.memoryTypeCount; ++i)
    {
        const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                           VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        const auto &t = g_vk.memProps.memoryTypes[i];
        if ((t.propertyFlags & want) == want && g_vk.memProps.memoryHeaps[t.heapIndex].size > (512ull << 20))
            g_vk.hostVisibleVram = true;
    }

    VkSemaphoreTypeCreateInfo st = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
    st.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    st.initialValue = 0;
    VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    sci.pNext = &st;
    vkCreateSemaphore(g_vk.dev, &sci, nullptr, &g_vk.timeline);

    // two descriptor sets for every pipeline: set 0 the constants and driver values as dynamic uniform buffers (a draw
    // that changes constants binds new offsets: cheap), set 1 the 4 vertex and 16 pixel samplers as push descriptors
    // (pushed only when a texture or sampler changes). One push set for everything re-pushed every texture with each
    // constant change: the driver's push took 2-4.5 microseconds, most of a draw's CPU time.
    std::vector<VkDescriptorSetLayoutBinding> binds;
    auto bind = [&](uint32_t b, VkDescriptorType t, VkShaderStageFlags stages) {
        VkDescriptorSetLayoutBinding x = {};
        x.binding = b;
        x.descriptorType = t;
        x.descriptorCount = 1;
        x.stageFlags = stages;
        binds.push_back(x);
    };
    bind(kBindVsConstF, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_SHADER_STAGE_VERTEX_BIT);
    bind(kBindVsConstIB, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_SHADER_STAGE_VERTEX_BIT);
    bind(kBindDriver, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
    bind(kBindPsConstF, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_SHADER_STAGE_FRAGMENT_BIT);
    bind(kBindPsConstIB, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_SHADER_STAGE_FRAGMENT_BIT);
    {
        VkDescriptorSetLayoutCreateInfo ul = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        ul.bindingCount = (uint32_t)binds.size();
        ul.pBindings = binds.data();
        vkCreateDescriptorSetLayout(g_vk.dev, &ul, nullptr, &g_vk.uboSetLayout);
        binds.clear();
    }
    for (int k = 0; k < 4; ++k)
        bind(kBindVsSampler0 + k, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_VERTEX_BIT);
    for (int k = 0; k < 16; ++k)
        bind(kBindPsSampler0 + k, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_FRAGMENT_BIT);
    // set 1: allocated sets, one per combination of textures and samplers, cached (Device::BindTextures)
    VkDescriptorSetLayoutCreateInfo dl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dl.bindingCount = (uint32_t)binds.size();
    dl.pBindings = binds.data();
    vkCreateDescriptorSetLayout(g_vk.dev, &dl, nullptr, &g_vk.setLayout);
    VkPipelineLayoutCreateInfo pl = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    const VkDescriptorSetLayout sets[2] = { g_vk.uboSetLayout, g_vk.setLayout };
    pl.setLayoutCount = 2;
    pl.pSetLayouts = sets;
    vkCreatePipelineLayout(g_vk.dev, &pl, nullptr, &g_vk.pipelineLayout);

    g_vk.cacheDir = CacheDir();
    LoadPipelineCache();
    Log("device: %s (Vulkan %u.%u.%u, driver %08x)%s%s", g_vk.deviceName, VK_API_VERSION_MAJOR(g_vk.props.apiVersion),
        VK_API_VERSION_MINOR(g_vk.props.apiVersion), VK_API_VERSION_PATCH(g_vk.props.apiVersion), g_vk.props.driverVersion,
        g_vk.d24s8 ? "" : ", depth as D32S8", g_vk.hostVisibleVram ? ", resizable BAR" : "");
    {
        // what a clock read costs here (the draw profile reads it ten times a draw)
        const auto c0 = std::chrono::steady_clock::now();
        uint64_t sink = 0;
        for (int i = 0; i < 100000; ++i)
            sink += RawTicks();
        const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - c0).count() / 100000.0;
        const char *env = getenv("BO1_VK_DRAWPROF");
        if (env && *env)
            g_vkDrawProf = *env != '0';
#if !defined(_WIN32)
        // or a "vk_drawprof" file in the game folder (Android, where there is no environment to set)
        if (const char *gd = getenv("BO1_GAME_DIR"); gd && *gd && !(env && *env))
            if (FILE *f = fopen((std::string(gd) + "/vk_drawprof").c_str(), "rb"))
            {
                fclose(f);
                g_vkDrawProf = true;
            }
#endif
        // consecutive draws that carry straight on are joined (Device::DrawImpl); BO1_VK_NOMERGE=1 or a "vk_nomerge" file in
        // the game folder turns that off
        if (const char *nm = getenv("BO1_VK_NOMERGE"); nm && *nm && *nm != '0')
            g_vk.mergeDraws = false;
#if !defined(_WIN32)
        if (const char *gd = getenv("BO1_GAME_DIR"); gd && *gd)
            if (FILE *f = fopen((std::string(gd) + "/vk_nomerge").c_str(), "rb"))
            {
                fclose(f);
                g_vk.mergeDraws = false;
            }
#endif
        Log("clock read: %.1f ns; per-draw timing %s; draws joined: %s%s", ns, g_vkDrawProf ? "on" : "off", g_vk.mergeDraws ? "yes" : "no", sink == 1 ? " " : "");
    }
    return true;
}
} // namespace bo1vk

// the renderer's current material name (R_SetMaterial), for the native renderer's device-lost report
void BO1Vk_SetDrawTag(const char *name)
{
    bo1vk::SetDrawTag(name);
}
