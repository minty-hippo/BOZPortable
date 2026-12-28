// BOZportable Metal renderer: shared internals (Objective-C++ only).
#pragma once

#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

// Objective-C's BOOL (bool on arm64) and Windows' BOOL (int) collide: the Windows one is WINBOOL_ in these files
#define BOOL WINBOOL_
#include <windows.h>
#include <d3d9.h>
#undef BOOL

#include <SDL3/SDL.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace bo1mtl
{
void Log(const char *fmt, ...);

struct FormatInfo
{
    MTLPixelFormat mtl;
    uint32_t bytesPerBlock; // bytes per pixel, or per 4x4 block for compressed formats
    uint32_t blockDim;      // 1, or 4 for block-compressed formats
    bool depth;
    bool stencil;
};
const FormatInfo &GetFormat(D3DFORMAT f);
bool FormatSupported(D3DFORMAT f);
uint32_t RowPitch(D3DFORMAT f, uint32_t width);
uint32_t RowCount(D3DFORMAT f, uint32_t height);

extern id<MTLDevice> g_device;
extern id<MTLCommandQueue> g_queue;
extern CAMetalLayer *g_layer;
extern std::mutex g_frameMx;
bool EnsureDevice();
bool AttachLayer(SDL_Window *window);

IDirect3D9 *CreateD3D9();

// wait accounting for the frame statistics (ns)
extern std::atomic<uint64_t> g_waitReadbackNs, g_waitFrameNs, g_waitDrawableNs, g_readbacks, g_uploads, g_bufferAllocs;
extern std::atomic<uint64_t> g_endPassNs, g_presentNs, g_encodeNs, g_frameIntervalNs;
// frame being recorded / last frame the GPU finished (dynamic buffer reuse)
extern std::atomic<uint64_t> g_frameIndex, g_completedFrame;

// command buffer helpers routed through Device so frame work stays in one command buffer
id<MTLCommandBuffer> DeviceBeginWork(IDirect3DDevice9 *dev, bool *oneShot);
void DeviceEndWork(IDirect3DDevice9 *dev, id<MTLCommandBuffer> cb, bool oneShot, size_t stagedBytes);
void DeviceFlushWork(IDirect3DDevice9 *dev, bool wait);

struct OcclusionSpan
{
    id<MTLBuffer> buf = nil;
    NSUInteger off = 0;
    id<MTLCommandBuffer> cb = nil;
    int slot = 0;
};
struct OcclusionState
{
    std::vector<OcclusionSpan> spans;
    uint64_t resolved = 0;
};
void DeviceSetOcclusion(IDirect3DDevice9 *dev, const std::shared_ptr<OcclusionState> &occ, uint64_t seq);
void DeviceClearOcclusion(IDirect3DDevice9 *dev, uint64_t seq);
bool DeviceHasOpenCmd(IDirect3DDevice9 *dev, id<MTLCommandBuffer> cb);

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
    // a new reference needs no ordering; a dropped one a release, and an acquire before the delete (the device binds
    // and unbinds these on every draw)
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
} // namespace bo1mtl
