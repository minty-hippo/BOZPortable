// BOZportable Metal renderer: IDirect3D9 and IDirect3DDevice9.
//
// The device records Direct3D 9 state as the engine sets it. Stage 1 turns Clear into render passes on the current
// targets and Present into a blit to the CAMetalLayer's drawable; draws are counted (stage 2 issues them).
#include "mtl_device.h"

#include <algorithm>
#include <cstring>

namespace bo1mtl
{
// ---------------------------------------------------------------------------------------------------------------------
// swap chain (the device's one implicit chain)
class SwapChain : public Unknown<IDirect3DSwapChain9>
{
  public:
    explicit SwapChain(Device *dev) : m_dev(dev) {}
    HRESULT STDMETHODCALLTYPE Present(const RECT *src, const RECT *dst, HWND wnd, const RGNDATA *dirty, DWORD flags) override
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
    : m_d3d(d3d), m_window((SDL_Window *)window), m_behavior(behavior), m_pp(pp)
{
    m_d3d->AddRef();
    m_swapChain = new SwapChain(this);
    m_rs.fill(0);
    // Direct3D 9 defaults the engine relies on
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
    m_rs[D3DRS_COLORWRITEENABLE] = 0xF;
    m_rs[D3DRS_COLORWRITEENABLE1] = 0xF;
    m_rs[D3DRS_COLORWRITEENABLE2] = 0xF;
    m_rs[D3DRS_COLORWRITEENABLE3] = 0xF;
    m_rs[D3DRS_STENCILMASK] = 0xFFFFFFFF;
    m_rs[D3DRS_STENCILWRITEMASK] = 0xFFFFFFFF;
    m_rs[D3DRS_STENCILFUNC] = D3DCMP_ALWAYS;
    m_rs[D3DRS_CCW_STENCILFUNC] = D3DCMP_ALWAYS;
    m_rs[D3DRS_STENCILFAIL] = m_rs[D3DRS_STENCILZFAIL] = m_rs[D3DRS_STENCILPASS] = D3DSTENCILOP_KEEP;
    m_rs[D3DRS_CCW_STENCILFAIL] = m_rs[D3DRS_CCW_STENCILZFAIL] = m_rs[D3DRS_CCW_STENCILPASS] = D3DSTENCILOP_KEEP;
    m_rs[D3DRS_FILLMODE] = D3DFILL_SOLID;
    m_rs[D3DRS_SHADEMODE] = D3DSHADE_GOURAUD;
    m_rs[D3DRS_MULTISAMPLEMASK] = 0xFFFFFFFF;
    m_rs[D3DRS_POINTSIZE] = 0x3F800000u; // 1.0f
    for (auto &st : m_ss)
    {
        st.fill(0);
        st[D3DSAMP_ADDRESSU] = st[D3DSAMP_ADDRESSV] = st[D3DSAMP_ADDRESSW] = D3DTADDRESS_WRAP;
        st[D3DSAMP_MAGFILTER] = st[D3DSAMP_MINFILTER] = D3DTEXF_POINT;
        st[D3DSAMP_MIPFILTER] = D3DTEXF_NONE;
        st[D3DSAMP_MAXANISOTROPY] = 1;
    }
    CreateBackBuffer();
    if (!AttachLayer(m_window))
        Log("presenting is not possible (no Metal layer)");
    Log("device created: %ux%u, %ux multisampling, window %p", m_pp.BackBufferWidth, m_pp.BackBufferHeight,
        SampleCount(m_pp.MultiSampleType), (void *)m_window);
}

Device::~Device()
{
    CommitCommands(true);
    DestroyDrawCaches();
    SetRenderTargetInternal(0, nullptr);
    if (m_depth)
        m_depth->Release();
    if (m_backBuffer)
        m_backBuffer->Release();
    if (m_autoDepth)
        m_autoDepth->Release();
    m_swapChain->Release();
    m_d3d->Release();
}

void Device::CreateBackBuffer()
{
    if (m_pp.BackBufferWidth == 0 || m_pp.BackBufferHeight == 0)
    {
        int w = 1280, h = 720;
        if (m_window)
            SDL_GetWindowSizeInPixels(m_window, &w, &h);
        m_pp.BackBufferWidth = (UINT)w;
        m_pp.BackBufferHeight = (UINT)h;
    }
    if (m_pp.BackBufferFormat == D3DFMT_UNKNOWN)
        m_pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    if (m_backBuffer)
        m_backBuffer->Release();
    m_backBuffer = new Surface(this, nullptr, m_pp.BackBufferFormat, D3DPOOL_DEFAULT, D3DUSAGE_RENDERTARGET,
                               m_pp.BackBufferWidth, m_pp.BackBufferHeight, m_pp.MultiSampleType, false);
    m_backBuffer->EnsureOwnTexture(true, false);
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
        m_autoDepth = new Surface(this, nullptr, m_pp.AutoDepthStencilFormat, D3DPOOL_DEFAULT, D3DUSAGE_DEPTHSTENCIL,
                                  m_pp.BackBufferWidth, m_pp.BackBufferHeight, m_pp.MultiSampleType, false);
        m_autoDepth->EnsureOwnTexture(false, true);
        SetDepthStencilSurface(m_autoDepth);
    }
    m_vp = { 0, 0, m_pp.BackBufferWidth, m_pp.BackBufferHeight, 0.0f, 1.0f };
    m_scissor = { 0, 0, (LONG)m_pp.BackBufferWidth, (LONG)m_pp.BackBufferHeight };
}

void Device::SetRenderTargetInternal(DWORD index, Surface *s)
{
    if (index >= 4)
        return;
    if (s)
        s->AddRef();
    if (m_rt[index])
        m_rt[index]->Release();
    m_rt[index] = s;
}

// ---- IUnknown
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
    *ppv = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE Device::AddRef()
{
    return ++m_refs;
}

ULONG STDMETHODCALLTYPE Device::Release()
{
    const ULONG r = --m_refs;
    if (r == 0)
        delete this;
    return r;
}

// ---- device basics
HRESULT STDMETHODCALLTYPE Device::TestCooperativeLevel()
{
    return D3D_OK;
}
UINT STDMETHODCALLTYPE Device::GetAvailableTextureMem()
{
    const uint64_t mb = g_device ? [g_device recommendedMaxWorkingSetSize] : 2048ull << 20;
    return (UINT)std::min<uint64_t>(mb, 0xFFF00000ull);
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
    p->hFocusWindow = (HWND)m_window;
    p->BehaviorFlags = m_behavior;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetCursorProperties(UINT, UINT, IDirect3DSurface9 *)
{
    return D3D_OK;
}
void STDMETHODCALLTYPE Device::SetCursorPosition(int, int, DWORD) {}
WINBOOL_ STDMETHODCALLTYPE Device::ShowCursor(WINBOOL_)
{
    return FALSE;
}
HRESULT STDMETHODCALLTYPE Device::CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS *, IDirect3DSwapChain9 **)
{
    return D3DERR_INVALIDCALL;
}
HRESULT STDMETHODCALLTYPE Device::GetSwapChain(UINT i, IDirect3DSwapChain9 **pp)
{
    if (!pp || i != 0)
        return D3DERR_INVALIDCALL;
    *pp = m_swapChain;
    m_swapChain->AddRef();
    return D3D_OK;
}
UINT STDMETHODCALLTYPE Device::GetNumberOfSwapChains()
{
    return 1;
}
HRESULT STDMETHODCALLTYPE Device::Reset(D3DPRESENT_PARAMETERS *pp)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    std::lock_guard<std::mutex> lk(g_frameMx);
    CommitCommands(true);
    m_pp = *pp;
    CreateBackBuffer();
    ResetDirty();
    if (pp->BackBufferWidth == 0)
        pp->BackBufferWidth = m_pp.BackBufferWidth;
    if (pp->BackBufferHeight == 0)
        pp->BackBufferHeight = m_pp.BackBufferHeight;
    Log("reset: %ux%u", m_pp.BackBufferWidth, m_pp.BackBufferHeight);
    return D3D_OK;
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
HRESULT STDMETHODCALLTYPE Device::SetDialogBoxMode(WINBOOL_)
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

// ---- resources
HRESULT STDMETHODCALLTYPE Device::CreateTexture(UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                                               IDirect3DTexture9 **pp, HANDLE *)
{
    if (!pp || !w || !h)
        return D3DERR_INVALIDCALL;
    if (!FormatSupported(fmt))
        return D3DERR_NOTAVAILABLE;
    if (usage & D3DUSAGE_AUTOGENMIPMAP)
        levels = 0;
    *pp = new Texture(this, w, h, levels, usage, fmt, pool);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateVolumeTexture(UINT w, UINT h, UINT d, UINT levels, DWORD usage, D3DFORMAT fmt,
                                                     D3DPOOL pool, IDirect3DVolumeTexture9 **pp, HANDLE *)
{
    if (!pp || !w || !h || !d)
        return D3DERR_INVALIDCALL;
    if (!FormatSupported(fmt))
        return D3DERR_NOTAVAILABLE;
    *pp = new VolumeTexture(this, w, h, d, levels, usage, fmt, pool);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateCubeTexture(UINT edge, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                                                   IDirect3DCubeTexture9 **pp, HANDLE *)
{
    if (!pp || !edge)
        return D3DERR_INVALIDCALL;
    if (!FormatSupported(fmt))
        return D3DERR_NOTAVAILABLE;
    *pp = new CubeTexture(this, edge, levels, usage, fmt, pool);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateVertexBuffer(UINT size, DWORD usage, DWORD fvf, D3DPOOL pool,
                                                    IDirect3DVertexBuffer9 **pp, HANDLE *)
{
    if (!pp || !size)
        return D3DERR_INVALIDCALL;
    *pp = new VertexBuffer(this, size, usage, fvf, pool);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateIndexBuffer(UINT size, DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                                                   IDirect3DIndexBuffer9 **pp, HANDLE *)
{
    if (!pp || !size)
        return D3DERR_INVALIDCALL;
    *pp = new IndexBuffer(this, size, usage, fmt, pool);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateRenderTarget(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE ms, DWORD,
                                                    WINBOOL_ lockable, IDirect3DSurface9 **pp, HANDLE *)
{
    if (!pp || !w || !h)
        return D3DERR_INVALIDCALL;
    if (!FormatSupported(fmt))
        return D3DERR_NOTAVAILABLE;
    Surface *s = new Surface(this, nullptr, fmt, D3DPOOL_DEFAULT, D3DUSAGE_RENDERTARGET, w, h, ms, lockable);
    s->EnsureOwnTexture(true, false);
    *pp = s;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateDepthStencilSurface(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE ms, DWORD,
                                                           WINBOOL_, IDirect3DSurface9 **pp, HANDLE *)
{
    if (!pp || !w || !h)
        return D3DERR_INVALIDCALL;
    if (!FormatSupported(fmt))
        return D3DERR_NOTAVAILABLE;
    Surface *s = new Surface(this, nullptr, fmt, D3DPOOL_DEFAULT, D3DUSAGE_DEPTHSTENCIL, w, h, ms, false);
    s->EnsureOwnTexture(false, true);
    *pp = s;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateOffscreenPlainSurface(UINT w, UINT h, D3DFORMAT fmt, D3DPOOL pool,
                                                             IDirect3DSurface9 **pp, HANDLE *)
{
    if (!pp || !w || !h)
        return D3DERR_INVALIDCALL;
    if (!FormatSupported(fmt))
        return D3DERR_NOTAVAILABLE;
    Surface *s = new Surface(this, nullptr, fmt, pool, 0, w, h, D3DMULTISAMPLE_NONE, true);
    if (pool == D3DPOOL_DEFAULT)
        s->EnsureOwnTexture(false, false);
    *pp = s;
    return D3D_OK;
}

// copies between surfaces (GPU blits where both live on the GPU; CPU copies otherwise)
void Device::CopySurface(Surface *src, const RECT *sr, Surface *dst, const POINT *dp)
{
    RECT r = sr ? *sr : RECT{ 0, 0, (LONG)src->m_w, (LONG)src->m_h };
    POINT p = dp ? *dp : POINT{ 0, 0 };
    const LONG w = std::min<LONG>(r.right - r.left, (LONG)dst->m_w - p.x);
    const LONG h = std::min<LONG>(r.bottom - r.top, (LONG)dst->m_h - p.y);
    if (w <= 0 || h <= 0)
        return;
    EndPass(false);
    FlushPendingClears();
    id<MTLTexture> rawSrc = src->Tex(), dt = dst->Tex();
    if (dt && dt.sampleCount > 1)
        return; // copies into multisampled surfaces: not supported
    // direct MSAA resolve when resolving a full multisampled surface into a matching single-sample target
    if (rawSrc && rawSrc.sampleCount > 1 && dt && !GetFormat(src->m_format).depth &&
        src->m_pool != D3DPOOL_SYSTEMMEM && dst->m_pool != D3DPOOL_SYSTEMMEM &&
        rawSrc.pixelFormat == dt.pixelFormat &&
        r.left == 0 && r.top == 0 && p.x == 0 && p.y == 0 &&
        w == (LONG)src->m_w && h == (LONG)src->m_h && dst->m_w == src->m_w && dst->m_h == src->m_h)
    {
        // Fast path 1: identical unmodified resolve already cached on src -> skip or blit 1x->1x
        if (src->m_lastResolveDstTex && src->m_lastResolveSrcGen == src->m_writeGen &&
            Surface::TexWriteGen(src->m_lastResolveDstTex) == src->m_lastResolveDstGen &&
            src->m_lastResolveDstTex.pixelFormat == dt.pixelFormat)
        {
            extern void RecordMsaaPredColor(DrawCaches *dc, id<MTLTexture> tex, UINT level, UINT slice);
            RecordMsaaPredColor(m_dc, dt, dst->m_level, dst->m_slice);
            if (src->m_lastResolveDstTex == dt && dst->m_slice == src->m_lastResolveDstSlice &&
                dst->m_level == src->m_lastResolveDstLevel)
                return;
            id<MTLBlitCommandEncoder> blit = [CurrentCommands() blitCommandEncoder];
            [blit copyFromTexture:src->m_lastResolveDstTex
                      sourceSlice:src->m_lastResolveDstSlice
                      sourceLevel:src->m_lastResolveDstLevel
                     sourceOrigin:MTLOriginMake(0, 0, 0)
                       sourceSize:MTLSizeMake(w, h, 1)
                        toTexture:dt
                 destinationSlice:dst->m_slice
                 destinationLevel:dst->m_level
                destinationOrigin:MTLOriginMake(0, 0, 0)];
            [blit endEncoding];
            dst->MarkWritten();
            return;
        }
        // Fast path 2: dense MSAA pass already resolved in tile memory into src->m_tileResolve -> blit 1x->1x
        if (src->m_tileResolve && src->m_tileResolveGen == src->m_writeGen && src->m_tileResolve.pixelFormat == dt.pixelFormat)
        {
            extern void RecordMsaaPredColor(DrawCaches *dc, id<MTLTexture> tex, UINT level, UINT slice);
            RecordMsaaPredColor(m_dc, dt, dst->m_level, dst->m_slice);
            id<MTLBlitCommandEncoder> blit = [CurrentCommands() blitCommandEncoder];
            [blit copyFromTexture:src->m_tileResolve
                      sourceSlice:0
                      sourceLevel:0
                     sourceOrigin:MTLOriginMake(0, 0, 0)
                       sourceSize:MTLSizeMake(w, h, 1)
                        toTexture:dt
                 destinationSlice:dst->m_slice
                 destinationLevel:dst->m_level
                destinationOrigin:MTLOriginMake(0, 0, 0)];
            [blit endEncoding];
            dst->MarkWritten();
            src->m_lastResolveDstTex = dt;
            src->m_lastResolveSrcGen = src->m_writeGen;
            src->m_lastResolveDstGen = Surface::TexWriteGen(dt);
            src->m_lastResolveDstLevel = dst->m_level;
            src->m_lastResolveDstSlice = dst->m_slice;
            return;
        }
        // Fast path 3: compute MSAA resolve directly into dst (reads 4x MSAA once, zero 4x re-store)
        if (dst->m_level == 0 && dst->m_slice == 0 && (dt.usage & MTLTextureUsageShaderWrite) &&
            ComputeResolve(rawSrc, dt))
        {
            extern void RecordMsaaPredColor(DrawCaches *dc, id<MTLTexture> tex, UINT level, UINT slice);
            RecordMsaaPredColor(m_dc, dt, 0, 0);
            dst->MarkWritten();
            src->m_lastResolveDstTex = dt;
            src->m_lastResolveSrcGen = src->m_writeGen;
            src->m_lastResolveDstGen = Surface::TexWriteGen(dt);
            src->m_lastResolveDstLevel = 0;
            src->m_lastResolveDstSlice = 0;
            return;
        }
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = rawSrc;
        rp.colorAttachments[0].level = src->m_level;
        rp.colorAttachments[0].slice = src->m_slice;
        rp.colorAttachments[0].loadAction = MTLLoadActionLoad;
        rp.colorAttachments[0].storeAction = MTLStoreActionStoreAndMultisampleResolve;
        rp.colorAttachments[0].resolveTexture = dt;
        rp.colorAttachments[0].resolveLevel = dst->m_level;
        rp.colorAttachments[0].resolveSlice = dst->m_slice;
        [[CurrentCommands() renderCommandEncoderWithDescriptor:rp] endEncoding];
        dst->MarkWritten();
        src->m_lastResolveDstTex = dt;
        src->m_lastResolveSrcGen = src->m_writeGen;
        src->m_lastResolveDstGen = Surface::TexWriteGen(dt);
        src->m_lastResolveDstLevel = dst->m_level;
        src->m_lastResolveDstSlice = dst->m_slice;
        return;
    }
    id<MTLTexture> st = src->Resolved();
    const bool srcResolved = st && st != rawSrc;
    if (st && dt && src->m_pool != D3DPOOL_SYSTEMMEM && dst->m_pool != D3DPOOL_SYSTEMMEM && st.pixelFormat == dt.pixelFormat)
    {
        id<MTLBlitCommandEncoder> blit = [CurrentCommands() blitCommandEncoder];
        [blit copyFromTexture:st
                  sourceSlice:srcResolved ? 0 : src->m_slice
                  sourceLevel:srcResolved ? 0 : src->m_level
                 sourceOrigin:MTLOriginMake(r.left, r.top, 0)
                   sourceSize:MTLSizeMake(w, h, 1)
                    toTexture:dt
             destinationSlice:dst->m_slice
             destinationLevel:dst->m_level
            destinationOrigin:MTLOriginMake(p.x, p.y, 0)];
        [blit endEncoding];
        dst->MarkWritten();
        return;
    }
    // CPU side (system memory surfaces): copy rows, then upload if the destination lives on the GPU
    if (src->m_pool != D3DPOOL_SYSTEMMEM && st)
        src->ReadBack();
    const FormatInfo &fi = GetFormat(src->m_format);
    const uint32_t bpb = fi.bytesPerBlock, bd = fi.blockDim;
    uint8_t *s = src->Cpu(), *d = dst->Cpu();
    for (LONG y = 0; y < h; y += (LONG)bd)
        memcpy(d + (size_t)((p.y + y) / bd) * dst->Pitch() + (size_t)(p.x / bd) * bpb,
               s + (size_t)((r.top + y) / bd) * src->Pitch() + (size_t)(r.left / bd) * bpb, (size_t)((w + bd - 1) / bd) * bpb);
    if (dt && dst->m_pool != D3DPOOL_SYSTEMMEM)
    {
        dst->MarkWritten();
        UploadLevel(this, dt, dst->m_format, dst->m_level, dst->m_slice, dst->m_w, dst->m_h, 1, d, dst->Pitch(), 0, nullptr);
    }
}

HRESULT STDMETHODCALLTYPE Device::UpdateSurface(IDirect3DSurface9 *src, const RECT *sr, IDirect3DSurface9 *dst, const POINT *dp)
{
    if (!src || !dst)
        return D3DERR_INVALIDCALL;
    EndPass();
    CopySurface((Surface *)src, sr, (Surface *)dst, dp);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::UpdateTexture(IDirect3DBaseTexture9 *src, IDirect3DBaseTexture9 *dst)
{
    if (!src || !dst)
        return D3DERR_INVALIDCALL;
    EndPass();
    if (src->GetType() == D3DRTYPE_TEXTURE && dst->GetType() == D3DRTYPE_TEXTURE)
    {
        Texture *s = (Texture *)(IDirect3DTexture9 *)src, *d = (Texture *)(IDirect3DTexture9 *)dst;
        const UINT n = std::min(s->m_levels, d->m_levels);
        for (UINT l = 0; l < n; ++l)
            CopySurface(s->m_surfaces[l], nullptr, d->m_surfaces[l], nullptr);
    }
    else if (src->GetType() == D3DRTYPE_CUBETEXTURE && dst->GetType() == D3DRTYPE_CUBETEXTURE)
    {
        CubeTexture *s = (CubeTexture *)(IDirect3DCubeTexture9 *)src, *d = (CubeTexture *)(IDirect3DCubeTexture9 *)dst;
        const UINT n = std::min(s->m_levels, d->m_levels);
        for (UINT f = 0; f < 6; ++f)
            for (UINT l = 0; l < n; ++l)
                CopySurface(s->Face((D3DCUBEMAP_FACES)f, l), nullptr, d->Face((D3DCUBEMAP_FACES)f, l), nullptr);
    }
    else if (src->GetType() == D3DRTYPE_VOLUMETEXTURE && dst->GetType() == D3DRTYPE_VOLUMETEXTURE)
    {
        VolumeTexture *s = (VolumeTexture *)(IDirect3DVolumeTexture9 *)src, *d = (VolumeTexture *)(IDirect3DVolumeTexture9 *)dst;
        const UINT n = std::min(s->m_levels, d->m_levels);
        for (UINT l = 0; l < n; ++l)
        {
            Volume *sv = s->m_volumes[l], *dv = d->m_volumes[l];
            if (sv->m_cpu.empty())
                continue;
            dv->m_cpu = sv->m_cpu;
            dv->UnlockBox();
        }
    }
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetRenderTargetData(IDirect3DSurface9 *rt, IDirect3DSurface9 *dst)
{
    if (!rt || !dst)
        return D3DERR_INVALIDCALL;
    EndPass();
    Surface *s = (Surface *)rt, *d = (Surface *)dst;
    s->ReadBack();
    const size_t bytes = std::min<size_t>((size_t)s->Pitch() * RowCount(s->m_format, s->m_h),
                                          (size_t)d->Pitch() * RowCount(d->m_format, d->m_h));
    memcpy(d->Cpu(), s->Cpu(), bytes);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetFrontBufferData(UINT, IDirect3DSurface9 *dst)
{
    return GetRenderTargetData(m_backBuffer, dst);
}
HRESULT STDMETHODCALLTYPE Device::StretchRect(IDirect3DSurface9 *src, const RECT *sr, IDirect3DSurface9 *dst,
                                             const RECT *dr, D3DTEXTUREFILTERTYPE filter)
{
    if (!src || !dst)
        return D3DERR_INVALIDCALL;
    EndPass();
    Surface *s = (Surface *)src, *d = (Surface *)dst;
    const RECT r1 = sr ? *sr : RECT{ 0, 0, (LONG)s->m_w, (LONG)s->m_h };
    const RECT r2 = dr ? *dr : RECT{ 0, 0, (LONG)d->m_w, (LONG)d->m_h };
    if (r1.right - r1.left == r2.right - r2.left && r1.bottom - r1.top == r2.bottom - r2.top)
    {
        const POINT p = { r2.left, r2.top };
        CopySurface(s, &r1, d, &p);
        return D3D_OK;
    }
    BlitScaled(s, r1, d, r2, filter != D3DTEXF_POINT);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::ColorFill(IDirect3DSurface9 *s, const RECT *r, D3DCOLOR color)
{
    if (!s)
        return D3DERR_INVALIDCALL;
    EndPass();
    ClearSurface((Surface *)s, r, color);
    return D3D_OK;
}

// ---- targets and scenes
HRESULT STDMETHODCALLTYPE Device::SetRenderTarget(DWORD index, IDirect3DSurface9 *s)
{
    if (index >= 4 || (index == 0 && !s))
        return D3DERR_INVALIDCALL;
    if (m_rt[index] != (Surface *)s)
    {
        EndPass(false);
        Surface *ns = (Surface *)s;
        if (m_pend.color[index] && m_pend.colorSurf[index] != ns && ns && ns->Tex())
            FlushPendingColorClear(index);
        SetRenderTargetInternal(index, ns);
        m_dirtyPipe = true;
    }
    if (index == 0 && s)
    {
        Surface *rt = (Surface *)s;
        m_vp = { 0, 0, rt->m_w, rt->m_h, 0.0f, 1.0f };
        m_scissor = { 0, 0, (LONG)rt->m_w, (LONG)rt->m_h };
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
    (*pp)->AddRef();
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetDepthStencilSurface(IDirect3DSurface9 *s)
{
    if (m_depth == (Surface *)s)
        return D3D_OK;
    EndPass(false);
    if ((m_pend.depth || m_pend.stencil) && m_pend.depthSurf != (Surface *)s)
        FlushPendingDepthClear();
    if (s)
        s->AddRef();
    if (m_depth)
        m_depth->Release();
    m_depth = (Surface *)s;
    m_dirtyPipe = m_dirtyDss = true;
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
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::EndScene()
{
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::Clear(DWORD count, const D3DRECT *rects, DWORD flags, D3DCOLOR color, float z, DWORD stencil)
{
    ClearTargets(count, rects, flags, color, z, stencil);
    return D3D_OK;
}

// ---- fixed function (the engine only sets a few of these)
HRESULT STDMETHODCALLTYPE Device::SetTransform(D3DTRANSFORMSTATETYPE, const D3DMATRIX *)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetTransform(D3DTRANSFORMSTATETYPE, D3DMATRIX *m)
{
    if (m)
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
HRESULT STDMETHODCALLTYPE Device::GetMaterial(D3DMATERIAL9 *m)
{
    if (m)
        memset(m, 0, sizeof(*m));
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetLight(DWORD, const D3DLIGHT9 *)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetLight(DWORD, D3DLIGHT9 *l)
{
    if (l)
        memset(l, 0, sizeof(*l));
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::LightEnable(DWORD, WINBOOL_)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetLightEnable(DWORD, WINBOOL_ *e)
{
    if (e)
        *e = FALSE;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetClipPlane(DWORD i, const float *p)
{
    if (i < 6 && p)
        memcpy(m_clipPlanes[i], p, sizeof(float) * 4);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetClipPlane(DWORD i, float *p)
{
    if (i < 6 && p)
        memcpy(p, m_clipPlanes[i], sizeof(float) * 4);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetRenderState(D3DRENDERSTATETYPE s, DWORD v)
{
    if ((UINT)s < m_rs.size() && m_rs[s] != v)
    {
        m_rs[s] = v;
        switch (s)
        {
        case D3DRS_ZENABLE:
        case D3DRS_ZWRITEENABLE:
        case D3DRS_ZFUNC:
        case D3DRS_STENCILENABLE:
        case D3DRS_TWOSIDEDSTENCILMODE:
        case D3DRS_STENCILFUNC:
        case D3DRS_STENCILFAIL:
        case D3DRS_STENCILZFAIL:
        case D3DRS_STENCILPASS:
        case D3DRS_STENCILMASK:
        case D3DRS_STENCILWRITEMASK:
        case D3DRS_CCW_STENCILFUNC:
        case D3DRS_CCW_STENCILFAIL:
        case D3DRS_CCW_STENCILZFAIL:
        case D3DRS_CCW_STENCILPASS:
            m_dirtyDss = true;
            break;
        case D3DRS_SRGBWRITEENABLE:
        case D3DRS_ALPHATESTENABLE:
        case D3DRS_ALPHAFUNC:
            m_dirtyPf = true;
            m_dirtyPipe = true;
            break;
        case D3DRS_ALPHABLENDENABLE:
        case D3DRS_SRCBLEND:
        case D3DRS_DESTBLEND:
        case D3DRS_BLENDOP:
        case D3DRS_SEPARATEALPHABLENDENABLE:
        case D3DRS_SRCBLENDALPHA:
        case D3DRS_DESTBLENDALPHA:
        case D3DRS_BLENDOPALPHA:
        case D3DRS_COLORWRITEENABLE:
        case D3DRS_COLORWRITEENABLE1:
        case D3DRS_COLORWRITEENABLE2:
        case D3DRS_COLORWRITEENABLE3:
        case D3DRS_ADAPTIVETESS_Y:
            m_dirtyPipe = true;
            break;
        default:
            break;
        }
    }
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetRenderState(D3DRENDERSTATETYPE s, DWORD *v)
{
    if (!v)
        return D3DERR_INVALIDCALL;
    *v = (UINT)s < m_rs.size() ? m_rs[s] : 0;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateStateBlock(D3DSTATEBLOCKTYPE, IDirect3DStateBlock9 **pp)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = new StateBlock(this);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::BeginStateBlock()
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::EndStateBlock(IDirect3DStateBlock9 **pp)
{
    return CreateStateBlock(D3DSBT_ALL, pp);
}
HRESULT STDMETHODCALLTYPE Device::SetClipStatus(const D3DCLIPSTATUS9 *)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetClipStatus(D3DCLIPSTATUS9 *c)
{
    if (c)
        memset(c, 0, sizeof(*c));
    return D3D_OK;
}

// ---- textures and samplers (stage 0-15 pixel, D3DVERTEXTEXTURESAMPLER0.. vertex)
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
    const int i = SamplerSlot(stage);
    if (!pp || i < 0)
        return D3DERR_INVALIDCALL;
    *pp = m_tex[i];
    if (*pp)
        (*pp)->AddRef();
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetTexture(DWORD stage, IDirect3DBaseTexture9 *t)
{
    const int i = SamplerSlot(stage);
    if (i < 0)
        return D3DERR_INVALIDCALL;
    if (m_tex[i] == t)
        return D3D_OK;
    if (t)
        t->AddRef();
    if (m_tex[i])
        m_tex[i]->Release();
    m_tex[i] = t;
    if (i < 16)
        m_dirtyTexMask |= 1u << i;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetTextureStageState(DWORD, D3DTEXTURESTAGESTATETYPE, DWORD *v)
{
    if (v)
        *v = 0;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetTextureStageState(DWORD, D3DTEXTURESTAGESTATETYPE, DWORD)
{
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetSamplerState(DWORD stage, D3DSAMPLERSTATETYPE t, DWORD *v)
{
    const int i = SamplerSlot(stage);
    if (!v || i < 0 || (UINT)t >= m_ss[0].size())
        return D3DERR_INVALIDCALL;
    *v = m_ss[i][t];
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetSamplerState(DWORD stage, D3DSAMPLERSTATETYPE t, DWORD v)
{
    const int i = SamplerSlot(stage);
    if (i < 0 || (UINT)t >= m_ss[0].size())
        return D3DERR_INVALIDCALL;
    if (m_ss[i][t] == v)
        return D3D_OK;
    m_ss[i][t] = v;
    if (t == D3DSAMP_SRGBTEXTURE && i < 16)
        m_dirtyTexMask |= 1u << i;
    else
        m_dirtySamplers |= 1u << i;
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
    return D3DERR_INVALIDCALL;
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
HRESULT STDMETHODCALLTYPE Device::SetSoftwareVertexProcessing(WINBOOL_)
{
    return D3D_OK;
}
WINBOOL_ STDMETHODCALLTYPE Device::GetSoftwareVertexProcessing()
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

// ---- draws
HRESULT STDMETHODCALLTYPE Device::DrawPrimitive(D3DPRIMITIVETYPE type, UINT start, UINT count)
{
    return Draw(type, start, count, false, 0, 0, 0, nullptr, 0, nullptr, D3DFMT_UNKNOWN);
}
HRESULT STDMETHODCALLTYPE Device::DrawIndexedPrimitive(D3DPRIMITIVETYPE type, INT baseVertex, UINT minIndex, UINT numVerts,
                                                      UINT startIndex, UINT count)
{
    (void)minIndex;
    (void)numVerts;
    return Draw(type, 0, count, true, baseVertex, startIndex, 0, nullptr, 0, nullptr, D3DFMT_UNKNOWN);
}
HRESULT STDMETHODCALLTYPE Device::DrawPrimitiveUP(D3DPRIMITIVETYPE type, UINT count, const void *data, UINT stride)
{
    return Draw(type, 0, count, false, 0, 0, stride, data, 0, nullptr, D3DFMT_UNKNOWN);
}
HRESULT STDMETHODCALLTYPE Device::DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE type, UINT minIndex, UINT numVerts, UINT count,
                                                        const void *indices, D3DFORMAT ifmt, const void *verts, UINT stride)
{
    return Draw(type, 0, count, true, 0, 0, stride, verts, minIndex + numVerts, indices, ifmt);
}
HRESULT STDMETHODCALLTYPE Device::ProcessVertices(UINT, UINT, UINT, IDirect3DVertexBuffer9 *, IDirect3DVertexDeclaration9 *, DWORD)
{
    return D3DERR_INVALIDCALL;
}

// ---- vertex input and shaders
HRESULT STDMETHODCALLTYPE Device::CreateVertexDeclaration(const D3DVERTEXELEMENT9 *e, IDirect3DVertexDeclaration9 **pp)
{
    if (!e || !pp)
        return D3DERR_INVALIDCALL;
    *pp = new VertexDecl(this, e);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetVertexDeclaration(IDirect3DVertexDeclaration9 *d)
{
    if (m_decl != d)
    {
        if (d)
            d->AddRef();
        if (m_decl)
            m_decl->Release();
        m_decl = d;
        m_dirtyLayout = m_dirtyPipe = true;
    }
    if (m_fvf != 0)
    {
        m_fvf = 0;
        m_dirtyLayout = m_dirtyPipe = true;
    }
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
    if (m_fvf != fvf)
    {
        m_fvf = fvf;
        m_dirtyLayout = m_dirtyPipe = true;
    }
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetFVF(DWORD *fvf)
{
    if (fvf)
        *fvf = m_fvf;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::CreateVertexShader(const DWORD *fn, IDirect3DVertexShader9 **pp)
{
    if (!fn || !pp)
        return D3DERR_INVALIDCALL;
    *pp = new VertexShader(this, fn);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetVertexShader(IDirect3DVertexShader9 *s)
{
    if (m_vs == s)
        return D3D_OK;
    if (s)
        s->AddRef();
    if (m_vs)
        m_vs->Release();
    m_vs = s;
    m_dirtyLayout = m_dirtyPf = m_dirtyPipe = true;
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
template <class T, size_t N> static HRESULT SetConsts(T (&dst)[N][4], UINT start, const T *src, UINT count)
{
    if (!src || start + count > N)
        return D3DERR_INVALIDCALL;
    memcpy(dst[start], src, sizeof(T) * 4 * count);
    return D3D_OK;
}
template <class T, size_t N> static HRESULT GetConsts(const T (&src)[N][4], UINT start, T *dst, UINT count)
{
    if (!dst || start + count > N)
        return D3DERR_INVALIDCALL;
    memcpy(dst, src[start], sizeof(T) * 4 * count);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetVertexShaderConstantF(UINT start, const float *c, UINT n)
{
    ++m_vsFGen;
    return SetConsts(m_vsF, start, c, n);
}
HRESULT STDMETHODCALLTYPE Device::GetVertexShaderConstantF(UINT start, float *c, UINT n)
{
    return GetConsts(m_vsF, start, c, n);
}
HRESULT STDMETHODCALLTYPE Device::SetVertexShaderConstantI(UINT start, const int *c, UINT n)
{
    ++m_vsIBGen;
    return SetConsts(m_vsI, start, c, n);
}
HRESULT STDMETHODCALLTYPE Device::GetVertexShaderConstantI(UINT start, int *c, UINT n)
{
    return GetConsts(m_vsI, start, c, n);
}
HRESULT STDMETHODCALLTYPE Device::SetVertexShaderConstantB(UINT start, const WINBOOL_ *c, UINT n)
{
    ++m_vsIBGen;
    if (!c || start + n > 16)
        return D3DERR_INVALIDCALL;
    memcpy(m_vsB + start, c, sizeof(WINBOOL_) * n);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetVertexShaderConstantB(UINT start, WINBOOL_ *c, UINT n)
{
    if (!c || start + n > 16)
        return D3DERR_INVALIDCALL;
    memcpy(c, m_vsB + start, sizeof(WINBOOL_) * n);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetStreamSource(UINT i, IDirect3DVertexBuffer9 *vb, UINT offset, UINT stride)
{
    if (i >= 16)
        return D3DERR_INVALIDCALL;
    if ((m_streams[i].vb != nullptr) != (vb != nullptr) || m_streams[i].stride != stride)
        m_dirtyLayout = m_dirtyPipe = true;
    if (m_streams[i].vb != vb)
    {
        if (vb)
            vb->AddRef();
        if (m_streams[i].vb)
            m_streams[i].vb->Release();
    }
    m_streams[i] = { vb, offset, stride, m_streams[i].freq };
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetStreamSource(UINT i, IDirect3DVertexBuffer9 **pp, UINT *offset, UINT *stride)
{
    if (i >= 16 || !pp)
        return D3DERR_INVALIDCALL;
    *pp = m_streams[i].vb;
    if (*pp)
        (*pp)->AddRef();
    if (offset)
        *offset = m_streams[i].offset;
    if (stride)
        *stride = m_streams[i].stride;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetStreamSourceFreq(UINT i, UINT freq)
{
    if (i >= 16)
        return D3DERR_INVALIDCALL;
    if (m_streams[i].freq != freq)
    {
        m_streams[i].freq = freq;
        m_dirtyLayout = m_dirtyPipe = true;
    }
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetStreamSourceFreq(UINT i, UINT *freq)
{
    if (i >= 16 || !freq)
        return D3DERR_INVALIDCALL;
    *freq = m_streams[i].freq;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetIndices(IDirect3DIndexBuffer9 *ib)
{
    if (m_ib == ib)
        return D3D_OK;
    if (ib)
        ib->AddRef();
    if (m_ib)
        m_ib->Release();
    m_ib = ib;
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
HRESULT STDMETHODCALLTYPE Device::CreatePixelShader(const DWORD *fn, IDirect3DPixelShader9 **pp)
{
    if (!fn || !pp)
        return D3DERR_INVALIDCALL;
    *pp = new PixelShader(this, fn);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::SetPixelShader(IDirect3DPixelShader9 *s)
{
    if (m_ps == s)
        return D3D_OK;
    if (s)
        s->AddRef();
    if (m_ps)
        m_ps->Release();
    m_ps = s;
    m_dirtyPf = m_dirtyPipe = true;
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
HRESULT STDMETHODCALLTYPE Device::SetPixelShaderConstantF(UINT start, const float *c, UINT n)
{
    ++m_psFGen;
    return SetConsts(m_psF, start, c, n);
}
HRESULT STDMETHODCALLTYPE Device::GetPixelShaderConstantF(UINT start, float *c, UINT n)
{
    return GetConsts(m_psF, start, c, n);
}
HRESULT STDMETHODCALLTYPE Device::SetPixelShaderConstantI(UINT start, const int *c, UINT n)
{
    ++m_psIBGen;
    return SetConsts(m_psI, start, c, n);
}
HRESULT STDMETHODCALLTYPE Device::GetPixelShaderConstantI(UINT start, int *c, UINT n)
{
    return GetConsts(m_psI, start, c, n);
}
HRESULT STDMETHODCALLTYPE Device::SetPixelShaderConstantB(UINT start, const WINBOOL_ *c, UINT n)
{
    ++m_psIBGen;
    if (!c || start + n > 16)
        return D3DERR_INVALIDCALL;
    memcpy(m_psB + start, c, sizeof(WINBOOL_) * n);
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Device::GetPixelShaderConstantB(UINT start, WINBOOL_ *c, UINT n)
{
    if (!c || start + n > 16)
        return D3DERR_INVALIDCALL;
    memcpy(c, m_psB + start, sizeof(WINBOOL_) * n);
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
HRESULT STDMETHODCALLTYPE Device::CreateQuery(D3DQUERYTYPE type, IDirect3DQuery9 **pp)
{
    switch (type)
    {
    case D3DQUERYTYPE_EVENT:
    case D3DQUERYTYPE_OCCLUSION:
    case D3DQUERYTYPE_TIMESTAMP:
    case D3DQUERYTYPE_TIMESTAMPDISJOINT:
    case D3DQUERYTYPE_TIMESTAMPFREQ:
        break;
    default:
        return D3DERR_NOTAVAILABLE;
    }
    if (!pp)
        return D3D_OK; // "is this query type supported?"
    *pp = new Query(this, type, &m_frameCounter);
    return D3D_OK;
}
} // namespace bo1mtl
