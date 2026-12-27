// BOZportable native Vulkan renderer: the Direct3D 9 device (state, resources, recording, rendering scopes, copies,
// swap chain). Draws and pipelines are in vk_draw.cpp.
#include "vk_device.h"
#if defined(BO1Z_HAS_OPENXR)
#include "../vr/bo1_xr_vk.h"
#include "../vr/bo1_vr.h"
#endif
#include <map>

#include <chrono>
#include <thread>

#include <algorithm>
#include <cstring>

void Sys_Error(char *error, ...); // win_main.cpp: the game's fatal error box

namespace bo1vk
{
// the swap chain is the window's way round on a display mounted sideways (CreateSwapchain): the compositor turns it
static bool s_compositorRotates;

// ---------------------------------------------------------------------------------------------------------------------
class SwapChain : public Unknown<IDirect3DSwapChain9>
{
  public:
    explicit SwapChain(Device *dev) : m_dev(dev) {}
    HRESULT STDMETHODCALLTYPE Present(const RECT *src, const RECT *dst, HWND wnd, const RGNDATA *dirty, DWORD) override
    {
        return m_dev->Present(src, dst, wnd, dirty);
    }
    HRESULT STDMETHODCALLTYPE GetFrontBufferData(IDirect3DSurface9 *dst) override { return m_dev->GetFrontBufferData(0, dst); }
    HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT i, D3DBACKBUFFER_TYPE t, IDirect3DSurface9 **pp) override
    {
        return m_dev->GetBackBuffer(0, i, t, pp);
    }
    HRESULT STDMETHODCALLTYPE GetRasterStatus(D3DRASTER_STATUS *rs) override { return m_dev->GetRasterStatus(0, rs); }
    HRESULT STDMETHODCALLTYPE GetDisplayMode(D3DDISPLAYMODE *m) override { return m_dev->GetDisplayMode(0, m); }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **pp) override
    {
        *pp = m_dev;
        m_dev->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPresentParameters(D3DPRESENT_PARAMETERS *pp) override
    {
        if (!pp)
            return D3DERR_INVALIDCALL;
        *pp = m_dev->m_pp;
        return D3D_OK;
    }
    Device *m_dev;
};

// ---------------------------------------------------------------------------------------------------------------------
Device::Device(IDirect3D9 *d3d, HWND window, DWORD behavior, const D3DPRESENT_PARAMETERS &pp)
    : m_pp(pp), m_d3d(d3d), m_window(window), m_behavior(behavior)
{
    g_device = this;
    m_d3d->AddRef();
    m_swapChain = new SwapChain(this);
    m_presenter = std::thread([this] { PresenterLoop(); });
    for (auto &x : m_xf)
        x._11 = x._22 = x._33 = x._44 = 1.0f;
    for (DWORD st = 0; st < 8; ++st)
    {
        m_tss[st][D3DTSS_COLOROP] = st ? D3DTOP_DISABLE : D3DTOP_MODULATE;
        m_tss[st][D3DTSS_COLORARG1] = D3DTA_TEXTURE;
        m_tss[st][D3DTSS_COLORARG2] = D3DTA_CURRENT;
        m_tss[st][D3DTSS_ALPHAOP] = st ? D3DTOP_DISABLE : D3DTOP_SELECTARG1;
        m_tss[st][D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
        m_tss[st][D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
        m_tss[st][D3DTSS_TEXCOORDINDEX] = st;
    }
    ApplyDisplayMode();
    m_rs.fill(0);
    m_rs[D3DRS_ZENABLE] = D3DZB_TRUE;
    m_rs[D3DRS_ZWRITEENABLE] = TRUE;
    m_rs[D3DRS_ZFUNC] = D3DCMP_LESSEQUAL;
    m_rs[D3DRS_CULLMODE] = D3DCULL_CCW;
    m_rs[D3DRS_SRCBLEND] = D3DBLEND_ONE;
    m_rs[D3DRS_DESTBLEND] = D3DBLEND_ZERO;
    m_rs[D3DRS_BLENDOP] = D3DBLENDOP_ADD;
    m_rs[D3DRS_SRCBLENDALPHA] = D3DBLEND_ONE;
    m_rs[D3DRS_DESTBLENDALPHA] = D3DBLEND_ZERO;
    m_rs[D3DRS_BLENDOPALPHA] = D3DBLENDOP_ADD;
    m_rs[D3DRS_ALPHAFUNC] = D3DCMP_ALWAYS;
    m_rs[D3DRS_COLORWRITEENABLE] = m_rs[D3DRS_COLORWRITEENABLE1] = m_rs[D3DRS_COLORWRITEENABLE2] = m_rs[D3DRS_COLORWRITEENABLE3] = 0xF;
    m_rs[D3DRS_STENCILMASK] = m_rs[D3DRS_STENCILWRITEMASK] = 0xFFFFFFFF;
    m_rs[D3DRS_STENCILFUNC] = m_rs[D3DRS_CCW_STENCILFUNC] = D3DCMP_ALWAYS;
    m_rs[D3DRS_STENCILFAIL] = m_rs[D3DRS_STENCILZFAIL] = m_rs[D3DRS_STENCILPASS] = D3DSTENCILOP_KEEP;
    m_rs[D3DRS_CCW_STENCILFAIL] = m_rs[D3DRS_CCW_STENCILZFAIL] = m_rs[D3DRS_CCW_STENCILPASS] = D3DSTENCILOP_KEEP;
    m_rs[D3DRS_FILLMODE] = D3DFILL_SOLID;
    m_rs[D3DRS_SHADEMODE] = D3DSHADE_GOURAUD;
    m_rs[D3DRS_MULTISAMPLEMASK] = 0xFFFFFFFF;
    m_rs[D3DRS_POINTSIZE] = 0x3F800000u;
    m_rs[D3DRS_BLENDFACTOR] = 0xFFFFFFFF;
    for (auto &st : m_ss)
    {
        st.fill(0);
        st[D3DSAMP_ADDRESSU] = st[D3DSAMP_ADDRESSV] = st[D3DSAMP_ADDRESSW] = D3DTADDRESS_WRAP;
        st[D3DSAMP_MAGFILTER] = st[D3DSAMP_MINFILTER] = D3DTEXF_POINT;
        st[D3DSAMP_MIPFILTER] = D3DTEXF_NONE;
        st[D3DSAMP_MAXANISOTROPY] = 1;
    }
    // background compiles: the cores but two (the game's own threads), at least two
    const unsigned cores = std::max(2u, std::thread::hardware_concurrency());
    const unsigned workers = std::max(2u, cores > 4 ? cores - 2 : cores / 2);
    for (unsigned i = 0; i < workers; ++i)
        m_workers.emplace_back([this] { WorkerLoop(); });

    // what an unbound sampler reads: black (opaque), a far depth
    m_dummy2D = CreateImage(D3DFMT_A8R8G8B8, VK_IMAGE_VIEW_TYPE_2D, 1, 1, 1, 1, 1, false, false);
    m_dummyCube = CreateImage(D3DFMT_A8R8G8B8, VK_IMAGE_VIEW_TYPE_CUBE, 1, 1, 1, 1, 1, false, false);
    m_dummy3D = CreateImage(D3DFMT_A8R8G8B8, VK_IMAGE_VIEW_TYPE_3D, 1, 1, 1, 1, 1, false, false);
    m_dummyDepth = CreateImage(D3DFMT_D24S8, VK_IMAGE_VIEW_TYPE_2D, 1, 1, 1, 1, 1, false, true);
    const uint32_t black = 0xFF000000u, blacks[6] = { black, black, black, black, black, black };
    const RECT one = { 0, 0, 1, 1 };
    UploadImage(*m_dummy2D, 0, 0, one, 0, 1, &black, 4, 4);
    for (uint32_t f = 0; f < 6; ++f)
        UploadImage(*m_dummyCube, 0, f, one, 0, 1, &blacks[f], 4, 4);
    UploadImage(*m_dummy3D, 0, 0, one, 0, 1, &black, 4, 4);
    {
        VkCommandBuffer cb = UploadCmd();
        VkClearDepthStencilValue dv = { 1.0f, 0 };
        VkImageSubresourceRange r = { VK_IMAGE_ASPECT_DEPTH_BIT | (m_dummyDepth->stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u), 0, 1, 0, 1 };
        vkCmdClearDepthStencilImage(cb, m_dummyDepth->image, VK_IMAGE_LAYOUT_GENERAL, &dv, 1, &r);
    }
    CreateBackBuffer();
    Log("device: %ux%u back buffer, %u compile threads", m_pp.BackBufferWidth, m_pp.BackBufferHeight, workers);
}

// GPU time per frame: timestamps at the start and the end of each frame's work, in a ring of eight frames read back
// without waiting (the frame log's "GPU" figure). Start to end of a frame: when the CPU is the slower side, the GPU's
// idle gaps inside the frame count too
namespace
{
struct FrameGpuTimer
{
    VkQueryPool pool = VK_NULL_HANDLE;
    bool failed = false;
    bool started[8] = {};
    bool ended[8] = {};
    uint32_t cur = 0;
    double msSum = 0.0, msMax = 0.0;
    uint32_t n = 0;
    double recent = 0.0; // (the GPU's time per frame, smoothed over the last few: for adaptive foveation)
} g_ft;

bool FrameTimerReady()
{
    if (g_ft.pool || g_ft.failed)
        return g_ft.pool != VK_NULL_HANDLE;
    if (!g_vk.props.limits.timestampComputeAndGraphics || g_vk.props.limits.timestampPeriod <= 0.0f)
    {
        g_ft.failed = true;
        return false;
    }
    VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qi.queryCount = 16;
    if (vkCreateQueryPool(g_vk.dev, &qi, nullptr, &g_ft.pool) != VK_SUCCESS)
    {
        g_ft.pool = VK_NULL_HANDLE;
        g_ft.failed = true;
        return false;
    }
    return true;
}

double FrameTimerRecentMs()
{
    return g_ft.recent;
}

// the frame in slot k ended: its two timestamps, if the GPU is past them
void FrameTimerCollect(uint32_t k)
{
    if (!g_ft.started[k] || !g_ft.ended[k])
        return;
    uint64_t t[2] = {};
    if (vkGetQueryPoolResults(g_vk.dev, g_ft.pool, 2 * k, 2, sizeof(t), t, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) ==
            VK_SUCCESS &&
        t[1] > t[0])
    {
        const double ms = (double)(t[1] - t[0]) * g_vk.props.limits.timestampPeriod / 1e6;
        g_ft.msSum += ms;
        g_ft.msMax = std::max(g_ft.msMax, ms);
        ++g_ft.n;
        g_ft.recent = g_ft.recent > 0.0 ? g_ft.recent + (ms - g_ft.recent) * 0.15 : ms;
    }
    g_ft.started[k] = g_ft.ended[k] = false;
}
} // namespace

// the GPU's time per frame lately (smoothed; 0 before any frame is timed). (A phone-class GPU's clock comes down to fill
// the time a frame has: this follows the frame time there, not the work)
double GpuFrameRecentMs()
{
    return FrameTimerRecentMs();
}
// the headset's frames: the time from one to the next, smoothed (0 before the first)
double g_xrFrameMs;
double XrFrameRecentMs()
{
    return g_xrFrameMs;
}

Device::~Device()
{
    {
        std::lock_guard<std::mutex> lock(m_jobMx);
        m_quit = true;
    }
    m_jobCv.notify_all();
    for (auto &t : m_workers)
        t.join();
    m_query = nullptr;
    m_queryBegun = false;
    RestoreDisplayMode();
    for (auto *&v : m_ffVs)
        if (v)
            v->Release();
    for (auto *&p : m_ffPs)
        if (p)
            p->Release();
    for (auto &kv : m_ffDecls)
        if (kv.second)
            kv.second->Release();
    m_ffDecls.clear();
    Flush(true);
    // the constants' chunks (the flush above waited for the GPU)
    for (auto &c : m_uboChunks)
        DestroyBuffer(c->b);
    m_uboChunks.clear();
    m_uboCur = nullptr;
    if (m_uboPool)
        vkDestroyDescriptorPool(g_vk.dev, m_uboPool, nullptr);
    m_uboPool = VK_NULL_HANDLE;
    m_texSets.clear();
    if (m_texPool)
        vkDestroyDescriptorPool(g_vk.dev, m_texPool, nullptr);
    m_texPool = VK_NULL_HANDLE;
    {
        std::lock_guard<std::mutex> lk(m_pmx);
        m_pquit = true;
    }
    m_pcv.notify_all();
    if (m_presenter.joinable())
        m_presenter.join();
    {
        std::lock_guard<std::mutex> q(g_queueMx);
        vkDeviceWaitIdle(g_vk.dev);
    }
    DestroyFoveation();
    if (m_qpool)
        vkDestroyQueryPool(g_vk.dev, m_qpool, nullptr);
    m_qpool = VK_NULL_HANDLE;
    if (m_tspool)
        vkDestroyQueryPool(g_vk.dev, m_tspool, nullptr);
    m_tspool = VK_NULL_HANDLE;
    SavePipelineCache();
    SetRenderTargetInternal(0, nullptr);
    for (int i = 1; i < 4; ++i)
        SetRenderTargetInternal(i, nullptr);
    if (m_depth)
        m_depth->Release();
    if (m_backBuffer)
        m_backBuffer->Release();
    if (m_autoDepth)
        m_autoDepth->Release();
    for (auto &kv : m_pipes)
        if (kv.second->pipe)
            vkDestroyPipeline(g_vk.dev, kv.second->pipe, nullptr);
    for (auto &kv : m_samplers)
        vkDestroySampler(g_vk.dev, kv.second, nullptr);
    m_dummy2D.reset();
    m_dummyCube.reset();
    m_dummy3D.reset();
    m_dummyDepth.reset();
    DestroySwapchain();
    if (m_surface)
        vkDestroySurfaceKHR(g_vk.instance, m_surface, nullptr);
    m_surface = VK_NULL_HANDLE;
    RunDeferred(true);
    if (g_ft.pool)
        vkDestroyQueryPool(g_vk.dev, g_ft.pool, nullptr);
    g_ft = FrameGpuTimer();
    for (auto &b : m_batches)
        vkDestroyCommandPool(g_vk.dev, b.pool, nullptr);
    m_swapChain->Release();
    m_d3d->Release();
    g_device = nullptr;
}

void Device::CreateBackBuffer()
{
    if (m_pp.BackBufferWidth == 0 || m_pp.BackBufferHeight == 0)
    {
        RECT rc = {};
        GetClientRect(m_window, &rc);
        m_pp.BackBufferWidth = std::max<LONG>(1, rc.right - rc.left);
        m_pp.BackBufferHeight = std::max<LONG>(1, rc.bottom - rc.top);
    }
    if (m_pp.BackBufferFormat == D3DFMT_UNKNOWN)
        m_pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    const uint32_t samples = m_pp.MultiSampleType > D3DMULTISAMPLE_NONMASKABLE ? (uint32_t)m_pp.MultiSampleType : 1;
    if (m_backBuffer)
        m_backBuffer->Release();
    m_backBuffer = new Surface(nullptr,
                               CreateImage(m_pp.BackBufferFormat, VK_IMAGE_VIEW_TYPE_2D, m_pp.BackBufferWidth,
                                           m_pp.BackBufferHeight, 1, 1, samples, true, false),
                               0, 0, m_pp.BackBufferFormat, D3DPOOL_DEFAULT, D3DUSAGE_RENDERTARGET, m_pp.BackBufferWidth,
                               m_pp.BackBufferHeight, m_pp.MultiSampleType);
    SetRenderTargetInternal(0, m_backBuffer);
    if (m_autoDepth)
    {
        if (m_depth == m_autoDepth)
        {
            m_depth->Release();
            m_depth = nullptr;
        }
        m_autoDepth->Release();
        m_autoDepth = nullptr;
    }
    if (m_pp.EnableAutoDepthStencil)
    {
        m_autoDepth = new Surface(nullptr,
                                  CreateImage(m_pp.AutoDepthStencilFormat, VK_IMAGE_VIEW_TYPE_2D, m_pp.BackBufferWidth,
                                              m_pp.BackBufferHeight, 1, 1, samples, false, true),
                                  0, 0, m_pp.AutoDepthStencilFormat, D3DPOOL_DEFAULT, D3DUSAGE_DEPTHSTENCIL,
                                  m_pp.BackBufferWidth, m_pp.BackBufferHeight, m_pp.MultiSampleType);
        SetDepthStencilSurface(m_autoDepth);
    }
    m_vp = { 0, 0, m_pp.BackBufferWidth, m_pp.BackBufferHeight, 0.0f, 1.0f };
    m_scissor = { 0, 0, (LONG)m_pp.BackBufferWidth, (LONG)m_pp.BackBufferHeight };
    m_scDirty = true;
}

void Device::SetRenderTargetInternal(DWORD index, Surface *s)
{
    if (m_rt[index] == s)
        return;
    if (s)
        s->AddRef();
    if (m_rt[index])
        m_rt[index]->Release();
    m_rt[index] = s;
    m_passDirty = true;
}

// ---------------------------------------------------------------------------------------------------------------------
// IUnknown and simple queries
HRESULT STDMETHODCALLTYPE Device::QueryInterface(REFIID riid, void **ppv)
{
    if (!ppv)
        return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DDevice9))
    {
        *ppv = this;
        AddRef();
        return S_OK;
    }
    if (riid == __uuidof(ID3D9VkInteropDevice))
    {
        m_interop.d = this;
        *ppv = static_cast<ID3D9VkInteropDevice *>(&m_interop);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

// ---------------------------------------------------------------------------------------------------------------------
// DXVK's interop interface (the upscalers)
HRESULT STDMETHODCALLTYPE InteropDevice::QueryInterface(REFIID riid, void **pp)
{
    return d->QueryInterface(riid, pp);
}
ULONG STDMETHODCALLTYPE InteropDevice::AddRef()
{
    return d->AddRef();
}
ULONG STDMETHODCALLTYPE InteropDevice::Release()
{
    return d->Release();
}
void STDMETHODCALLTYPE InteropDevice::GetVulkanHandles(VkInstance *inst, VkPhysicalDevice *phys, VkDevice *dev)
{
    if (inst)
        *inst = g_vk.instance;
    if (phys)
        *phys = g_vk.phys;
    if (dev)
        *dev = g_vk.dev;
}
void STDMETHODCALLTYPE InteropDevice::GetSubmissionQueue(VkQueue *queue, uint32_t *index, uint32_t *family)
{
    if (queue)
        *queue = g_vk.queue;
    if (index)
        *index = 0;
    if (family)
        *family = g_vk.queueFamily;
}
void STDMETHODCALLTYPE InteropDevice::FlushRenderingCommands()
{
    d->Flush(false); // what is recorded goes on the queue before the caller's own submission
}
bool STDMETHODCALLTYPE InteropDevice::WaitForResource(IDirect3DResource9 *, DWORD)
{
    d->Flush(true);
    return true;
}
HRESULT STDMETHODCALLTYPE InteropDevice::CreateImage(const D3D9VkExtImageDesc *desc, IDirect3DResource9 **out)
{
    DEVLOCK;
    if (!desc || !out || desc->Type != D3DRTYPE_TEXTURE)
        return D3DERR_INVALIDCALL;
    Texture *t = new Texture(desc->Width, desc->Height, std::max(1u, desc->MipLevels), desc->Usage, desc->Format,
                             D3DPOOL_DEFAULT, desc->ImageUsage);
    if (!t->m_img)
    {
        t->Release();
        return D3DERR_OUTOFVIDEOMEMORY;
    }
    *out = t;
    return D3D_OK;
}
ULONG STDMETHODCALLTYPE Device::AddRef()
{
    return ++m_refs;
}
ULONG STDMETHODCALLTYPE Device::Release()
{
    const ULONG r = --m_refs;
    if (!r)
        delete this;
    return r;
}
HRESULT STDMETHODCALLTYPE Device::TestCooperativeLevel()
{
    return D3D_OK;
}
UINT STDMETHODCALLTYPE Device::GetAvailableTextureMem()
{
    VkDeviceSize best = 0;
    for (uint32_t i = 0; i < g_vk.memProps.memoryHeapCount; ++i)
        if (g_vk.memProps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            best = std::max(best, g_vk.memProps.memoryHeaps[i].size);
    return (UINT)std::min<VkDeviceSize>(best, 0xFFF00000ull);
}
HRESULT STDMETHODCALLTYPE Device::EvictManagedResources()
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetDirect3D(IDirect3D9 **pp)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = m_d3d;
    m_d3d->AddRef();
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetDeviceCaps(D3DCAPS9 *caps)
{
    return m_d3d->GetDeviceCaps(0, D3DDEVTYPE_HAL, caps);
}
HRESULT STDMETHODCALLTYPE Device::GetDisplayMode(UINT, D3DDISPLAYMODE *m)
{
    return m_d3d->GetAdapterDisplayMode(0, m);
}
HRESULT STDMETHODCALLTYPE Device::GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS *p)
{
    if (!p)
        return D3DERR_INVALIDCALL;
    p->AdapterOrdinal = 0;
    p->DeviceType = D3DDEVTYPE_HAL;
    p->hFocusWindow = m_window;
    p->BehaviorFlags = m_behavior;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetCursorProperties(UINT, UINT, IDirect3DSurface9 *)
{
    return D3D_OK;
}
void STDMETHODCALLTYPE Device::SetCursorPosition(int, int, DWORD) {}
BOOL STDMETHODCALLTYPE Device::ShowCursor(BOOL)
{
    return FALSE;
}
HRESULT STDMETHODCALLTYPE Device::CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS *, IDirect3DSwapChain9 **)
{
    return D3DERR_NOTAVAILABLE;
}
HRESULT STDMETHODCALLTYPE Device::GetSwapChain(UINT i, IDirect3DSwapChain9 **pp)
{
    if (!pp || i)
        return D3DERR_INVALIDCALL;
    *pp = m_swapChain;
    m_swapChain->AddRef();
    return D3D_OK;
}
UINT STDMETHODCALLTYPE Device::GetNumberOfSwapChains()
{
    return 1;
}
HRESULT STDMETHODCALLTYPE Device::GetBackBuffer(UINT, UINT, D3DBACKBUFFER_TYPE, IDirect3DSurface9 **pp)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = m_backBuffer;
    m_backBuffer->AddRef();
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetRasterStatus(UINT, D3DRASTER_STATUS *rs)
{
    if (!rs)
        return D3DERR_INVALIDCALL;
    rs->InVBlank = FALSE;
    rs->ScanLine = 0;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetDialogBoxMode(BOOL)
{
    return D3D_OK;
}
void STDMETHODCALLTYPE Device::SetGammaRamp(UINT, DWORD, const D3DGAMMARAMP *ramp)
{
    if (ramp)
        m_gamma = *ramp;
}
void STDMETHODCALLTYPE Device::GetGammaRamp(UINT, D3DGAMMARAMP *ramp)
{
    if (ramp)
        *ramp = m_gamma;
}

// ---------------------------------------------------------------------------------------------------------------------
// resources
HRESULT STDMETHODCALLTYPE Device::CreateTexture(UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                                                IDirect3DTexture9 **pp, HANDLE *)
{
    DEVLOCK;
    if (!pp || !FormatSupported(fmt))
        return D3DERR_INVALIDCALL;
    Texture *t = new Texture(w, h, levels, usage, fmt, pool);
    if ((pool != D3DPOOL_SYSTEMMEM && pool != D3DPOOL_SCRATCH) && !t->m_img)
    {
        t->Release();
        return D3DERR_OUTOFVIDEOMEMORY;
    }
    *pp = t;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateVolumeTexture(UINT w, UINT h, UINT d, UINT levels, DWORD usage, D3DFORMAT fmt,
                                                      D3DPOOL pool, IDirect3DVolumeTexture9 **pp, HANDLE *)
{
    DEVLOCK;
    if (!pp || !FormatSupported(fmt))
        return D3DERR_INVALIDCALL;
    *pp = new VolumeTexture(w, h, d, levels, usage, fmt, pool);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateCubeTexture(UINT edge, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                                                    IDirect3DCubeTexture9 **pp, HANDLE *)
{
    DEVLOCK;
    if (!pp || !FormatSupported(fmt))
        return D3DERR_INVALIDCALL;
    *pp = new CubeTexture(edge, levels, usage, fmt, pool);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateVertexBuffer(UINT len, DWORD usage, DWORD fvf, D3DPOOL pool,
                                                     IDirect3DVertexBuffer9 **pp, HANDLE *)
{
    DEVLOCK;
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = new VertexBuffer(len, usage, fvf, pool);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateIndexBuffer(UINT len, DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                                                    IDirect3DIndexBuffer9 **pp, HANDLE *)
{
    DEVLOCK;
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = new IndexBuffer(len, usage, fmt, pool);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateRenderTarget(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE ms, DWORD, BOOL,
                                                     IDirect3DSurface9 **pp, HANDLE *)
{
    DEVLOCK;
    if (!pp)
        return D3DERR_INVALIDCALL;
    const uint32_t samples = ms > D3DMULTISAMPLE_NONMASKABLE ? (uint32_t)ms : 1;
    std::shared_ptr<Image> img;
    if (fmt != (D3DFORMAT)MAKEFOURCC('N', 'U', 'L', 'L'))
    {
        img = CreateImage(fmt, VK_IMAGE_VIEW_TYPE_2D, w, h, 1, 1, samples, true, false);
        if (!img)
            return D3DERR_OUTOFVIDEOMEMORY;
    }
    *pp = new Surface(nullptr, img, 0, 0, fmt, D3DPOOL_DEFAULT, D3DUSAGE_RENDERTARGET, w, h, ms);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateDepthStencilSurface(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE ms, DWORD,
                                                            BOOL, IDirect3DSurface9 **pp, HANDLE *)
{
    DEVLOCK;
    if (!pp)
        return D3DERR_INVALIDCALL;
    const uint32_t samples = ms > D3DMULTISAMPLE_NONMASKABLE ? (uint32_t)ms : 1;
    auto img = CreateImage(fmt, VK_IMAGE_VIEW_TYPE_2D, w, h, 1, 1, samples, false, true);
    if (!img)
        return D3DERR_OUTOFVIDEOMEMORY;
    *pp = new Surface(nullptr, img, 0, 0, fmt, D3DPOOL_DEFAULT, D3DUSAGE_DEPTHSTENCIL, w, h, ms);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateOffscreenPlainSurface(UINT w, UINT h, D3DFORMAT fmt, D3DPOOL pool,
                                                              IDirect3DSurface9 **pp, HANDLE *)
{
    DEVLOCK;
    if (!pp)
        return D3DERR_INVALIDCALL;
    std::shared_ptr<Image> img;
    if (pool == D3DPOOL_DEFAULT)
        img = CreateImage(fmt, VK_IMAGE_VIEW_TYPE_2D, w, h, 1, 1, 1, false, false);
    *pp = new Surface(nullptr, img, 0, 0, fmt, pool, 0, w, h, D3DMULTISAMPLE_NONE);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateVertexDeclaration(const D3DVERTEXELEMENT9 *e, IDirect3DVertexDeclaration9 **pp)
{
    DEVLOCK;
    if (!pp || !e)
        return D3DERR_INVALIDCALL;
    *pp = new VertexDecl(e);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateVertexShader(const DWORD *code, IDirect3DVertexShader9 **pp)
{
    DEVLOCK;
    if (!pp || !code)
        return D3DERR_INVALIDCALL;
    *pp = new VertexShader(code);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreatePixelShader(const DWORD *code, IDirect3DPixelShader9 **pp)
{
    DEVLOCK;
    if (!pp || !code)
        return D3DERR_INVALIDCALL;
    *pp = new PixelShader(code);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateQuery(D3DQUERYTYPE type, IDirect3DQuery9 **pp)
{
    DEVLOCK;
    if (type != D3DQUERYTYPE_EVENT && type != D3DQUERYTYPE_OCCLUSION && type != D3DQUERYTYPE_TIMESTAMP &&
        type != D3DQUERYTYPE_TIMESTAMPDISJOINT && type != D3DQUERYTYPE_TIMESTAMPFREQ)
        return D3DERR_NOTAVAILABLE;
    if ((type == D3DQUERYTYPE_TIMESTAMP || type == D3DQUERYTYPE_TIMESTAMPFREQ) && !TimestampsSupported())
        return D3DERR_NOTAVAILABLE;
    if (!pp) // a support check
        return D3D_OK;
    *pp = new Query(type);
    return D3D_OK;
}
// state blocks (D3DSBT_ALL, what the overlay and the theater screen save and put back around their draws): a copy of
// the device's state, put back through the setters
class StateBlock : public Unknown<IDirect3DStateBlock9>
{
  public:
    explicit StateBlock(Device *d) : m_dev(d) {}
    ~StateBlock() override { Drop(); }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **pp) override
    {
        if (!pp)
            return D3DERR_INVALIDCALL;
        *pp = m_dev;
        m_dev->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE Capture() override
    {
        DEVLOCK;
        Drop();
        Device &d = *m_dev;
        m_rs = d.m_rs;
        m_ss = d.m_ss;
        for (int i = 0; i < 20; ++i)
            Hold(m_tex[i], d.m_tex[i]);
        for (int i = 0; i < 16; ++i)
        {
            m_streams[i] = d.m_streams[i];
            if (m_streams[i].vb)
                m_streams[i].vb->AddRef();
        }
        Hold(m_ib, d.m_ib);
        Hold(m_decl, d.m_decl);
        Hold(m_vs, d.m_vs);
        Hold(m_ps, d.m_ps);
        m_fvf = d.m_fvf;
        memcpy(m_vsF, d.m_vsF, sizeof(m_vsF));
        memcpy(m_psF, d.m_psF, sizeof(m_psF));
        memcpy(m_vsI, d.m_vsI, sizeof(m_vsI));
        memcpy(m_psI, d.m_psI, sizeof(m_psI));
        memcpy(m_vsB, d.m_vsB, sizeof(m_vsB));
        memcpy(m_psB, d.m_psB, sizeof(m_psB));
        m_vp = d.m_vp;
        m_scissor = d.m_scissor;
        memcpy(m_tss, d.m_tss, sizeof(m_tss));
        memcpy(m_xf, d.m_xf, sizeof(m_xf));
        m_captured = true;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE Apply() override
    {
        DEVLOCK;
        if (!m_captured)
            return D3D_OK;
        Device &d = *m_dev;
        for (UINT s = 0; s < 256; ++s)
            d.SetRenderState((D3DRENDERSTATETYPE)s, m_rs[s]);
        for (int i = 0; i < 20; ++i)
        {
            const DWORD stage = i < 16 ? (DWORD)i : D3DVERTEXTEXTURESAMPLER0 + (DWORD)(i - 16);
            for (UINT t = 1; t < 14; ++t)
                d.SetSamplerState(stage, (D3DSAMPLERSTATETYPE)t, m_ss[i][t]);
            d.SetTexture(stage, m_tex[i]);
        }
        for (UINT i = 0; i < 16; ++i)
        {
            d.SetStreamSource(i, m_streams[i].vb, m_streams[i].offset, m_streams[i].stride);
            d.SetStreamSourceFreq(i, m_streams[i].freq);
        }
        d.SetIndices(m_ib);
        d.SetVertexDeclaration(m_decl);
        d.m_fvf = m_fvf;
        d.SetVertexShader(m_vs);
        d.SetPixelShader(m_ps);
        d.SetVertexShaderConstantF(0, &m_vsF[0][0], 256);
        d.SetPixelShaderConstantF(0, &m_psF[0][0], 224);
        d.SetVertexShaderConstantI(0, &m_vsI[0][0], 16);
        d.SetPixelShaderConstantI(0, &m_psI[0][0], 16);
        d.SetVertexShaderConstantB(0, m_vsB, 16);
        d.SetPixelShaderConstantB(0, m_psB, 16);
        d.SetViewport(&m_vp);
        d.SetScissorRect(&m_scissor);
        memcpy(d.m_tss, m_tss, sizeof(m_tss));
        memcpy(d.m_xf, m_xf, sizeof(m_xf));
        return D3D_OK;
    }

  private:
    template <class T> static void Hold(T *&slot, T *v)
    {
        slot = v;
        if (v)
            v->AddRef();
    }
    template <class T> static void Free(T *&slot)
    {
        if (slot)
            slot->Release();
        slot = nullptr;
    }
    void Drop()
    {
        for (auto &t : m_tex)
            Free(t);
        for (auto &s : m_streams)
            Free(s.vb);
        Free(m_ib);
        Free(m_decl);
        Free(m_vs);
        Free(m_ps);
        m_captured = false;
    }
    Device *m_dev;
    bool m_captured = false;
    std::array<DWORD, 256> m_rs = {};
    std::array<std::array<DWORD, 14>, 20> m_ss = {};
    IDirect3DBaseTexture9 *m_tex[20] = {};
    Device::Stream m_streams[16] = {};
    IDirect3DIndexBuffer9 *m_ib = nullptr;
    IDirect3DVertexDeclaration9 *m_decl = nullptr;
    IDirect3DVertexShader9 *m_vs = nullptr;
    IDirect3DPixelShader9 *m_ps = nullptr;
    DWORD m_fvf = 0;
    float m_vsF[256][4] = {}, m_psF[224][4] = {};
    int m_vsI[16][4] = {}, m_psI[16][4] = {};
    BOOL m_vsB[16] = {}, m_psB[16] = {};
    D3DVIEWPORT9 m_vp = {};
    RECT m_scissor = {};
    DWORD m_tss[8][33] = {};
    D3DMATRIX m_xf[3] = {};
};

HRESULT STDMETHODCALLTYPE Device::CreateStateBlock(D3DSTATEBLOCKTYPE, IDirect3DStateBlock9 **pp)
{
    DEVLOCK;
    if (!pp)
        return D3DERR_INVALIDCALL;
    StateBlock *sb = new StateBlock(this);
    sb->Capture();
    *pp = sb;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::BeginStateBlock()
{
    return D3DERR_NOTAVAILABLE;
}
HRESULT STDMETHODCALLTYPE Device::EndStateBlock(IDirect3DStateBlock9 **)
{
    return D3DERR_NOTAVAILABLE;
}

// ---------------------------------------------------------------------------------------------------------------------
// state
template <class T> static void Swap(T *&slot, T *v)
{
    if (slot == v)
        return;
    if (v)
        v->AddRef();
    if (slot)
        slot->Release();
    slot = v;
}

HRESULT STDMETHODCALLTYPE Device::SetRenderTarget(DWORD index, IDirect3DSurface9 *rt)
{
    DEVLOCK;
    if (index >= 4 || (index == 0 && !rt))
        return D3DERR_INVALIDCALL;
    SetRenderTargetInternal(index, static_cast<Surface *>(rt));
    if (index == 0 && rt)
    {
        // Direct3D 9 resets the viewport and scissor to the new target
        Surface *s = static_cast<Surface *>(rt);
        m_vp = { 0, 0, s->m_w, s->m_h, m_vp.MinZ, m_vp.MaxZ };
        m_scissor = { 0, 0, (LONG)s->m_w, (LONG)s->m_h };
        m_dirtyDriver = true;
    }
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetRenderTarget(DWORD index, IDirect3DSurface9 **pp)
{
    if (!pp || index >= 4)
        return D3DERR_INVALIDCALL;
    *pp = m_rt[index];
    if (!*pp)
        return D3DERR_NOTFOUND;
    m_rt[index]->AddRef();
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetDepthStencilSurface(IDirect3DSurface9 *ds)
{
    DEVLOCK;
    if (m_depth != ds)
        m_passDirty = true;
    Swap(m_depth, static_cast<Surface *>(ds));
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetDepthStencilSurface(IDirect3DSurface9 **pp)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = m_depth;
    if (!m_depth)
        return D3DERR_NOTFOUND;
    m_depth->AddRef();
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::BeginScene()
{
    DEVLOCK;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::EndScene()
{
    DEVLOCK;
    return D3D_OK;
}
static int TransformSlot(D3DTRANSFORMSTATETYPE t)
{
    switch ((DWORD)t)
    {
    case 256: return 0; // D3DTS_WORLD
    case D3DTS_VIEW: return 1;
    case D3DTS_PROJECTION: return 2;
    default: return -1;
    }
}
HRESULT STDMETHODCALLTYPE Device::SetTransform(D3DTRANSFORMSTATETYPE t, const D3DMATRIX *m)
{
    const int k = TransformSlot(t);
    if (k >= 0 && m)
        m_xf[k] = *m;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetTransform(D3DTRANSFORMSTATETYPE t, D3DMATRIX *m)
{
    if (!m)
        return D3DERR_INVALIDCALL;
    const int k = TransformSlot(t);
    if (k >= 0)
        *m = m_xf[k];
    else
        memset(m, 0, sizeof(*m));
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::MultiplyTransform(D3DTRANSFORMSTATETYPE, const D3DMATRIX *)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetViewport(const D3DVIEWPORT9 *vp)
{
    if (!vp)
        return D3DERR_INVALIDCALL;
    m_vp = *vp;
    m_dirtyDriver = true;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetViewport(D3DVIEWPORT9 *vp)
{
    if (!vp)
        return D3DERR_INVALIDCALL;
    *vp = m_vp;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetMaterial(const D3DMATERIAL9 *)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetMaterial(D3DMATERIAL9 *)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetLight(DWORD, const D3DLIGHT9 *)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetLight(DWORD, D3DLIGHT9 *)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::LightEnable(DWORD, BOOL)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetLightEnable(DWORD, BOOL *e)
{
    if (e)
        *e = FALSE;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetClipPlane(DWORD, const float *)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetClipPlane(DWORD, float *p)
{
    if (p)
        memset(p, 0, 16);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetRenderState(D3DRENDERSTATETYPE s, DWORD v)
{
    if ((UINT)s >= 256)
        return D3D_OK;
    if (m_rs[s] == v)
        return D3D_OK;
    m_rs[s] = v;
    if (s == D3DRS_SRGBWRITEENABLE)
        m_passDirty = true;
    if (s == D3DRS_ALPHAREF || s == D3DRS_ALPHAFUNC || s == D3DRS_ALPHATESTENABLE)
        m_dirtyDriver = true;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetRenderState(D3DRENDERSTATETYPE s, DWORD *v)
{
    if (!v || (UINT)s >= 256)
        return D3DERR_INVALIDCALL;
    *v = m_rs[s];
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetClipStatus(const D3DCLIPSTATUS9 *)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetClipStatus(D3DCLIPSTATUS9 *)
{
    return D3D_OK;
}
static int SamplerSlot(DWORD stage)
{
    if (stage < 16)
        return (int)stage;
    if (stage >= D3DVERTEXTEXTURESAMPLER0 && stage <= D3DVERTEXTEXTURESAMPLER3)
        return 16 + (int)(stage - D3DVERTEXTEXTURESAMPLER0);
    return -1;
}
HRESULT STDMETHODCALLTYPE Device::GetTexture(DWORD stage, IDirect3DBaseTexture9 **pp)
{
    const int s = SamplerSlot(stage);
    if (!pp || s < 0)
        return D3DERR_INVALIDCALL;
    *pp = m_tex[s];
    if (*pp)
        (*pp)->AddRef();
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetTexture(DWORD stage, IDirect3DBaseTexture9 *t)
{
    const int s = SamplerSlot(stage);
    if (s < 0)
        return D3D_OK;
    if (m_tex[s] != t)
        m_dirtyTex |= 1u << s;
    Swap(m_tex[s], t);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD *v)
{
    if (!v)
        return D3DERR_INVALIDCALL;
    *v = stage < 8 && (UINT)t < 33 ? m_tss[stage][t] : 0;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD v)
{
    if (stage < 8 && (UINT)t < 33)
        m_tss[stage][t] = v;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetSamplerState(DWORD stage, D3DSAMPLERSTATETYPE t, DWORD *v)
{
    const int s = SamplerSlot(stage);
    if (!v || s < 0 || (UINT)t >= 14)
        return D3DERR_INVALIDCALL;
    *v = m_ss[s][t];
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetSamplerState(DWORD stage, D3DSAMPLERSTATETYPE t, DWORD v)
{
    const int s = SamplerSlot(stage);
    if (s < 0 || (UINT)t >= 14)
        return D3D_OK;
    if (m_ss[s][t] != v)
    {
        m_ss[s][t] = v;
        m_dirtyTex |= 1u << s;
    }
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::ValidateDevice(DWORD *passes)
{
    if (passes)
        *passes = 1;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetPaletteEntries(UINT, const PALETTEENTRY *)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetPaletteEntries(UINT, PALETTEENTRY *)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetCurrentTexturePalette(UINT)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetCurrentTexturePalette(UINT *p)
{
    if (p)
        *p = 0;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetScissorRect(const RECT *r)
{
    if (!r)
        return D3DERR_INVALIDCALL;
    m_scissor = *r;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetScissorRect(RECT *r)
{
    if (!r)
        return D3DERR_INVALIDCALL;
    *r = m_scissor;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetSoftwareVertexProcessing(BOOL)
{
    return D3D_OK;
}
BOOL STDMETHODCALLTYPE Device::GetSoftwareVertexProcessing()
{
    return FALSE;
}
HRESULT STDMETHODCALLTYPE Device::SetNPatchMode(float)
{
    return D3D_OK;
}
float STDMETHODCALLTYPE Device::GetNPatchMode()
{
    return 0.0f;
}
HRESULT STDMETHODCALLTYPE Device::ProcessVertices(UINT, UINT, UINT, IDirect3DVertexBuffer9 *, IDirect3DVertexDeclaration9 *, DWORD)
{
    return D3DERR_INVALIDCALL;
}
HRESULT STDMETHODCALLTYPE Device::SetVertexDeclaration(IDirect3DVertexDeclaration9 *d)
{
    Swap(m_decl, d);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetVertexDeclaration(IDirect3DVertexDeclaration9 **pp)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = m_decl;
    if (m_decl)
        m_decl->AddRef();
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetFVF(DWORD fvf)
{
    m_fvf = fvf;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetFVF(DWORD *fvf)
{
    if (fvf)
        *fvf = m_fvf;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetVertexShader(IDirect3DVertexShader9 *s)
{
    Swap(m_vs, s);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetVertexShader(IDirect3DVertexShader9 **pp)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = m_vs;
    if (m_vs)
        m_vs->AddRef();
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetPixelShader(IDirect3DPixelShader9 *s)
{
    Swap(m_ps, s);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetPixelShader(IDirect3DPixelShader9 **pp)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = m_ps;
    if (m_ps)
        m_ps->AddRef();
    return D3D_OK;
}
#define CONST_SETGET(Name, arr, n, T, dirty)                                                                          \
    HRESULT STDMETHODCALLTYPE Device::Set##Name(UINT reg, const T *data, UINT count)                                  \
    {                                                                                                                 \
        if (!data || reg >= n)                                                                                        \
            return D3DERR_INVALIDCALL;                                                                                \
        count = std::min<UINT>(count, n - reg);                                                                       \
        memcpy(&arr[reg], data, count * sizeof(arr[0]));                                                              \
        dirty = true;                                                                                                 \
        return D3D_OK;                                                                                                \
    }                                                                                                                 \
    HRESULT STDMETHODCALLTYPE Device::Get##Name(UINT reg, T *data, UINT count)                                        \
    {                                                                                                                 \
        if (!data || reg >= n)                                                                                        \
            return D3DERR_INVALIDCALL;                                                                                \
        count = std::min<UINT>(count, n - reg);                                                                       \
        memcpy(data, &arr[reg], count * sizeof(arr[0]));                                                              \
        return D3D_OK;                                                                                                \
    }
CONST_SETGET(VertexShaderConstantF, m_vsF, 256, float, m_dirtyVsF)
CONST_SETGET(PixelShaderConstantF, m_psF, 224, float, m_dirtyPsF)
CONST_SETGET(VertexShaderConstantI, m_vsI, 16, int, m_dirtyVsIB)
CONST_SETGET(PixelShaderConstantI, m_psI, 16, int, m_dirtyPsIB)
CONST_SETGET(VertexShaderConstantB, m_vsB, 16, BOOL, m_dirtyVsIB)
CONST_SETGET(PixelShaderConstantB, m_psB, 16, BOOL, m_dirtyPsIB)
#undef CONST_SETGET
HRESULT STDMETHODCALLTYPE Device::SetStreamSource(UINT n, IDirect3DVertexBuffer9 *vb, UINT offset, UINT stride)
{
    if (n >= 16)
        return D3DERR_INVALIDCALL;
    Swap(m_streams[n].vb, vb);
    m_streams[n].offset = offset;
    m_streams[n].stride = stride;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetStreamSource(UINT n, IDirect3DVertexBuffer9 **pp, UINT *offset, UINT *stride)
{
    if (n >= 16 || !pp)
        return D3DERR_INVALIDCALL;
    *pp = m_streams[n].vb;
    if (*pp)
        (*pp)->AddRef();
    if (offset)
        *offset = m_streams[n].offset;
    if (stride)
        *stride = m_streams[n].stride;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetStreamSourceFreq(UINT n, UINT div)
{
    if (n < 16)
        m_streams[n].freq = div;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetStreamSourceFreq(UINT n, UINT *div)
{
    if (n < 16 && div)
        *div = m_streams[n].freq;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetIndices(IDirect3DIndexBuffer9 *ib)
{
    Swap(m_ib, ib);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetIndices(IDirect3DIndexBuffer9 **pp)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = m_ib;
    if (m_ib)
        m_ib->AddRef();
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::DrawRectPatch(UINT, const float *, const D3DRECTPATCH_INFO *)
{
    return D3DERR_INVALIDCALL;
}
HRESULT STDMETHODCALLTYPE Device::DrawTriPatch(UINT, const float *, const D3DTRIPATCH_INFO *)
{
    return D3DERR_INVALIDCALL;
}
HRESULT STDMETHODCALLTYPE Device::DeletePatch(UINT)
{
    return D3D_OK;
}

// ---------------------------------------------------------------------------------------------------------------------
// recording: a submission is an upload command buffer (layouts, texture uploads) and a main one (everything else)
void Device::EnsureRecording()
{
    if (m_cur)
        return;
    const uint64_t done = PollCompleted();
    for (auto &b : m_batches)
        if (b.value <= done)
        {
            m_cur = &b;
            break;
        }
    if (!m_cur)
    {
        Batch b;
        VkCommandPoolCreateInfo pi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pi.queueFamilyIndex = g_vk.queueFamily;
        vkCreateCommandPool(g_vk.dev, &pi, nullptr, &b.pool);
        VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ai.commandPool = b.pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 2;
        VkCommandBuffer cbs[2];
        vkAllocateCommandBuffers(g_vk.dev, &ai, cbs);
        b.up = cbs[0];
        b.main = cbs[1];
        // batches are found again by pointer: keep the vector from moving them (it only grows up to a few)
        m_batches.reserve(64);
        m_batches.push_back(b);
        m_cur = &m_batches.back();
    }
    vkResetCommandPool(g_vk.dev, m_cur->pool, 0);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(m_cur->up, &bi);
    vkBeginCommandBuffer(m_cur->main, &bi);
    m_cur->upUsed = false;
    m_cur->value = UINT64_MAX; // in use
    // a new command buffer has no state
    m_boundPipe = VK_NULL_HANDLE;
    ForgetBufferBinds();
    m_dynValid = false;
    m_uboBound = m_texPushed = false;
    m_dirtyVsF = m_dirtyPsF = m_dirtyVsIB = m_dirtyPsIB = m_dirtyDriver = true;
    m_dirtyTex = 0xFFFFFu;
}

VkCommandBuffer Device::UploadCmd()
{
    EnsureRecording();
    m_cur->upUsed = true;
    return m_cur->up;
}

VkCommandBuffer Device::MainCmd()
{
    EnsureRecording();
    FlushDraw();
    return m_cur->main;
}

void Device::Barrier()
{
    ++m_barriers;
    VkMemoryBarrier2 mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
    mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo di = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(MainCmd(), &di);
}

void Device::Submit(VkSemaphore wait, VkSemaphore signal)
{
    if (!m_cur)
        return;
    EndPass();
    const uint64_t value = g_recording.load();
    if (m_cur->upUsed)
    {
        // uploads are visible to everything in the main command buffer
        VkMemoryBarrier2 mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
        mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        VkDependencyInfo di = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
        di.memoryBarrierCount = 1;
        di.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(m_cur->up, &di);
    }
    vkEndCommandBuffer(m_cur->up);
    FlushDraw();
    vkEndCommandBuffer(m_cur->main);
    // to the queue thread (in order with the presents): the game doesn't wait for the queue here
    PresentJob job;
    if (m_cur->upUsed)
        job.cbs[job.ncb++] = m_cur->up;
    job.cbs[job.ncb++] = m_cur->main;
    job.waitSem = wait;
    job.signalSem = signal;
    job.value = value;
    ++m_submits;
    const auto s0 = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lk(m_pmx);
        m_pjobs.push_back(job);
        ++m_ppending;
    }
    m_pcv.notify_one();
    m_submitNs += (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - s0).count();
    m_cur->value = value;
    m_cur = nullptr;
    LinearRetire(value);
    g_recording.store(value + 1);
    RunDeferred(false);
}

void Device::Flush(bool wait)
{
    DEVLOCK;
    // g_recording is the submission being recorded: with nothing recorded, the last one is value - 1
    const uint64_t value = g_recording.load();
    const bool recorded = m_cur != nullptr;
    if (recorded)
        Submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
    if (wait)
        WaitCompleted(recorded ? value : value - 1);
}

void Device::InitImageLayout(VkImage img, VkImageAspectFlags aspect, uint32_t levels, uint32_t layers)
{
    VkImageMemoryBarrier2 b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
    b.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = { aspect, 0, levels, 0, layers };
    VkDependencyInfo di = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(UploadCmd(), &di);
}

// ---------------------------------------------------------------------------------------------------------------------
// BC (DXT) decoding for GPUs without BC textures (FormatInfo::decode): one 4x4 block to RGBA8 / R8 / RG8 texels
namespace
{
void Rgb565(uint16_t c, uint8_t out[4])
{
    out[0] = (uint8_t)(((c >> 11) & 31) * 255 / 31);
    out[1] = (uint8_t)(((c >> 5) & 63) * 255 / 63);
    out[2] = (uint8_t)((c & 31) * 255 / 31);
    out[3] = 255;
}

// the colour half of BC1/2/3; fourColour: BC2/3 always, BC1 when color0 > color1 (else 3 colours + transparent black)
void DecodeColour(const uint8_t *b, bool bc1, uint8_t px[16][4])
{
    const uint16_t c0 = (uint16_t)(b[0] | b[1] << 8), c1 = (uint16_t)(b[2] | b[3] << 8);
    uint8_t pal[4][4];
    Rgb565(c0, pal[0]);
    Rgb565(c1, pal[1]);
    if (!bc1 || c0 > c1)
        for (int k = 0; k < 4; ++k)
        {
            pal[2][k] = (uint8_t)((2 * pal[0][k] + pal[1][k] + 1) / 3);
            pal[3][k] = (uint8_t)((pal[0][k] + 2 * pal[1][k] + 1) / 3);
        }
    else
        for (int k = 0; k < 4; ++k)
        {
            pal[2][k] = (uint8_t)((pal[0][k] + pal[1][k]) / 2);
            pal[3][k] = 0; // transparent black
        }
    const uint32_t idx = (uint32_t)b[4] | (uint32_t)b[5] << 8 | (uint32_t)b[6] << 16 | (uint32_t)b[7] << 24;
    for (int i = 0; i < 16; ++i)
        memcpy(px[i], pal[(idx >> (2 * i)) & 3], 4);
}

// a BC4-style channel (BC3 alpha, BC4, BC5's two channels): two endpoints, 3-bit indices
void DecodeChannel(const uint8_t *b, uint8_t out[16])
{
    const uint8_t a0 = b[0], a1 = b[1];
    uint8_t pal[8] = { a0, a1 };
    if (a0 > a1)
        for (int k = 1; k < 7; ++k)
            pal[k + 1] = (uint8_t)(((7 - k) * a0 + k * a1 + 3) / 7);
    else
    {
        for (int k = 1; k < 5; ++k)
            pal[k + 1] = (uint8_t)(((5 - k) * a0 + k * a1 + 2) / 5);
        pal[6] = 0;
        pal[7] = 255;
    }
    uint64_t bits = 0;
    for (int k = 0; k < 6; ++k)
        bits |= (uint64_t)b[2 + k] << (8 * k);
    for (int i = 0; i < 16; ++i)
        out[i] = pal[(bits >> (3 * i)) & 7];
}

// one block of kind 1..5 (BC1..BC5) to 16 texels of outBpp bytes each (4, 1 or 2)
void DecodeBlock(uint8_t kind, const uint8_t *b, uint8_t *texels)
{
    uint8_t px[16][4];
    switch (kind)
    {
    case 1:
        DecodeColour(b, true, px);
        memcpy(texels, px, 64);
        return;
    case 2: // explicit 4-bit alpha, then the colour block
        DecodeColour(b + 8, false, px);
        for (int i = 0; i < 16; ++i)
        {
            const uint8_t a = (uint8_t)((b[i / 2] >> (4 * (i & 1))) & 15);
            px[i][3] = (uint8_t)(a * 17);
        }
        memcpy(texels, px, 64);
        return;
    case 3:
    {
        uint8_t a[16];
        DecodeChannel(b, a);
        DecodeColour(b + 8, false, px);
        for (int i = 0; i < 16; ++i)
            px[i][3] = a[i];
        memcpy(texels, px, 64);
        return;
    }
    case 4:
        DecodeChannel(b, texels);
        return;
    case 5:
    {
        uint8_t r[16], g[16];
        DecodeChannel(b, r);
        DecodeChannel(b + 8, g);
        for (int i = 0; i < 16; ++i)
        {
            texels[2 * i] = r[i];
            texels[2 * i + 1] = g[i];
        }
        return;
    }
    default:
        memset(texels, 0, 64);
    }
}
} // namespace

void Device::UploadImage(Image &img, uint32_t level, uint32_t layer, const RECT &r, uint32_t z0, uint32_t depth,
                         const void *data, uint32_t rowPitch, uint32_t slicePitch)
{
    DEVLOCK;
    if (!img.image || !data || img.depth)
        return;
    const FormatInfo &fi = GetFormat(img.d3dFormat);
    const uint32_t lw = std::max(1u, img.w >> level), lh = std::max(1u, img.h >> level);
    uint32_t x0 = (uint32_t)std::max<LONG>(0, r.left) / fi.blockDim * fi.blockDim;
    uint32_t y0 = (uint32_t)std::max<LONG>(0, r.top) / fi.blockDim * fi.blockDim;
    uint32_t x1 = std::min<uint32_t>(lw, (uint32_t)r.right), y1 = std::min<uint32_t>(lh, (uint32_t)r.bottom);
    if (x1 <= x0 || y1 <= y0)
        return;
    const uint32_t rows = RowCount(img.d3dFormat, y1 - y0);
    const uint32_t copyPitch = RowPitch(img.d3dFormat, x1 - x0);
    const uint32_t slices = std::max(1u, depth);
    if (fi.decode)
    {
        // stored decoded: each 4x4 block of the game's data becomes texels, clipped at the level's right / bottom edge
        const uint32_t outBpp = fi.decode <= 3 ? 4u : fi.decode == 4 ? 1u : 2u;
        const uint32_t bx = copyPitch / fi.bytesPerBlock;
        const uint32_t cw = std::min(bx * 4, lw - x0), ch = std::min(rows * 4, lh - y0);
        const uint32_t outPitch = cw * outBpp;
        LinearSlice st;
        if (!LinearAlloc((VkDeviceSize)outPitch * ch * slices, 16, st))
            return;
        uint8_t texels[64];
        for (uint32_t z = 0; z < slices; ++z)
            for (uint32_t row = 0; row < rows; ++row)
            {
                const uint8_t *src = (const uint8_t *)data + (size_t)z * slicePitch + (size_t)row * rowPitch;
                for (uint32_t c = 0; c < bx; ++c)
                {
                    DecodeBlock(fi.decode, src + (size_t)c * fi.bytesPerBlock, texels);
                    for (uint32_t ty = 0; ty < 4; ++ty)
                    {
                        const uint32_t y = row * 4 + ty;
                        if (y >= ch)
                            break;
                        const uint32_t x = c * 4;
                        const uint32_t n = std::min(4u, cw > x ? cw - x : 0u);
                        if (!n)
                            break;
                        memcpy(st.ptr + ((size_t)z * ch + y) * outPitch + (size_t)x * outBpp, texels + ty * 4 * outBpp,
                               (size_t)n * outBpp);
                    }
                }
            }
        VkBufferImageCopy c = {};
        c.bufferOffset = st.offset;
        c.bufferRowLength = cw;
        c.bufferImageHeight = ch;
        c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, layer, 1 };
        c.imageOffset = { (int32_t)x0, (int32_t)y0, (int32_t)z0 };
        c.imageExtent = { cw, ch, slices };
        vkCmdCopyBufferToImage(UploadCmd(), st.buf, img.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        ++img.uploads;
        return;
    }
    LinearSlice st;
    if (!LinearAlloc((VkDeviceSize)copyPitch * rows * slices, 16, st))
        return;
    for (uint32_t z = 0; z < slices; ++z)
        for (uint32_t row = 0; row < rows; ++row)
            memcpy(st.ptr + ((size_t)z * rows + row) * copyPitch,
                   (const uint8_t *)data + (size_t)z * slicePitch + (size_t)row * rowPitch, copyPitch);
    VkBufferImageCopy c = {};
    c.bufferOffset = st.offset;
    c.bufferRowLength = (copyPitch / fi.bytesPerBlock) * fi.blockDim;
    c.bufferImageHeight = rows * fi.blockDim;
    c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, layer, 1 };
    c.imageOffset = { (int32_t)x0, (int32_t)y0, (int32_t)z0 };
    // block-compressed: whole blocks, except at the level's right / bottom edge
    uint32_t cw = x1 - x0, ch = y1 - y0;
    if (fi.blockDim > 1)
    {
        cw = std::min((cw + 3) & ~3u, lw - x0);
        ch = std::min((ch + 3) & ~3u, lh - y0);
    }
    c.imageExtent = { cw, ch, slices };
    vkCmdCopyBufferToImage(UploadCmd(), st.buf, img.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    ++img.uploads;
}

bool Device::ReadbackImage(Image &img, uint32_t level, uint32_t layer, const RECT &r, void *dst, uint32_t dstPitch)
{
    DEVLOCK;
    if (!img.image)
        return false;
    // a multisampled image is resolved into a temporary one first
    std::shared_ptr<Image> resolved;
    Image *src = &img;
    if (img.samples > 1 && !img.depth)
    {
        resolved = CreateImage(img.d3dFormat, VK_IMAGE_VIEW_TYPE_2D, img.w, img.h, 1, 1, 1, true, false);
        if (!resolved)
            return false;
        EndPass();
        VkImageResolve rv = {};
        rv.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        rv.dstSubresource = rv.srcSubresource;
        rv.extent = { img.w, img.h, 1 };
        Barrier();
        vkCmdResolveImage(MainCmd(), img.image, VK_IMAGE_LAYOUT_GENERAL, resolved->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rv);
        Barrier();
        src = resolved.get();
        level = layer = 0;
    }
    const FormatInfo &fi = GetFormat(img.d3dFormat);
    if (fi.decode)
        return false; // stored decoded: not the compressed bytes the caller expects
    const uint32_t w = (uint32_t)(r.right - r.left), h = (uint32_t)(r.bottom - r.top);
    const uint32_t pitch = RowPitch(img.d3dFormat, w), rows = RowCount(img.d3dFormat, h);
    BufferAlloc rb;
    if (!CreateBuffer((VkDeviceSize)pitch * rows, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, rb))
        return false;
    EndPass();
    Barrier();
    VkBufferImageCopy c = {};
    c.bufferRowLength = (pitch / std::max(1u, fi.bytesPerBlock)) * fi.blockDim;
    c.imageSubresource = { img.depth ? (VkImageAspectFlags)VK_IMAGE_ASPECT_DEPTH_BIT : (VkImageAspectFlags)VK_IMAGE_ASPECT_COLOR_BIT, level, layer, 1 };
    c.imageOffset = { (int32_t)r.left, (int32_t)r.top, 0 };
    c.imageExtent = { w, h, 1 };
    vkCmdCopyImageToBuffer(MainCmd(), src->image, VK_IMAGE_LAYOUT_GENERAL, rb.buf, 1, &c);
    MarkUsed(src);
    Flush(true);
    for (uint32_t y = 0; y < rows; ++y)
        memcpy((uint8_t *)dst + (size_t)y * dstPitch, rb.ptr + (size_t)y * pitch, std::min(pitch, dstPitch));
    DestroyBuffer(rb);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// foveated rendering
void Device::SetFoveation(int slot, float cx, float cy, float inner, float outer, uint32_t viewW, uint32_t viewH)
{
    DEVLOCK;
    if (slot < 0 || slot >= 3 || !g_vk.fsr || !viewW || !viewH)
    {
        if (m_fovActive >= 0 && m_inPass)
            m_passDirty = true; // the next pass without the rate image
        m_fovActive = -1;
        return;
    }
    FovSlot &f = m_fov[slot];
    const uint32_t tw = (viewW + g_vk.fsrTexel.width - 1) / g_vk.fsrTexel.width;
    const uint32_t th = (viewH + g_vk.fsrTexel.height - 1) / g_vk.fsrTexel.height;
    if (f.tilesW != tw || f.tilesH != th)
    {
        // (re)made for this view size
        if (f.img)
        {
            Flush(true);
            vkDestroyImageView(g_vk.dev, f.view, nullptr);
            vkDestroyImage(g_vk.dev, f.img, nullptr);
            MemFree(f.mem);
            f.img = VK_NULL_HANDLE;
            f.view = VK_NULL_HANDLE;
        }
        VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = VK_FORMAT_R8_UINT;
        ci.extent = { tw, th, 1 };
        ci.mipLevels = 1;
        ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        VkMemoryRequirements req;
        if (vkCreateImage(g_vk.dev, &ci, nullptr, &f.img) != VK_SUCCESS)
        {
            f.img = VK_NULL_HANDLE;
            m_fovActive = -1;
            return;
        }
        vkGetImageMemoryRequirements(g_vk.dev, f.img, &req);
        if (!MemAlloc(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false, f.mem) ||
            vkBindImageMemory(g_vk.dev, f.img, f.mem.mem, f.mem.offset) != VK_SUCCESS)
        {
            vkDestroyImage(g_vk.dev, f.img, nullptr);
            f.img = VK_NULL_HANDLE;
            m_fovActive = -1;
            return;
        }
        VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vi.image = f.img;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = VK_FORMAT_R8_UINT;
        vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        vkCreateImageView(g_vk.dev, &vi, nullptr, &f.view);
        InitImageLayout(f.img, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1);
        for (BufferAlloc &b : f.staging)
            if (!b.buf)
                CreateBuffer(4096 > (VkDeviceSize)tw * th ? 4096 : (VkDeviceSize)tw * th, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                             true, b);
            else if (b.size < (VkDeviceSize)tw * th)
            {
                Flush(true);
                DestroyBuffer(b);
                CreateBuffer((VkDeviceSize)tw * th, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, b);
            }
        f.tilesW = tw;
        f.tilesH = th;
        f.cx = -1.0f; // written below
    }
    f.viewW = viewW;
    f.viewH = viewH;
    if (fabsf(cx - f.cx) > 0.002f || fabsf(cy - f.cy) > 0.002f || inner != f.inner || outer != f.outer)
    {
        // the rates around the new focus, through a staging buffer (one of three: the GPU may still be copying an
        // earlier one)
        BufferAlloc &b = f.staging[f.uploads++ % 3];
        if (!b.ptr)
        {
            m_fovActive = -1;
            return;
        }
        const float aspect = (float)viewW / (float)viewH;
        for (uint32_t y = 0; y < th; ++y)
            for (uint32_t x = 0; x < tw; ++x)
            {
                const float u = ((x + 0.5f) * g_vk.fsrTexel.width) / viewW, v = ((y + 0.5f) * g_vk.fsrTexel.height) / viewH;
                const float dx = (u - cx) * aspect, dy = v - cy, d = sqrtf(dx * dx + dy * dy);
                // full at the focus; then 2x1 out to a third of the way to the outer edge, 2x2 to it, 4x4 beyond
                const float nearEdge = inner + (outer - inner) * 0.35f;
                b.ptr[y * tw + x] = d < inner      ? 0
                                    : d < nearEdge ? g_vk.fsrRateNear
                                    : d < outer    ? g_vk.fsrRateMid
                                                   : g_vk.fsrRateOuter;
            }
        EndPass();
        Barrier();
        VkBufferImageCopy c = {};
        c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        c.imageExtent = { tw, th, 1 };
        vkCmdCopyBufferToImage(MainCmd(), b.buf, f.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        Barrier();
        f.cx = cx;
        f.cy = cy;
        f.inner = inner;
        f.outer = outer;
    }
    if (m_fovActive != slot && m_inPass)
        m_passDirty = true; // the next pass takes this rate image
    m_fovActive = slot;
}

void Device::DestroyFoveation()
{
    for (FovSlot &f : m_fov)
    {
        if (f.view)
            vkDestroyImageView(g_vk.dev, f.view, nullptr);
        if (f.img)
            vkDestroyImage(g_vk.dev, f.img, nullptr);
        if (f.img)
            MemFree(f.mem);
        for (BufferAlloc &b : f.staging)
            if (b.buf)
                DestroyBuffer(b);
        f = FovSlot{};
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// rendering scopes
bool Device::BeginPass()
{
    const bool srgb = m_rs[D3DRS_SRGBWRITEENABLE] != 0;
    if (m_inPass && !m_passDirty && srgb == m_passSrgb)
        return true;
    if (m_inPass)
        ++(m_passDirty ? m_passBreaksTarget : m_passBreaksSrgb);
    ++m_passes;
    EndPass();
    VkRenderingAttachmentInfo color[4] = {};
    uint32_t ncolor = 0;
    uint32_t w = UINT32_MAX, h = UINT32_MAX, samples = 0;
    for (int i = 0; i < 4; ++i)
    {
        m_passColor[i] = VK_FORMAT_UNDEFINED;
        Surface *s = m_rt[i];
        color[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        if (!s || !s->m_img)
            continue;
        Image &img = *s->m_img;
        color[i].imageView = img.AttachView(s->m_level, s->m_layer, srgb);
        color[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color[i].loadOp = m_passOverwrites && i == 0 ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD;
        color[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        m_passColor[i] = img.AttachFormat(srgb);
        ++img.renders;
        ncolor = (uint32_t)i + 1;
        w = std::min(w, s->m_w);
        h = std::min(h, s->m_h);
        samples = img.samples;
        MarkUsed(&img);
    }
    VkRenderingAttachmentInfo depth = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    VkRenderingAttachmentInfo stencil = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    m_passDepth = VK_FORMAT_UNDEFINED;
    bool hasStencil = false;
    if (m_depth && m_depth->m_img && (!samples || m_depth->m_img->samples == samples))
    {
        Image &img = *m_depth->m_img;
        depth.imageView = img.AttachView(m_depth->m_level, m_depth->m_layer, false);
        depth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        stencil = depth;
        hasStencil = img.stencil;
        m_passDepth = img.format;
        w = std::min(w, m_depth->m_w);
        h = std::min(h, m_depth->m_h);
        if (!samples)
            samples = img.samples;
        MarkUsed(&img);
    }
    if (w == UINT32_MAX || (!ncolor && m_passDepth == VK_FORMAT_UNDEFINED))
        return false;
    if (m_passOverwrites)
        ++m_overwritePasses;
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
    ri.renderArea = { { 0, 0 }, { w, h } };
    ri.layerCount = 1;
    ri.colorAttachmentCount = ncolor;
    ri.pColorAttachments = color;
    ri.pDepthAttachment = m_passDepth ? &depth : nullptr;
    ri.pStencilAttachment = hasStencil ? &stencil : nullptr;
    // foveated rendering: the scene-sized passes take the focus's rate image
    VkRenderingFragmentShadingRateAttachmentInfoKHR fsra = { VK_STRUCTURE_TYPE_RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_INFO_KHR };
    if (m_fovActive >= 0)
    {
        const FovSlot &f = m_fov[m_fovActive];
        if (f.view && w == f.viewW && h == f.viewH)
        {
            fsra.imageView = f.view;
            fsra.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            fsra.shadingRateAttachmentTexelSize = g_vk.fsrTexel;
            ri.pNext = &fsra;
            ++m_fovPasses;
        }
    }
    vkCmdBeginRendering(MainCmd(), &ri);
    m_dynValid = false; // the dynamic state is set again in the new scope
    m_inPass = true;
    m_passDirty = false;
    m_passSrgb = srgb;
    m_passExtent = { w, h };
    m_passSamples = std::max(1u, samples);
    if (m_query && !m_queryBegun)
        QueryStartInPass();
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// occlusion queries
static constexpr uint32_t kQuerySlots = 8192;

void Device::QueryStartInPass()
{
    if (!m_query || m_queryBegun || !m_inPass)
        return;
    if (!m_qpool)
    {
        VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        qi.queryType = VK_QUERY_TYPE_OCCLUSION;
        qi.queryCount = kQuerySlots;
        if (vkCreateQueryPool(g_vk.dev, &qi, nullptr, &m_qpool) != VK_SUCCESS)
        {
            m_qpool = VK_NULL_HANDLE;
            return;
        }
        m_qslotUse.assign(kQuerySlots, 0);
    }
    if (m_query->m_slots.size() >= 256)
        return; // a query left open for ever: stop counting it
    const uint32_t slot = m_qnext;
    m_qnext = (m_qnext + 1) % kQuerySlots;
    // the slot's last use (thousands of queries ago) has finished before it is reset
    if (m_qslotUse[slot] && m_qslotUse[slot] < g_recording.load())
        WaitCompleted(m_qslotUse[slot]);
    vkCmdResetQueryPool(UploadCmd(), m_qpool, slot, 1); // runs before this submission's draws
    vkCmdBeginQuery(Cmd(), m_qpool, slot, g_vk.occlusionPrecise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    m_qslotUse[slot] = g_recording.load();
    m_query->m_slots.push_back(slot);
    m_queryBegun = true;
}

void Device::QueryStopInPass()
{
    if (!m_queryBegun)
        return;
    m_queryBegun = false;
    if (m_query && !m_query->m_slots.empty() && m_cur)
        vkCmdEndQuery(Cmd(), m_qpool, m_query->m_slots.back());
}

void Device::QueryBegin(Query *q)
{
    if (m_query)
        QueryEnd(m_query); // D3D allows one at a time here as well
    if (q->m_issued && !q->m_slots.empty())
    {
        q->m_prevSlots.swap(q->m_slots);
        q->m_prevSubmission = q->m_submission;
        q->m_prevValid = true;
    }
    q->m_slots.clear();
    m_query = q;
    if (m_inPass)
        QueryStartInPass();
}

void Device::QueryEnd(Query *q)
{
    if (m_query != q)
        return;
    QueryStopInPass();
    m_query = nullptr;
}

void Device::QueryForget(Query *q)
{
    QueryEnd(q);
}

static constexpr uint32_t kTimestampSlots = 1024;

bool Device::TimestampsSupported()
{
    return g_vk.props.limits.timestampComputeAndGraphics && g_vk.props.limits.timestampPeriod > 0.0f;
}

static bool GpuPhasesOn()
{
    static const bool on = [] {
        if (const char *e = getenv("BO1_VK_GPUPHASES"); e && *e && *e != '0')
            return true;
#if !defined(_WIN32)
        if (const char *gd = getenv("BO1_GAME_DIR"); gd && *gd)
            if (FILE *f = fopen((std::string(gd) + "/vk_gpuphases").c_str(), "rb"))
            {
                fclose(f);
                return true;
            }
#endif
        return false;
    }();
    return on;
}

void Device::GpuPhase(int phase, int eye)
{
    if (!GpuPhasesOn() || !TimestampsSupported() || phase < 0 || phase > 23)
        return;
    DEVLOCK;
    if (!m_cur)
        EnsureRecording();
    const uint32_t slot = WriteTimestamp();
    if (slot == UINT32_MAX)
        return;
    m_phaseMarks.push_back({ m_frame, slot, (int8_t)phase, (int8_t)(eye < 0 ? -1 : eye > 1 ? 1 : eye) });
}

// the marks of the frames the GPU has finished: each the time since the mark before it (in the same frame), by eye
// (2: not an eye's) and the phase it ends
void Device::GpuPhaseCollect(bool report)
{
    if (!m_phaseMarks.empty())
    {
        size_t done = 0;
        const double msPerTick = g_vk.props.limits.timestampPeriod / 1e6;
        while (done < m_phaseMarks.size())
        {
            // a whole frame's marks, all ready
            const uint64_t f = m_phaseMarks[done].frame;
            size_t end = done;
            while (end < m_phaseMarks.size() && m_phaseMarks[end].frame == f)
                ++end;
            if (end == m_phaseMarks.size() && f + 1 >= m_frame)
                break; // the frame may get more marks
            std::vector<uint64_t> t(end - done);
            bool ready = true;
            for (size_t i = done; i < end && ready; ++i)
                ready = TimestampResult(m_phaseMarks[i].slot, t[i - done]);
            if (!ready)
                break;
            for (size_t i = done + 1; i < end; ++i)
            {
                const PhaseMark &m = m_phaseMarks[i];
                const uint64_t a = t[i - 1 - done], b = t[i - done];
                if (b < a)
                    continue;
                const int e = m.eye < 0 ? 2 : m.eye;
                m_phaseMs[e][m.phase] += (double)(b - a) * msPerTick;
                ++m_phaseN[e][m.phase];
            }
            ++m_phaseFrames;
            done = end;
        }
        m_phaseMarks.erase(m_phaseMarks.begin(), m_phaseMarks.begin() + (ptrdiff_t)done);
        if (m_phaseMarks.size() > 4096)
            m_phaseMarks.clear(); // never read back (the timestamp pool went)
    }
    if (report && m_phaseFrames)
    {
        // each mark ends a phase: the time since the mark before it
        static const char *const kNames[24] = { "before the view", "shadow maps", "depth prepass", "lit: post-resolve",
                                                "decals, sun, lights", "emissive (effects)", "sun glare, the rest",
                                                "after the views (eye copies, HUD, menus)", "cloak, brightening",
                                                "end of the scene (tonemap)", "scene resolve",
                                                "bloom: colour correction", "filters, depth of field, blur",
                                                "bloom: full-res downsample", "bloom: small blurs",
                                                "bloom: apply (film curve)", "lit (opaque)", "depth copy 1",
                                                "distortion copy", "depth copy 2", "decals, sun", "?", "?", "?" };
        static const int kOrder[] = { 0, 1, 2, 16, 17, 18, 3, 20, 19, 4, 5, 8, 9, 10, 13, 14, 15, 11, 12, 6, 7, 21, 22, 23 };
        char line[2048];
        int n = snprintf(line, sizeof(line), "GPU by phase, ms per frame (%llu frames):", (unsigned long long)m_phaseFrames);
        for (int e = 0; e < 3; ++e)
            for (int ph : kOrder)
                if (m_phaseN[e][ph] && n < (int)sizeof(line) - 80)
                    n += snprintf(line + n, sizeof(line) - n, " %s%s %.2f;", e == 0 ? "L " : e == 1 ? "R " : "", kNames[ph],
                                  m_phaseMs[e][ph] / (double)m_phaseFrames);
        Log("%s", line);
        memset(m_phaseMs, 0, sizeof(m_phaseMs));
        memset(m_phaseN, 0, sizeof(m_phaseN));
        m_phaseFrames = 0;
    }
}

uint32_t Device::WriteTimestamp()
{
    if (!m_tspool)
    {
        VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = kTimestampSlots;
        if (vkCreateQueryPool(g_vk.dev, &qi, nullptr, &m_tspool) != VK_SUCCESS)
        {
            m_tspool = VK_NULL_HANDLE;
            return UINT32_MAX;
        }
        m_tsUse.assign(kTimestampSlots, 0);
    }
    const uint32_t slot = m_tsnext;
    m_tsnext = (m_tsnext + 1) % kTimestampSlots;
    if (m_tsUse[slot] && m_tsUse[slot] < g_recording.load())
        WaitCompleted(m_tsUse[slot]);
    vkCmdResetQueryPool(UploadCmd(), m_tspool, slot, 1);
    vkCmdWriteTimestamp2(MainCmd(), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, m_tspool, slot);
    m_tsUse[slot] = g_recording.load();
    return slot;
}

bool Device::TimestampResult(uint32_t slot, uint64_t &ticks)
{
    ticks = 0;
    if (!m_tspool || slot >= kTimestampSlots)
        return true;
    const VkResult r = vkGetQueryPoolResults(g_vk.dev, m_tspool, slot, 1, sizeof(ticks), &ticks, sizeof(ticks),
                                             VK_QUERY_RESULT_64_BIT);
    return r != VK_NOT_READY;
}

uint64_t Device::TimestampFrequency()
{
    return (uint64_t)(1e9 / (double)g_vk.props.limits.timestampPeriod);
}

bool Device::QueryResult(const std::vector<uint32_t> &slots, uint64_t &out)
{
    out = 0;
    for (uint32_t slot : slots)
    {
        uint64_t v = 0;
        const VkResult r = vkGetQueryPoolResults(g_vk.dev, m_qpool, slot, 1, sizeof(v), &v, sizeof(v), VK_QUERY_RESULT_64_BIT);
        if (r == VK_NOT_READY)
            return false;
        if (r == VK_SUCCESS)
            out += v;
    }
    return true;
}

void Device::EndPass()
{
    if (!m_inPass)
        return;
    QueryStopInPass();
    vkCmdEndRendering(Cmd());
    m_inPass = false;
    // whatever was drawn is visible to what follows (sampling, copies, the next pass)
    Barrier();
}

static void ColorFromD3D(D3DCOLOR c, float rgba[4])
{
    rgba[0] = ((c >> 16) & 0xFF) / 255.0f;
    rgba[1] = ((c >> 8) & 0xFF) / 255.0f;
    rgba[2] = (c & 0xFF) / 255.0f;
    rgba[3] = ((c >> 24) & 0xFF) / 255.0f;
}

HRESULT STDMETHODCALLTYPE Device::Clear(DWORD count, const D3DRECT *rects, DWORD flags, D3DCOLOR color, float z, DWORD stencil)
{
    DEVLOCK;
    if (g_vk.dumpGlsl && m_frame == 1200)
    {
        char b[160];
        snprintf(b, sizeof(b), "Clear flags %x color %08x z %g rt %04x ds %04x rects %u", (unsigned)flags, (unsigned)color, z,
                 m_rt[0] && m_rt[0]->m_img ? (unsigned)((uintptr_t)m_rt[0]->m_img.get() >> 4 & 0xFFFF) : 0u,
                 m_depth && m_depth->m_img ? (unsigned)((uintptr_t)m_depth->m_img.get() >> 4 & 0xFFFF) : 0u, (unsigned)count);
        DbgSeq(b);
    }
    if (!BeginPass())
        return D3D_OK;
    std::vector<VkClearAttachment> atts;
    if (flags & D3DCLEAR_TARGET)
    {
        float rgba[4];
        ColorFromD3D(color, rgba);
        for (uint32_t i = 0; i < 4; ++i)
            if (m_passColor[i])
            {
                VkClearAttachment a = {};
                a.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                a.colorAttachment = i;
                memcpy(a.clearValue.color.float32, rgba, 16);
                atts.push_back(a);
            }
    }
    if (m_passDepth && (flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)))
    {
        VkClearAttachment a = {};
        if (flags & D3DCLEAR_ZBUFFER)
            a.aspectMask |= VK_IMAGE_ASPECT_DEPTH_BIT;
        if ((flags & D3DCLEAR_STENCIL) && m_depth->m_img->stencil)
            a.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
        a.clearValue.depthStencil = { std::clamp(z, 0.0f, 1.0f), stencil };
        if (a.aspectMask)
            atts.push_back(a);
    }
    if (atts.empty())
        return D3D_OK;
    // the viewport (and scissor, when on), or the rects inside it
    LONG vx0 = (LONG)m_vp.X, vy0 = (LONG)m_vp.Y, vx1 = (LONG)(m_vp.X + m_vp.Width), vy1 = (LONG)(m_vp.Y + m_vp.Height);
    if (m_rs[D3DRS_SCISSORTESTENABLE])
    {
        vx0 = std::max(vx0, m_scissor.left);
        vy0 = std::max(vy0, m_scissor.top);
        vx1 = std::min(vx1, m_scissor.right);
        vy1 = std::min(vy1, m_scissor.bottom);
    }
    vx1 = std::min<LONG>(vx1, (LONG)m_passExtent.width);
    vy1 = std::min<LONG>(vy1, (LONG)m_passExtent.height);
    std::vector<VkClearRect> cr;
    auto add = [&](LONG x0, LONG y0, LONG x1, LONG y1) {
        x0 = std::max(x0, vx0);
        y0 = std::max(y0, vy0);
        x1 = std::min(x1, vx1);
        y1 = std::min(y1, vy1);
        if (x1 > x0 && y1 > y0)
            cr.push_back({ { { x0, y0 }, { (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) } }, 0, 1 });
    };
    if (count && rects)
        for (DWORD i = 0; i < count; ++i)
            add(rects[i].x1, rects[i].y1, rects[i].x2, rects[i].y2);
    else
        add(vx0, vy0, vx1, vy1);
    if (!cr.empty())
        vkCmdClearAttachments(MainCmd(), (uint32_t)atts.size(), atts.data(), (uint32_t)cr.size(), cr.data());
    return D3D_OK;
}

// clears a rect of a surface outside the current pass (ColorFill)
void Device::ClearRect(Surface *s, const RECT *r, const float rgba[4])
{
    if (!s || !s->m_img)
        return;
    EndPass();
    Image &img = *s->m_img;
    if (!r || (r->left <= 0 && r->top <= 0 && (UINT)r->right >= s->m_w && (UINT)r->bottom >= s->m_h))
    {
        VkClearColorValue cv;
        memcpy(cv.float32, rgba, 16);
        VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, s->m_level, 1, s->m_layer, 1 };
        vkCmdClearColorImage(MainCmd(), img.image, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &range);
    }
    else
    {
        VkRenderingAttachmentInfo a = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
        a.imageView = img.AttachView(s->m_level, s->m_layer, false);
        a.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
        ri.renderArea = { { 0, 0 }, { s->m_w, s->m_h } };
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &a;
        vkCmdBeginRendering(MainCmd(), &ri);
    m_dynValid = false; // the dynamic state is set again in the new scope
        VkClearAttachment ca = {};
        ca.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        memcpy(ca.clearValue.color.float32, rgba, 16);
        const LONG x0 = std::max<LONG>(0, r->left), y0 = std::max<LONG>(0, r->top);
        const LONG x1 = std::min<LONG>((LONG)s->m_w, r->right), y1 = std::min<LONG>((LONG)s->m_h, r->bottom);
        if (x1 > x0 && y1 > y0)
        {
            VkClearRect cr = { { { x0, y0 }, { (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) } }, 0, 1 };
            vkCmdClearAttachments(MainCmd(), 1, &ca, 1, &cr);
        }
        vkCmdEndRendering(MainCmd());
    }
    MarkUsed(&img);
    Barrier();
}

HRESULT STDMETHODCALLTYPE Device::ColorFill(IDirect3DSurface9 *surface, const RECT *rect, D3DCOLOR color)
{
    DEVLOCK;
    float rgba[4];
    ColorFromD3D(color, rgba);
    ClearRect(static_cast<Surface *>(surface), rect, rgba);
    return D3D_OK;
}

// ---------------------------------------------------------------------------------------------------------------------
// copies
// RESZ: the bound depth buffer into an INTZ texture of the same size (a copy; a sample-0 resolve when multisampled)
void Device::ResolveDepthTo(Texture *dst)
{
    DEVLOCK;
    if (!m_depth || !m_depth->m_img || !dst || !dst->m_img)
        return;
    Image &src = *m_depth->m_img, &di = *dst->m_img;
    static int s_logged;
    if (s_logged < 3)
    {
        ++s_logged;
        Log("RESZ: depth %ux%u fmt %d x%u -> INTZ %ux%u fmt %d", src.w, src.h, (int)src.format, src.samples, di.w, di.h,
            (int)di.format);
    }
    if (!src.depth || !di.depth || src.format != di.format || src.w != di.w || src.h != di.h)
        return;
    EndPass();
    VkCommandBuffer cb = MainCmd();
    MarkUsed(&src);
    MarkUsed(&di);
    if (src.samples == 1)
    {
        VkImageCopy c = {};
        c.srcSubresource = { src.aspect, 0, 0, 1 };
        c.dstSubresource = { di.aspect, 0, 0, 1 };
        c.extent = { src.w, src.h, 1 };
        vkCmdCopyImage(cb, src.image, VK_IMAGE_LAYOUT_GENERAL, di.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    }
    else if (!DrawDepthResolve(src, di))
    {
        // (fallback) a pass that only resolves: sample 0 of the multisampled depth into the texture
        VkRenderingAttachmentInfo depth = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
        depth.imageView = src.AttachView(0, 0, false);
        depth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depth.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
        depth.resolveImageView = di.AttachView(0, 0, false);
        depth.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
        ri.renderArea = { { 0, 0 }, { src.w, src.h } };
        ri.layerCount = 1;
        ri.pDepthAttachment = &depth;
        vkCmdBeginRendering(cb, &ri);
        m_dynValid = false;
        vkCmdEndRendering(cb);
    }
    Barrier();
}

HRESULT STDMETHODCALLTYPE Device::StretchRect(IDirect3DSurface9 *srcS, const RECT *sr, IDirect3DSurface9 *dstS, const RECT *dr,
                                              D3DTEXTUREFILTERTYPE filter)
{
    DEVLOCK;
    Surface *src = static_cast<Surface *>(srcS), *dst = static_cast<Surface *>(dstS);
    if (!src || !dst || !src->m_img || !dst->m_img)
        return D3D_OK;
    RECT s = sr ? *sr : RECT{ 0, 0, (LONG)src->m_w, (LONG)src->m_h };
    RECT d = dr ? *dr : RECT{ 0, 0, (LONG)dst->m_w, (LONG)dst->m_h };
    Image &si = *src->m_img, &di = *dst->m_img;
    if (g_vk.dumpGlsl && m_frame == 1200)
    {
        char b[200];
        snprintf(b, sizeof(b), "StretchRect %04x(%08x %ux%u s%u) -> %04x(%08x %ux%u s%u) src %ld,%ld,%ld,%ld dst %ld,%ld,%ld,%ld",
                 (unsigned)((uintptr_t)&si >> 4 & 0xFFFF), (unsigned)src->m_format, src->m_w, src->m_h, si.samples,
                 (unsigned)((uintptr_t)&di >> 4 & 0xFFFF), (unsigned)dst->m_format, dst->m_w, dst->m_h, di.samples, (long)s.left,
                 (long)s.top, (long)s.right, (long)s.bottom, (long)d.left, (long)d.top, (long)d.right, (long)d.bottom);
        DbgSeq(b);
    }
    EndPass();
    VkCommandBuffer cb = MainCmd();
    const bool sameSize = s.right - s.left == d.right - d.left && s.bottom - s.top == d.bottom - d.top;
    if (si.samples > 1 && di.samples == 1 && !si.depth)
    {
        static int s_logged;
        if (s_logged < 6)
        {
            ++s_logged;
            Log("StretchRect resolve: %ux%u fmt %d x%u (D3D %u) -> %ux%u fmt %d (D3D %u) usage %x, src %ld,%ld,%ld,%ld dst %ld,%ld,%ld,%ld",
                si.w, si.h, (int)si.format, si.samples, (unsigned)src->m_format, di.w, di.h, (int)di.format,
                (unsigned)dst->m_format, (unsigned)di.usage, (long)s.left, (long)s.top, (long)s.right, (long)s.bottom,
                (long)d.left, (long)d.top, (long)d.right, (long)d.bottom);
        }
        if (sameSize && si.format == di.format)
        {
            VkImageResolve rv = {};
            rv.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, src->m_level, src->m_layer, 1 };
            rv.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, dst->m_level, dst->m_layer, 1 };
            rv.srcOffset = { s.left, s.top, 0 };
            rv.dstOffset = { d.left, d.top, 0 };
            rv.extent = { (uint32_t)(s.right - s.left), (uint32_t)(s.bottom - s.top), 1 };
            vkCmdResolveImage(cb, si.image, VK_IMAGE_LAYOUT_GENERAL, di.image, VK_IMAGE_LAYOUT_GENERAL, 1, &rv);
        }
        else
        {
            // resolve, then scale / convert
            auto tmp = CreateImage(src->m_format, VK_IMAGE_VIEW_TYPE_2D, si.w, si.h, 1, 1, 1, true, false);
            if (tmp)
            {
                VkImageResolve rv = {};
                rv.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
                rv.dstSubresource = rv.srcSubresource;
                rv.extent = { si.w, si.h, 1 };
                vkCmdResolveImage(cb, si.image, VK_IMAGE_LAYOUT_GENERAL, tmp->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rv);
                Barrier();
                VkImageBlit b = {};
                b.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
                b.srcOffsets[0] = { s.left, s.top, 0 };
                b.srcOffsets[1] = { s.right, s.bottom, 1 };
                b.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, dst->m_level, dst->m_layer, 1 };
                b.dstOffsets[0] = { d.left, d.top, 0 };
                b.dstOffsets[1] = { d.right, d.bottom, 1 };
                vkCmdBlitImage(cb, tmp->image, VK_IMAGE_LAYOUT_GENERAL, di.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b,
                               filter == D3DTEXF_POINT ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
                MarkUsed(tmp.get());
            }
        }
    }
    else if (si.depth || di.depth)
    {
        // depth: same size copies only (Direct3D 9's rule too)
        if (si.depth && di.depth && sameSize && si.format == di.format && si.samples == di.samples)
        {
            VkImageCopy c = {};
            c.srcSubresource = { si.aspect, src->m_level, src->m_layer, 1 };
            c.dstSubresource = { di.aspect, dst->m_level, dst->m_layer, 1 };
            c.srcOffset = { s.left, s.top, 0 };
            c.dstOffset = { d.left, d.top, 0 };
            c.extent = { (uint32_t)(s.right - s.left), (uint32_t)(s.bottom - s.top), 1 };
            vkCmdCopyImage(cb, si.image, VK_IMAGE_LAYOUT_GENERAL, di.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        }
    }
    else if (si.samples == di.samples)
    {
        VkImageBlit b = {};
        b.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, src->m_level, src->m_layer, 1 };
        b.srcOffsets[0] = { s.left, s.top, 0 };
        b.srcOffsets[1] = { s.right, s.bottom, 1 };
        b.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, dst->m_level, dst->m_layer, 1 };
        b.dstOffsets[0] = { d.left, d.top, 0 };
        b.dstOffsets[1] = { d.right, d.bottom, 1 };
        vkCmdBlitImage(cb, si.image, VK_IMAGE_LAYOUT_GENERAL, di.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b,
                       filter == D3DTEXF_POINT || sameSize ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    }
    else if (si.samples == 1 && di.samples > 1 &&
             DrawCopy(si, src->m_level, s, di, dst->m_level, dst->m_layer, d, filter != D3DTEXF_POINT && !sameSize))
    {
        // into a multisampled surface: drawn (Direct3D 9 forbids it, DXVK allows it, the upscalers use it)
    }
    else
    {
        static int s_logged;
        if (s_logged++ < 6)
            Log("StretchRect not done: %ux%u fmt %d x%u -> %ux%u fmt %d x%u", si.w, si.h, (int)si.format, si.samples, di.w,
                di.h, (int)di.format, di.samples);
    }
    MarkUsed(&si);
    MarkUsed(&di);
    Barrier();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::UpdateSurface(IDirect3DSurface9 *srcS, const RECT *sr, IDirect3DSurface9 *dstS, const POINT *dp)
{
    DEVLOCK;
    Surface *src = static_cast<Surface *>(srcS), *dst = static_cast<Surface *>(dstS);
    if (!src || !dst || src->m_img || !dst->m_img)
        return D3DERR_INVALIDCALL;
    const FormatInfo &fi = GetFormat(src->m_format);
    RECT s = sr ? *sr : RECT{ 0, 0, (LONG)src->m_w, (LONG)src->m_h };
    const LONG dx = dp ? dp->x : s.left, dy = dp ? dp->y : s.top;
    RECT d = { dx, dy, dx + (s.right - s.left), dy + (s.bottom - s.top) };
    const uint8_t *base = src->Cpu() + (size_t)(s.top / fi.blockDim) * src->Pitch() + (size_t)(s.left / fi.blockDim) * fi.bytesPerBlock;
    UploadImage(*dst->m_img, dst->m_level, dst->m_layer, d, 0, 1, base, src->Pitch(), 0);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::UpdateTexture(IDirect3DBaseTexture9 *, IDirect3DBaseTexture9 *)
{
    DEVLOCK;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetRenderTargetData(IDirect3DSurface9 *rtS, IDirect3DSurface9 *dstS)
{
    DEVLOCK;
    Surface *rt = static_cast<Surface *>(rtS), *dst = static_cast<Surface *>(dstS);
    if (!rt || !dst || !rt->m_img || dst->m_img)
        return D3DERR_INVALIDCALL;
    RECT r = { 0, 0, (LONG)std::min(rt->m_w, dst->m_w), (LONG)std::min(rt->m_h, dst->m_h) };
    ReadbackImage(*rt->m_img, rt->m_level, rt->m_layer, r, dst->Cpu(), dst->Pitch());
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetFrontBufferData(UINT, IDirect3DSurface9 *dst)
{
    DEVLOCK;
    return GetRenderTargetData(m_backBuffer, dst);
}

// ---------------------------------------------------------------------------------------------------------------------
// swap chain and present

#if defined(__ANDROID__)
// Android takes the window's surface away when the app goes to the background (the screen sleeps, another app opens)
// and makes a new one when it comes back. Frames aren't presented in between, and the swap chain and the Vulkan
// surface are made again afterwards: the old ones keep failing ("dequeueBuffer failed: No such device"), and the
// game's screen stayed black after waking the device
static std::atomic<bool> s_appHidden{ false };
static std::atomic<uint32_t> s_surfaceGen{ 0 };

static bool SDLCALL AppLifecycleWatch(void *, SDL_Event *e)
{
    switch (e->type)
    {
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
    case SDL_EVENT_DID_ENTER_BACKGROUND:
        s_appHidden = true;
        break;
    case SDL_EVENT_DID_ENTER_FOREGROUND:
        s_surfaceGen.fetch_add(1);
        s_appHidden = false;
        break;
    default:
        break;
    }
    return true;
}

static void WatchAppLifecycle()
{
    static bool s_added;
    if (!s_added)
    {
        s_added = true;
        SDL_AddEventWatch(AppLifecycleWatch, nullptr);
    }
}
#endif

// the swap chain and the window's surface made again (the old surface is gone or no longer presents)
void Device::ResetSurface()
{
    DestroySwapchain();
    if (m_surface)
        vkDestroySurfaceKHR(g_vk.instance, m_surface, nullptr);
    m_surface = VK_NULL_HANDLE;
    m_scDirty = true;
    Log("window surface lost: making the surface and the swap chain again");
}

bool Device::CreateSwapchain()
{
#if defined(__ANDROID__)
    WatchAppLifecycle();
#endif
    if (!m_surface)
    {
#if defined(_WIN32)
        VkWin32SurfaceCreateInfoKHR si = { VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR };
        si.hinstance = GetModuleHandleA(nullptr);
        si.hwnd = m_window;
        if (vkCreateWin32SurfaceKHR(g_vk.instance, &si, nullptr, &m_surface) != VK_SUCCESS)
        {
            Log("no Vulkan surface on the game window");
            return false;
        }
#else
        // the game's window is an SDL window here (made with SDL_WINDOW_VULKAN, as DXVK-Native needs it too)
        if (!SDL_Vulkan_CreateSurface(reinterpret_cast<SDL_Window *>(m_window), g_vk.instance, nullptr, &m_surface))
        {
            Log("no Vulkan surface on the game window (%s)", SDL_GetError());
            return false;
        }
#endif
        VkBool32 ok = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.phys, g_vk.queueFamily, m_surface, &ok);
        if (!ok)
            Log("the graphics queue cannot present to the game window");
    }
    PresentDrain();
    {
        std::lock_guard<std::mutex> q(g_queueMx);
        vkQueueWaitIdle(g_vk.queue);
        if (g_vk.presentQueue != g_vk.queue)
            vkQueueWaitIdle(g_vk.presentQueue); // drained: the presenter isn't using it
    }
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.phys, m_surface, &caps);
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == UINT32_MAX)
        ext = { m_pp.BackBufferWidth, m_pp.BackBufferHeight };
    // a display mounted sideways (Android handhelds and phones: a portrait panel running a landscape game) reports its
    // size the panel's way round with a 90 / 270 degree transform. The swap chain stays the window's way round
    // (identity) and the display hardware turns it, rather than the frames being drawn turned
    VkSurfaceTransformFlagBitsKHR preTransform = caps.currentTransform;
    s_compositorRotates = false;
    if ((caps.currentTransform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)) &&
        (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR))
    {
        std::swap(ext.width, ext.height);
        preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        s_compositorRotates = true;
        static bool s_said;
        if (!s_said)
        {
            s_said = true;
            Log("display turned %d degrees: the compositor rotates the %ux%u swap chain",
                (caps.currentTransform & VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR) ? 90 : 270, ext.width, ext.height);
        }
    }
    if (!ext.width || !ext.height)
        return false; // minimised
    uint32_t nf = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, m_surface, &nf, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(nf);
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, m_surface, &nf, fmts.data());
    VkSurfaceFormatKHR fmt = fmts.empty() ? VkSurfaceFormatKHR{ VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR } : fmts[0];
    for (auto &f : fmts)
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            fmt = f;
    // vsync (D3DPRESENT_INTERVAL_ONE..): FIFO; off: mailbox (no tearing, lowest latency), else immediate
    uint32_t nm = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, m_surface, &nm, nullptr);
    std::vector<VkPresentModeKHR> modes(nm);
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, m_surface, &nm, modes.data());
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (m_pp.PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE)
    {
        // vsync off: mailbox (no tearing, newest frame) where there is one. Immediate only in exclusive full screen:
        // in a window (borderless included) the desktop compositor shows a frame per refresh anyway, and an immediate
        // swap chain there runs ahead and then blocks in present for 20-30 ms every few frames (Intel: 90 fps with
        // stutters where it could hold the refresh rate) - FIFO, as DXVK ends up with, paces it instead
        // (FIFO relaxed where there is no mailbox: a frame that misses a refresh goes out at once instead of waiting
        // for the next one, which held 120 Hz at 60)
        bool mailbox = false, relaxed = false;
        for (auto m : modes)
        {
            mailbox |= m == VK_PRESENT_MODE_MAILBOX_KHR;
            relaxed |= m == VK_PRESENT_MODE_FIFO_RELAXED_KHR;
        }
        bool immediate = false;
        for (auto m : modes)
            immediate |= m == VK_PRESENT_MODE_IMMEDIATE_KHR;
        if (mailbox)
            mode = VK_PRESENT_MODE_MAILBOX_KHR;
        else if (immediate)
            mode = VK_PRESENT_MODE_IMMEDIATE_KHR; // in a window, Present waits for the last frame (present wait)
        else if (relaxed)
            mode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
        static bool s_listed;
        if (!s_listed)
        {
            s_listed = true;
            std::string l;
            for (auto m : modes)
                l += m == VK_PRESENT_MODE_IMMEDIATE_KHR ? " immediate" : m == VK_PRESENT_MODE_MAILBOX_KHR ? " mailbox"
                     : m == VK_PRESENT_MODE_FIFO_KHR ? " fifo" : m == VK_PRESENT_MODE_FIFO_RELAXED_KHR ? " fifo-relaxed" : " other";
            Log("present modes:%s", l.c_str());
        }
    }
    VkSwapchainCreateInfoKHR ci = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    ci.surface = m_surface;
    // testing: main\vk_tune with "images=N" (swap chain images) / "nopace" (no refresh pacing in a window)
    static int s_tuneImages = -1;
    static bool s_tuneNoPace = false;
    if (s_tuneImages < 0)
    {
        s_tuneImages = 0;
        char exe[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        std::string dir = exe;
        dir = dir.substr(0, dir.find_last_of("\\/") + 1);
        if (FILE *tf = fopen((dir + "main\\vk_tune").c_str(), "rb"))
        {
            char tb[128] = {};
            fread(tb, 1, sizeof(tb) - 1, tf);
            fclose(tf);
            if (const char *im = strstr(tb, "images="))
                s_tuneImages = atoi(im + 7);
            s_tuneNoPace = strstr(tb, "nopace") != nullptr;
            Log("vk_tune: images %d, pacing %s", s_tuneImages, s_tuneNoPace ? "off" : "on");
        }
    }
    m_presentId = 0; // present ids count per swap chain
    m_waitPresents = g_vk.waitForPresent && mode == VK_PRESENT_MODE_IMMEDIATE_KHR && m_pp.Windowed && !s_tuneNoPace;
    // two more than the driver's minimum: the two frames the presenter may hold plus the one acquired next stay within
    // what may be acquired without presenting (validation: "already previously acquired 2 images")
    ci.minImageCount = std::max(caps.minImageCount, s_tuneImages > 0 ? (uint32_t)s_tuneImages : std::max(3u, caps.minImageCount + 2));
    if (caps.maxImageCount)
        ci.minImageCount = std::min(ci.minImageCount, caps.maxImageCount);
    ci.imageFormat = fmt.format;
    ci.imageColorSpace = fmt.colorSpace;
    ci.imageExtent = ext;
    ci.imageArrayLayers = 1;
    // colour attachment only: the frame goes in with a draw (Present). A transfer destination as well can put a
    // driver on a slower copy path for presentation
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = preTransform;
    // opaque where the surface offers it; Android surfaces may offer only "inherit" (the window says)
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR))
        for (VkCompositeAlphaFlagBitsKHR a : { VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                                               VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR })
            if (caps.supportedCompositeAlpha & a)
            {
                ci.compositeAlpha = a;
                break;
            }
    ci.presentMode = mode;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = m_swapchain;
    VkSwapchainKHR sc = VK_NULL_HANDLE;
    if (vkCreateSwapchainKHR(g_vk.dev, &ci, nullptr, &sc) != VK_SUCCESS)
    {
        Log("could not create the swap chain (%ux%u)", ext.width, ext.height);
        return false;
    }
    DestroySwapchain();
    m_swapchain = sc;
    uint32_t ni = 0;
    vkGetSwapchainImagesKHR(g_vk.dev, sc, &ni, nullptr);
    m_scMaxAcquired = ni > caps.minImageCount ? ni - caps.minImageCount + 1 : 1;
    m_scImages.resize(ni);
    vkGetSwapchainImagesKHR(g_vk.dev, sc, &ni, m_scImages.data());
    // the images as draw targets (Present copies the frame in with a draw, as DXVK does)
    m_scImageObjs.clear();
    for (VkImage im : m_scImages)
    {
        auto o = std::make_shared<Image>();
        o->image = im;
        o->external = true;
        o->format = fmt.format;
        o->w = ext.width;
        o->h = ext.height;
        o->renderTarget = true;
        o->usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        m_scImageObjs.push_back(o);
    }
    VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    m_scDone.resize(ni);
    for (auto &s : m_scDone)
        vkCreateSemaphore(g_vk.dev, &sci, nullptr, &s);
    for (auto &s : m_acquire)
        vkCreateSemaphore(g_vk.dev, &sci, nullptr, &s);
    m_scExtent = ext;
    m_scFormat = fmt.format;
    m_scMode = mode;
    m_scDirty = false;
    Log("swap chain: %ux%u, %u images, %s", ext.width, ext.height, ni,
        mode == VK_PRESENT_MODE_FIFO_KHR ? "vsync" : mode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox"
        : mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR ? "fifo relaxed" : "immediate");
    return true;
}

void Device::DestroySwapchain()
{
    if (!m_swapchain)
        return;
    PresentDrain();
    {
        std::lock_guard<std::mutex> q(g_queueMx);
        vkQueueWaitIdle(g_vk.queue);
        if (g_vk.presentQueue != g_vk.queue)
            vkQueueWaitIdle(g_vk.presentQueue); // drained: the presenter isn't using it
    }
    for (auto s : m_scDone)
        vkDestroySemaphore(g_vk.dev, s, nullptr);
    for (auto &s : m_acquire)
    {
        if (s)
            vkDestroySemaphore(g_vk.dev, s, nullptr);
        s = VK_NULL_HANDLE;
    }
    m_scDone.clear();
    m_scImages.clear();
    m_scImageObjs.clear();
    RunDeferred(false); // their views go before the swap chain (the queue is idle: all of them are due)
    vkDestroySwapchainKHR(g_vk.dev, m_swapchain, nullptr);
    m_swapchain = VK_NULL_HANDLE;
}

#if defined(BO1Z_HAS_OPENXR)
// VR: the two eyes the game drew this frame (gfx_d3d/rb_backend.cpp hands them over), and the headset's images as draw
// targets
static std::shared_ptr<Image> s_xrEye[2];
static std::map<VkImage, std::shared_ptr<Image>> s_xrImages;
static bo1xr::View s_xrViews[2];

void XrSetEyes(IDirect3DSurface9 *l, IDirect3DSurface9 *r)
{
    s_xrEye[0] = l ? static_cast<Surface *>(l)->m_img : nullptr;
    s_xrEye[1] = r ? static_cast<Surface *>(r)->m_img : nullptr;
}

bool Device::XrCopyInto(Image &src, const bo1xr::EyeImage &ei, const char *what)
{
    std::shared_ptr<Image> &dst = s_xrImages[ei.image];
    if (!dst)
    {
        dst = std::make_shared<Image>();
        dst->image = ei.image;
        dst->external = true;
        dst->format = ei.format;
        dst->w = ei.w;
        dst->h = ei.h;
        dst->renderTarget = true;
        dst->usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    }
    VkCommandBuffer cb = MainCmd();
    VkImageMemoryBarrier2 b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = ei.image;
    b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkDependencyInfo di = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &di);
    const RECT sr = { 0, 0, (LONG)src.w, (LONG)src.h };
    const RECT dr = { 0, 0, (LONG)ei.w, (LONG)ei.h };
    // the game's picture is gamma-encoded: read through an sRGB view and written through one, it lands unchanged
    const bool ok = src.samples == 1 && DrawCopy(src, 0, sr, *dst, 0, 0, dr, true, true);
    static int s_log;
    if (s_log++ < 4)
        Log("VR: %s %ux%u (format %d, sRGB view %s) into the headset's %ux%u (format %d): %s", what, src.w, src.h,
            (int)src.format, src.HasSrgb() ? "yes" : "no", ei.w, ei.h, (int)ei.format, ok ? "ok" : "failed");
    cb = MainCmd();
    b.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    b.dstAccessMask = 0;
    b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    vkCmdPipelineBarrier2(cb, &di);
    return ok;
}

bool Device::XrCopyEyes()
{
    if (!s_xrEye[0] || !s_xrEye[1] || !bo1xr::TakeRenderedViews(s_xrViews))
        return false;
    for (int e = 0; e < 2; ++e)
    {
        bo1xr::EyeImage ei;
        if (!bo1xr::AcquireEye(e, ei) || !XrCopyInto(*s_xrEye[e], ei, e ? "right eye" : "left eye"))
            return false;
    }
    return true;
}

bool Device::XrCopyScreen()
{
    // a frame without eyes (a loading screen, a menu): the whole picture on the flat screen
    if (!m_backBuffer || !m_backBuffer->m_img)
        return false;
    bo1xr::EyeImage ei;
    return bo1xr::AcquireScreen(ei) && XrCopyInto(*m_backBuffer->m_img, ei, "screen");
}
#endif

void Device::FrameStats()
{
    if (m_frame % 300 == 0)
    {
        Log("frame %llu: %.2f ms avg (%.0f fps), worst %.1f ms, %u hitches over 50 ms", (unsigned long long)m_frame,
            m_frameMsSum / 300.0, 300000.0 / std::max(1.0, m_frameMsSum), m_frameMsMax, m_hitches);
        if (g_ft.n)
            Log("frame %llu: GPU %.2f ms per frame avg, worst %.2f ms (%u frames timed); scene %ux%u; foveated passes %.1f per frame",
                (unsigned long long)m_frame, g_ft.msSum / g_ft.n, g_ft.msMax, g_ft.n, m_pp.BackBufferWidth,
                m_pp.BackBufferHeight, m_fovPasses / 300.0);
        m_fovPasses = 0;
        g_ft.msSum = g_ft.msMax = 0.0;
        g_ft.n = 0;
        m_frameMsSum = m_frameMsMax = 0.0;
        m_hitches = 0;
        Log("frame %llu: occlusion queries %u read (%u from the issue before), %u not ready, %u flushes; %u submissions; "
            "per frame: draws %.2f ms CPU, waiting for the GPU at Present %.2f ms", (unsigned long long)m_frame, m_qReads,
            m_qPrevReads, m_qNotReady, m_qFlushes,
            m_submits, m_drawNs / 300.0 / 1e6, m_presentWaitNs / 300.0 / 1e6);
        Log("frame %llu: GPU waits %llu (%.2f ms per frame); %llu memory allocations, %llu buffers, %llu images made",
            (unsigned long long)m_frame, (unsigned long long)g_statWaits.exchange(0), g_statWaitNs.exchange(0) / 300.0 / 1e6,
            (unsigned long long)g_statAllocs.exchange(0), (unsigned long long)g_statBuffers.exchange(0),
            (unsigned long long)g_statImages.exchange(0));
        Log("frame %llu: per frame: acquire %.2f ms, waiting for the presenter %.2f ms (presents themselves %.2f ms), "
            "submit %.2f ms; %.1f rendering scopes (%.1f ended for new targets, %.1f for an sRGB switch), %.1f barriers",
            (unsigned long long)m_frame, m_acquireMs / 300.0, m_presentMs / 300.0, m_presentNsAcc.exchange(0) / 300.0 / 1e6,
            m_submitNs / 300.0 / 1e6,
            m_passes / 300.0, m_passBreaksTarget / 300.0, m_passBreaksSrgb / 300.0, m_barriers / 300.0);
        m_passes = m_passBreaksTarget = m_passBreaksSrgb = m_barriers = 0;
        m_acquireMs = m_presentMs = 0.0;
        m_submitNs = 0;
        m_drawNs = m_presentWaitNs = 0;
        m_qReads = m_qPrevReads = m_qNotReady = m_qFlushes = m_submits = 0;
        Log("frame %llu: %.0f draws per frame joined to the one before; %.1f scopes a frame not loading their target",
            (unsigned long long)m_frame, m_mergedDraws / 300.0, m_overwritePasses / 300.0);
        m_overwritePasses = 0;
        m_mergedDraws = 0;
        uint64_t bFast = 0, bSlow = 0, bRevokes = 0;
        g_devMx.TakeBiasStats(bFast, bSlow, bRevokes);
        Log("frame %llu: pipeline choice reused for %llu draws; device lock found held by another thread %llu times; "
            "render thread's locks per frame %.0f without barriers, %.0f with the mutex; %.1f revocations per frame",
            (unsigned long long)m_frame, (unsigned long long)m_fastHits, (unsigned long long)g_devMx.TakeContended(),
            bFast / 300.0, bSlow / 300.0, bRevokes / 300.0);
        m_fastHits = 0;
        if (g_vkDrawProf)
        {
            uint64_t sum = 0;
            for (int k = 0; k < 6; ++k)
                sum += m_prof[k];
            const double dn = (double)std::max<uint64_t>(1, m_profDraws);
            Log("frame %llu: draw profile (ticks per draw): lock %.0f, pipeline choice %.0f, pass+bind %.0f, dynamic state "
                "%.0f, constants+textures %.0f, vertices+draw %.0f; total %.0f",
                (unsigned long long)m_frame, m_prof[0] / dn, m_prof[1] / dn, m_prof[5] / dn, m_prof[2] / dn, m_prof[3] / dn,
                m_prof[4] / dn, sum / dn);
            Log("frame %llu: constants+textures: uploads %.0f, texture descriptors %.0f, push %.0f; %.2f pushes and %.1f "
                "descriptor writes per draw",
                (unsigned long long)m_frame, m_prof[6] / dn, m_prof[7] / dn, m_prof[8] / dn, m_profPushes / dn,
                m_profWrites / dn);
            memset(m_prof, 0, sizeof(m_prof));
            {
                std::vector<std::pair<const void *, TargetDraws>> v(m_profTargets.begin(), m_profTargets.end());
                std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) { return a.second.draws > b.second.draws; });
                std::string l;
                for (size_t i = 0; i < v.size() && i < 8; ++i)
                {
                    char b[96];
                    snprintf(b, sizeof(b), " %.0f %s%ux%u fmt %u;", v[i].second.draws / 300.0,
                             v[i].second.depthOnly ? "depth " : "", v[i].second.w, v[i].second.h, v[i].second.fmt);
                    l += b;
                }
                Log("frame %llu: draws per frame by target:%s", (unsigned long long)m_frame, l.c_str());
                m_profTargets.clear();
                std::vector<std::pair<uint64_t, KindDraws>> k(m_profKinds.begin(), m_profKinds.end());
                std::sort(k.begin(), k.end(), [](const auto &a, const auto &b) { return a.second.draws > b.second.draws; });
                std::string kl;
                for (size_t i = 0; i < k.size() && i < 10; ++i)
                {
                    const uint64_t c = k[i].first;
                    char b[120];
                    snprintf(b, sizeof(b), " %.0f@%ux%u stride %u streams %x%s%s (%.0f tris);", k[i].second.draws / 300.0,
                             (unsigned)(c >> 52 & 0xFFF), (unsigned)(c >> 40 & 0xFFF), (unsigned)(c >> 32 & 0xFF),
                             (unsigned)(c >> 24 & 0xFF), (c >> 16 & 1) ? " UP" : "", (c >> 17 & 1) ? " idx" : "",
                             (double)k[i].second.prims / (double)std::max<uint64_t>(1, k[i].second.draws));
                    kl += b;
                }
                Log("frame %llu: draws per frame by kind:%s", (unsigned long long)m_frame, kl.c_str());
                m_profKinds.clear();
            }
            m_profDraws = m_profPushes = m_profWrites = 0;
        }
        Log("frame %llu: %llu draws; dropped: %llu compiling, %llu failed, %llu no shader info, %llu no target, %llu no "
            "stream, %llu no pass; pipelines %u / %u built",
            (unsigned long long)m_frame, (unsigned long long)m_draws, (unsigned long long)m_dropCompiling,
            (unsigned long long)m_dropFailed, (unsigned long long)m_dropInfo, (unsigned long long)m_dropTarget,
            (unsigned long long)m_dropStream, (unsigned long long)m_dropPass, (unsigned)m_jobsDone.load(),
            (unsigned)m_jobsTotal.load());
        m_draws = m_dropCompiling = m_dropFailed = m_dropInfo = m_dropTarget = m_dropStream = m_dropPass = 0;
    }
}

HRESULT STDMETHODCALLTYPE Device::Present(const RECT *, const RECT *, HWND, const RGNDATA *)
{
    DEVLOCK;
    g_devMx.Rearm(); // the render thread's lock without barriers again, for the next frame
    GpuPhase(7, -1);
    GpuPhaseCollect(m_frame % 300 == 299);
    if (g_vk.dumpGlsl && m_frame == 1200)
    {
        char b[80];
        snprintf(b, sizeof(b), "Present backbuffer %04x",
                 m_backBuffer && m_backBuffer->m_img ? (unsigned)((uintptr_t)m_backBuffer->m_img.get() >> 4 & 0xFFFF) : 0u);
        DbgSeq(b);
        DbgSeq("end");
    }
    ++m_frame;
    if (g_deviceLost)
    {
        // the GPU stopped on something this renderer gave it: the log says what was new, and the game ends with a
        // message instead of waiting for the GPU for ever
        static bool s_reported;
        if (!s_reported)
        {
            s_reported = true;
            Log("the GPU stopped (device lost) at frame %llu", (unsigned long long)m_frame);
            LogRecentPipelines();
            ::Sys_Error((char *)"The graphics driver stopped responding (Vulkan device lost) while drawing frame %llu with "
                              "the native Vulkan renderer.\n\nmain\\console_mp.log has the details. Choosing "
                              "Vulkan (DXVK) in the launcher's Graphics settings avoids the native renderer.",
                      (unsigned long long)m_frame);
        }
        return D3D_OK;
    }
    if ((m_frame & 15) == 0)
        FullscreenFocusCheck();
#if defined(BO1Z_HAS_OPENXR)
    if (bo1xr::Enabled())
    {
        // VR: the frame goes to the headset, not the window (a window the headset's compositor hides never has its
        // presents taken: the game would stop). The runtime paces it (xrWaitFrame); the eyes are copied into its
        // images, and the frame is ended once they are drawn
        EndPass();
        bool render = false, xrFrame = false, eyes = false;
        static int s_vis = -1;
        if ((int)bo1xr::Visible() != s_vis)
        {
            s_vis = (int)bo1xr::Visible();
            Log("VR: the headset %s", s_vis ? "shows the game" : "doesn't show the game");
        }
        // (timing: the runtime's wait, the wait for the GPU, the GPU's own time; logged every 300 frames)
        static double s_beginMs, s_gpuWaitMs, s_frameMs;
        static int s_timed;
        static auto s_last = std::chrono::steady_clock::now();
        const auto b0 = std::chrono::steady_clock::now();
        if (bo1xr::FrameBegin(render))
        {
            xrFrame = true;
            eyes = render && XrCopyEyes();
            if (render && (!eyes || bo1xr::WantsScreen()))
                XrCopyScreen();
        }
        s_beginMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - b0).count();
        s_xrEye[0] = s_xrEye[1] = nullptr;
        if (FrameTimerReady() && g_ft.started[g_ft.cur])
        {
            vkCmdWriteTimestamp2(MainCmd(), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, g_ft.pool, 2 * g_ft.cur + 1);
            g_ft.ended[g_ft.cur] = true;
        }
        const uint64_t value = g_recording.load();
        Submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
        if (g_ft.pool)
        {
            g_ft.cur = (g_ft.cur + 1) % 8;
            FrameTimerCollect(g_ft.cur);
            VkCommandBuffer nc = MainCmd();
            vkCmdResetQueryPool(nc, g_ft.pool, 2 * g_ft.cur, 2);
            vkCmdWriteTimestamp2(nc, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, g_ft.pool, 2 * g_ft.cur);
            g_ft.started[g_ft.cur] = true;
        }
        if (xrFrame)
        {
            // the runtime may take the images once their commands are on the queue (the same queue: in order)
            PresentDrain();
            bo1xr::FrameEnd(eyes, s_xrViews);
        }
        {
            // at most two frames on the GPU (the latency the head's pose predicted for)
            static uint64_t s_vals[3];
            static int s_vi;
            s_vals[s_vi] = value;
            s_vi = (s_vi + 1) % 3;
            const auto w0 = std::chrono::steady_clock::now();
            WaitCompleted(s_vals[s_vi]);
            s_gpuWaitMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count();
        }
        {
            const auto now = std::chrono::steady_clock::now();
            const double fm = std::chrono::duration<double, std::milli>(now - s_last).count();
            s_frameMs += fm;
            s_last = now;
            // (the headset's frames as they come, smoothed: adaptive foveation sees missed frames in it)
            if (fm > 0.0 && fm < 200.0)
                g_xrFrameMs = g_xrFrameMs > 0.0 ? g_xrFrameMs + (fm - g_xrFrameMs) * 0.1 : fm;
            if (++s_timed == 300)
            {
                Log("VR frames: %.2f ms avg (%.0f fps); waiting for the runtime %.2f ms, for the GPU %.2f ms; GPU %.2f ms "
                    "per frame, worst %.2f",
                    s_frameMs / 300.0, 300000.0 / std::max(1.0, s_frameMs), s_beginMs / 300.0, s_gpuWaitMs / 300.0,
                    g_ft.n ? g_ft.msSum / g_ft.n : 0.0, g_ft.msMax);
                s_timed = 0;
                s_beginMs = s_gpuWaitMs = s_frameMs = 0.0;
                g_ft.msSum = g_ft.msMax = 0.0;
                g_ft.n = 0;
            }
        }
        if (!xrFrame && !bo1xr::Running())
            std::this_thread::sleep_for(std::chrono::milliseconds(8)); // (no session yet: no spinning)
        else if (!xrFrame && !bo1xr::Visible() && !bo1vr::XrSimulated()) // (testing: frames as if shown)
            std::this_thread::sleep_for(std::chrono::milliseconds(4)); // (not shown: a gentle pace, the GPU kept cool)
        FrameStats();
        return D3D_OK;
    }
#endif
#if defined(__ANDROID__)
    if (s_appHidden.load())
    {
        // in the background: no surface to present to. The frame's work still goes to the GPU; the game isn't held up
        // spinning frames meanwhile
        Flush(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        return D3D_OK;
    }
    if (m_surfaceGen != s_surfaceGen.load())
    {
        const bool first = m_surfaceGen == 0 && !m_swapchain;
        m_surfaceGen = s_surfaceGen.load();
        if (!first)
            m_surfaceLost = true;
    }
#endif
    if (m_surfaceLost.exchange(false))
        ResetSurface();
    if (m_presentOutOfDate.exchange(false))
        m_scDirty = true;
    if (m_scDirty || !m_swapchain)
        CreateSwapchain();
    EndPass();
    if (!m_swapchain || !m_backBuffer || !m_backBuffer->m_img)
    {
        Flush(false);
        return D3D_OK;
    }
    VkSemaphore acquire = m_acquire[m_acquireIdx];
    m_acquireIdx = (m_acquireIdx + 1) % 4;
    uint32_t idx = 0;
    const auto a0 = std::chrono::steady_clock::now();
    {
        // never more images acquired than the swap chain allows without presenting (the presenter holds the queued
        // ones): an acquire past that waits for ever
        std::unique_lock<std::mutex> lk(m_pmx);
        m_pdone.wait(lk, [this] { return (uint32_t)m_presentsQueued < m_scMaxAcquired || m_pquit; });
    }
    VkResult r;
    {
        std::lock_guard<std::mutex> sc(m_scMx);
        r = vkAcquireNextImageKHR(g_vk.dev, m_swapchain, UINT64_MAX, acquire, VK_NULL_HANDLE, &idx);
    }
    const double acqMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a0).count();
    m_acquireMs += acqMs;
    if (r == VK_ERROR_OUT_OF_DATE_KHR)
    {
        m_scDirty = true;
        Flush(false);
        return D3D_OK;
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
    {
        if (r == VK_ERROR_SURFACE_LOST_KHR)
            m_surfaceLost = true;
        Flush(false);
        return D3D_OK;
    }
    Image &bb = *m_backBuffer->m_img;
    VkCommandBuffer cb = MainCmd();
    std::shared_ptr<Image> resolved;
    VkImage srcImage = bb.image;
    if (bb.samples > 1)
    {
        // one copy, made again only when the size or format changes (a 4K image a frame was a lot of allocations)
        if (!m_presentResolve || m_presentResolve->w != bb.w || m_presentResolve->h != bb.h ||
            m_presentResolve->d3dFormat != m_backBuffer->m_format)
            m_presentResolve = CreateImage(m_backBuffer->m_format, VK_IMAGE_VIEW_TYPE_2D, bb.w, bb.h, 1, 1, 1, true, false);
        resolved = m_presentResolve;
        if (resolved)
        {
            Barrier(); // the last frame's blit from it is done before the resolve writes it
            VkImageResolve rv = {};
            rv.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            rv.dstSubresource = rv.srcSubresource;
            rv.extent = { bb.w, bb.h, 1 };
            vkCmdResolveImage(cb, bb.image, VK_IMAGE_LAYOUT_GENERAL, resolved->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rv);
            Barrier();
            srcImage = resolved->image;
            MarkUsed(resolved.get());
        }
    }
    // the frame into the swap chain image with a draw (GENERAL while drawn, then PRESENT_SRC)
    VkImageMemoryBarrier2 b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = m_scImages[idx];
    b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkDependencyInfo di = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &di);
    {
        Image &srcImg = resolved ? *resolved : bb;
        const bool same = bb.w == m_scExtent.width && bb.h == m_scExtent.height;
        const RECT sr = { 0, 0, (LONG)bb.w, (LONG)bb.h };
        const RECT dr = { 0, 0, (LONG)m_scExtent.width, (LONG)m_scExtent.height };
        static bool s_failLogged;
        if (!DrawCopy(srcImg, 0, sr, *m_scImageObjs[idx], 0, 0, dr, !same) && !s_failLogged)
        {
            s_failLogged = true;
            Log("Present: the copy into the swap chain image failed");
        }
        (void)srcImage;
        cb = MainCmd();
    }
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    // the stage the present's semaphore is signalled at (Submit: ALL_COMMANDS): with NONE nothing ordered the layout
    // transition before that signal, and the present could read the image mid-transition (validation:
    // SYNC-HAZARD-PRESENT-AFTER-WRITE)
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = 0;
    b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vkCmdPipelineBarrier2(cb, &di);
    MarkUsed(&bb);
    if (FrameTimerReady() && g_ft.started[g_ft.cur])
    {
        vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, g_ft.pool, 2 * g_ft.cur + 1);
        g_ft.ended[g_ft.cur] = true;
    }
    const uint64_t frameValue = g_recording.load();
    Submit(acquire, m_scDone[idx]);
    if (g_ft.pool)
    {
        // the next frame's start, at the head of its commands (its slot's last use, eight frames ago, read first)
        g_ft.cur = (g_ft.cur + 1) % 8;
        FrameTimerCollect(g_ft.cur);
        VkCommandBuffer nc = MainCmd();
        vkCmdResetQueryPool(nc, g_ft.pool, 2 * g_ft.cur, 2);
        vkCmdWriteTimestamp2(nc, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, g_ft.pool, 2 * g_ft.cur);
        g_ft.started[g_ft.cur] = true;
    }
    VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &m_scDone[idx];
    pi.swapchainCount = 1;
    pi.pSwapchains = &m_swapchain;
    pi.pImageIndices = &idx;
    // to the presenter thread; at most two presents waiting there (the game records the next frame meanwhile)
    const auto p0 = std::chrono::steady_clock::now();
    {
        std::unique_lock<std::mutex> lk(m_pmx);
        PresentJob job;
        job.present = true;
        job.sc = m_swapchain;
        job.idx = idx;
        job.wait = m_scDone[idx];
        job.id = ++m_presentId;
        m_pjobs.push_back(job);
        ++m_ppending;
        ++m_presentsQueued;
        m_pcv.notify_one();
        m_pdone.wait(lk, [this] { return m_presentsQueued <= 2 || m_pquit; });
    }
    const double presMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - p0).count();
    m_presentMs += presMs;
    if (acqMs + presMs > 30.0 && m_slowPresents++ < 20)
        Log("frame %llu: acquire %.1f ms, waiting for the presenter %.1f ms", (unsigned long long)m_frame, acqMs, presMs);
    // at most two frames queued on the GPU (input latency, and the CPU can't run away)
    static uint64_t s_frames[3];
    static int s_fi;
    s_frames[s_fi] = frameValue;
    s_fi = (s_fi + 1) % 3;
    {
        const auto w0 = std::chrono::steady_clock::now();
        WaitCompleted(s_frames[s_fi]);
        m_presentWaitNs += (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - w0).count();
    }
    // the pipeline cache goes to disk (on a worker, off the frame) only after new pipelines were built
    const unsigned done = m_jobsDone.load();
    if (m_frame % 600 == 0 && done != m_savedJobs && done == m_jobsTotal.load())
    {
        Enqueue([] { SavePipelineCache(); });
        m_savedJobs = m_jobsTotal.load(); // counting the save itself
    }
    {
        // frame pacing: average and worst frame time over the last 300 frames (the worst one is the stutter)
        static auto last = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(now - last).count();
        last = now;
        m_frameMsSum += ms;
        m_frameMsMax = std::max(m_frameMsMax, ms);
        if (ms > 50.0)
            ++m_hitches;
    }
    FrameStats();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::Reset(D3DPRESENT_PARAMETERS *pp)
{
    DEVLOCK;
    if (!pp)
        return D3DERR_INVALIDCALL;
    Flush(true);
    m_pp = *pp;
    m_pp.BackBufferWidth = pp->BackBufferWidth;
    m_pp.BackBufferHeight = pp->BackBufferHeight;
    CreateBackBuffer();
    pp->BackBufferWidth = m_pp.BackBufferWidth;
    pp->BackBufferHeight = m_pp.BackBufferHeight;
    m_fsSuspended = false;
    ApplyDisplayMode();
    m_scDirty = true;
    return D3D_OK;
}

// the upscaler submits to the queue itself: what the device handed to the queue thread goes first
void STDMETHODCALLTYPE InteropDevice::LockSubmissionQueue()
{
    g_devMx.lock();
    if (g_device)
        g_device->QueueDrain();
    g_queueMx.lock();
}

void Device::PresenterLoop()
{
    for (;;)
    {
        PresentJob j;
        {
            std::unique_lock<std::mutex> lk(m_pmx);
            m_pcv.wait(lk, [this] { return m_pquit || !m_pjobs.empty(); });
            if (m_pjobs.empty())
                return; // quitting, nothing left
            j = m_pjobs.front();
            m_pjobs.pop_front();
        }
        if (!j.present)
        {
            VkCommandBufferSubmitInfo cbs[2] = { { VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO },
                                                 { VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO } };
            for (uint32_t k = 0; k < j.ncb; ++k)
                cbs[k].commandBuffer = j.cbs[k];
            VkSemaphoreSubmitInfo waitInfo = { VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
            waitInfo.semaphore = j.waitSem;
            waitInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            VkSemaphoreSubmitInfo sig[2] = { { VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO }, { VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO } };
            sig[0].semaphore = g_vk.timeline;
            sig[0].value = j.value;
            sig[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            sig[1].semaphore = j.signalSem;
            sig[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            VkSubmitInfo2 si = { VK_STRUCTURE_TYPE_SUBMIT_INFO_2 };
            si.waitSemaphoreInfoCount = j.waitSem ? 1 : 0;
            si.pWaitSemaphoreInfos = &waitInfo;
            si.commandBufferInfoCount = j.ncb;
            si.pCommandBufferInfos = cbs;
            si.signalSemaphoreInfoCount = j.signalSem ? 2 : 1;
            si.pSignalSemaphoreInfos = sig;
            VkResult r;
            {
                std::lock_guard<std::mutex> q(g_queueMx);
                r = vkQueueSubmit2(g_vk.queue, 1, &si, VK_NULL_HANDLE);
            }
            static int failures = 0;
            if (r != VK_SUCCESS && failures++ < 3)
                Log("submit failed (%d)%s", (int)r, r == VK_ERROR_DEVICE_LOST ? ": device lost" : "");
            if (r == VK_ERROR_DEVICE_LOST)
                g_deviceLost = true;
            {
                std::lock_guard<std::mutex> lk(m_pmx);
                --m_ppending;
            }
            m_pdone.notify_all();
            continue;
        }
        VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &j.wait;
        pi.swapchainCount = 1;
        pi.pSwapchains = &j.sc;
        pi.pImageIndices = &j.idx;
        VkPresentIdKHR pid = { VK_STRUCTURE_TYPE_PRESENT_ID_KHR };
        if (m_waitPresents)
        {
            pid.swapchainCount = 1;
            pid.pPresentIds = &j.id;
            pi.pNext = &pid;
        }
        const auto p0 = std::chrono::steady_clock::now();
        VkResult r;
        {
            std::lock_guard<std::mutex> sc(m_scMx); // not while the render thread acquires from the same swap chain
            if (g_vk.presentQueue != g_vk.queue)
                r = vkQueuePresentKHR(g_vk.presentQueue, &pi); // its own queue: only this thread uses it
            else
            {
                std::lock_guard<std::mutex> q(g_queueMx);
                r = vkQueuePresentKHR(g_vk.queue, &pi);
            }
        }
        if (m_waitPresents && j.id > 1 && r >= 0)
        {
            // at most one frame waiting for the screen (a timeout so a hidden window never hangs the game)
            std::lock_guard<std::mutex> sc(m_scMx);
            if (g_vk.waitForPresent(g_vk.dev, j.sc, j.id - 1, 100000000ull) == VK_ERROR_OUT_OF_DATE_KHR)
                r = VK_ERROR_OUT_OF_DATE_KHR;
        }
        m_presentNsAcc += (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - p0).count();
        // (suboptimal is Android saying the compositor turns the frames: chosen above, not a reason to remake it)
        if (r == VK_ERROR_OUT_OF_DATE_KHR || (r == VK_SUBOPTIMAL_KHR && !s_compositorRotates))
            m_presentOutOfDate = true;
        if (r == VK_ERROR_DEVICE_LOST)
            g_deviceLost = true;
        if (r == VK_ERROR_SURFACE_LOST_KHR)
            m_surfaceLost = true;
        {
            std::lock_guard<std::mutex> lk(m_pmx);
            --m_ppending;
            --m_presentsQueued;
        }
        m_pdone.notify_all();
    }
}

// every present handed to the presenter has been made (before the swap chain changes, or the queue waits idle)
void Device::PresentDrain()
{
    std::unique_lock<std::mutex> lk(m_pmx);
    m_pdone.wait(lk, [this] { return m_ppending == 0 || m_pquit; });
}

#if defined(_WIN32)
// window calls from the render thread in the window's own DPI awareness (coordinates are not rescaled between them)
struct WindowDpiScope
{
    typedef HANDLE(WINAPI *SetFn)(HANDLE);
    typedef HANDLE(WINAPI *GetFn)(HWND);
    HANDLE old = nullptr;
    SetFn set = nullptr;
    explicit WindowDpiScope(HWND w)
    {
        HMODULE u = GetModuleHandleA("user32.dll");
        set = u ? (SetFn)(void *)GetProcAddress(u, "SetThreadDpiAwarenessContext") : nullptr;
        GetFn get = u ? (GetFn)(void *)GetProcAddress(u, "GetWindowDpiAwarenessContext") : nullptr;
        if (set && get && w)
            old = set(get(w));
    }
    ~WindowDpiScope()
    {
        if (set && old)
            set(old);
    }
};

void Device::ApplyDisplayMode()
{
    if (m_pp.Windowed || !m_window)
    {
        RestoreDisplayMode();
        return;
    }
    WindowDpiScope dpi(m_window);
    HMONITOR mon = MonitorFromWindow(m_window, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi))
        return;
    DEVMODEW dm = {};
    dm.dmSize = sizeof(dm);
    dm.dmPelsWidth = m_pp.BackBufferWidth;
    dm.dmPelsHeight = m_pp.BackBufferHeight;
    dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
    if (m_pp.FullScreen_RefreshRateInHz)
    {
        dm.dmDisplayFrequency = m_pp.FullScreen_RefreshRateInHz;
        dm.dmFields |= DM_DISPLAYFREQUENCY;
    }
    LONG r = ChangeDisplaySettingsExW(mi.szDevice, &dm, nullptr, CDS_FULLSCREEN, nullptr);
    if (r != DISP_CHANGE_SUCCESSFUL && (dm.dmFields & DM_DISPLAYFREQUENCY))
    {
        dm.dmFields &= ~DM_DISPLAYFREQUENCY; // the size without that refresh rate
        r = ChangeDisplaySettingsExW(mi.szDevice, &dm, nullptr, CDS_FULLSCREEN, nullptr);
    }
    if (r != DISP_CHANGE_SUCCESSFUL)
    {
        Log("exclusive full screen: the display refused %ux%u (%ld); staying at the desktop's mode", m_pp.BackBufferWidth,
            m_pp.BackBufferHeight, (long)r);
    }
    else
    {
        wcsncpy(m_fsDisplay, mi.szDevice, 31);
        m_fsActive = true;
    }
    // the window over the whole (new) display, on top, as Direct3D 9 places it (asynchronous: the window belongs to the
    // main thread, which may be waiting on this one)
    GetMonitorInfoW(mon, &mi);
    SetWindowPos(m_window, HWND_TOPMOST, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                 mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS | SWP_SHOWWINDOW);
    if (m_fsActive)
        Log("exclusive full screen: %ux%u at %u Hz", m_pp.BackBufferWidth, m_pp.BackBufferHeight,
            (unsigned)m_pp.FullScreen_RefreshRateInHz);
    m_scDirty = true;
}

void Device::RestoreDisplayMode()
{
    if (!m_fsActive)
        return;
    WindowDpiScope dpi(m_window);
    ChangeDisplaySettingsExW(m_fsDisplay, nullptr, nullptr, 0, nullptr);
    m_fsActive = false;
    if (m_window)
        SetWindowPos(m_window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    m_scDirty = true;
}

// Alt+Tab out of exclusive full screen: the desktop's mode back and the game minimised; back in: the game's mode again
void Device::FullscreenFocusCheck()
{
    if (m_pp.Windowed || !m_window)
        return;
    if (m_fsActive && !IsIconic(m_window))
    {
        // Windows moves and rescales windows when the display mode changes (a DPI change with it: 2560x1440 at 150%
        // left the window 1707x960): it goes back over the whole monitor
        WindowDpiScope dpi(m_window);
        MONITORINFO mi = {};
        mi.cbSize = sizeof(mi);
        RECT wr = {};
        if (GetMonitorInfoW(MonitorFromWindow(m_window, MONITOR_DEFAULTTOPRIMARY), &mi) && GetWindowRect(m_window, &wr) &&
            (wr.left != mi.rcMonitor.left || wr.top != mi.rcMonitor.top || wr.right != mi.rcMonitor.right ||
             wr.bottom != mi.rcMonitor.bottom))
        {
            static int s_logged;
            if (s_logged++ < 5)
                Log("exclusive full screen: the window was %ld,%ld-%ld,%ld, back over the monitor %ld,%ld-%ld,%ld", wr.left,
                    wr.top, wr.right, wr.bottom, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.bottom);
            SetWindowPos(m_window, HWND_TOPMOST, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
            m_scDirty = true;
        }
    }
    const bool front = GetForegroundWindow() == m_window;
    if ((m_fsActive || !m_fsSuspended) && !front && !IsIconic(m_window))
    {
        RestoreDisplayMode();
        m_fsSuspended = true;
        ShowWindowAsync(m_window, SW_MINIMIZE);
    }
    else if (m_fsSuspended && front && !IsIconic(m_window))
    {
        m_fsSuspended = false;
        ApplyDisplayMode();
    }
}

#else
// Linux / Android: full screen is the SDL window's (the platform layer sets it); no display mode change here
void Device::ApplyDisplayMode()
{
    m_scDirty = true;
}

void Device::RestoreDisplayMode()
{
    m_fsActive = false;
}

void Device::FullscreenFocusCheck()
{
}
#endif

void Device::CompileStatus(unsigned int *done, unsigned int *total)
{
    if (done)
        *done = m_jobsDone.load();
    if (total)
        *total = m_jobsTotal.load();
}
} // namespace bo1vk

#if defined(BO1Z_HAS_OPENXR)
// VR (gfx_d3d/rb_backend.cpp): this frame's two eyes, for the headset
void BO1Vk_XrSetEyes(IDirect3DSurface9 *l, IDirect3DSurface9 *r)
{
    bo1vk::XrSetEyes(l, r);
}
#endif
