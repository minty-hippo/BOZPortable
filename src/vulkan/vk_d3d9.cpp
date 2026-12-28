// BOZportable native Vulkan renderer: IDirect3D9 (the adapter questions go to Windows' own Direct3D 9, which knows the
// displays and modes; the device is ours), and the functions the engine calls.
#include "vk_device.h"
#include "vk_d3d9.h"
#include "vk_sgsr2.h"

#include <cstdio>
#include <cstring>

// no Direct3D 9 underneath to ask about the display (Android; Linux arm64, the Steam Frame, without DXVK): SDL's modes
#if defined(__ANDROID__) || (defined(__linux__) && defined(__aarch64__))
#define BO1Z_SDL_MODES 1
#endif
// Adreno (Android's driver, the Frame's Turnip)
#if defined(__ANDROID__) || (defined(__linux__) && defined(__aarch64__))
#define BO1Z_ADRENO 1
#endif

#ifdef BO1Z_SDL_MODES
#include <SDL3/SDL_video.h>
#include <utility>
#include <vector>
#endif

namespace bo1vk
{
#ifdef BO1Z_SDL_MODES
// Android has no Direct3D 9 of its own (Windows' or DXVK's) to ask about the display: the modes come from SDL. The
// panel's mode, landscape (the activity only runs landscape), then the usual smaller ones down to the engine's 800x600
static const std::vector<D3DDISPLAYMODE> &AndroidModes()
{
    static std::vector<D3DDISPLAYMODE> modes;
    if (!modes.empty())
        return modes;
    int w = 1280, h = 720;
    UINT hz = 60;
    if (const SDL_DisplayMode *dm = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay()))
    {
        w = dm->w;
        h = dm->h;
        if (dm->refresh_rate > 1.0f)
            hz = (UINT)(dm->refresh_rate + 0.5f);
    }
    if (h > w)
        std::swap(w, h);
    auto add = [&](int mw, int mh) {
        if (mw < 800 || mh < 600 || mw > w || mh > h)
            return;
        for (const D3DDISPLAYMODE &m : modes)
            if ((int)m.Width == mw && (int)m.Height == mh)
                return;
        modes.push_back({ (UINT)mw, (UINT)mh, hz, D3DFMT_X8R8G8B8 });
    };
#if defined(BO1Z_HAS_OPENXR)
    // VR: square sizes for the headset's eyes (r_mode 1440x1440 ...), whatever the desktop's size
    for (int e : { 1152, 1280, 1344, 1440, 1536, 1728, 1920, 2048 })
        modes.push_back({ (UINT)e, (UINT)e, hz, D3DFMT_X8R8G8B8 });
#endif
    add(w, h);
    static const int common[][2] = { { 2560, 1440 }, { 1920, 1200 }, { 1920, 1080 }, { 1680, 1050 }, { 1600, 900 },
                                     { 1440, 900 },  { 1366, 768 },  { 1280, 800 },  { 1280, 720 },  { 1024, 768 },
                                     { 800, 600 } };
    for (const auto &c : common)
        add(c[0], c[1]);
    if (modes.empty()) // a panel under 800x600: the engine's minimum, scaled down to the screen when presented
        modes.push_back({ 800, 600, hz, D3DFMT_X8R8G8B8 });
    return modes;
}
#endif

class D3D9 final : public Unknown<IDirect3D9>
{
  public:
    explicit D3D9(IDirect3D9 *real) : m_real(real) {}
    ~D3D9()
    {
        if (m_real)
            m_real->Release();
    }
    HRESULT STDMETHODCALLTYPE RegisterSoftwareDevice(void *) override { return D3DERR_INVALIDCALL; }
    UINT STDMETHODCALLTYPE GetAdapterCount() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetAdapterIdentifier(UINT adapter, DWORD flags, D3DADAPTER_IDENTIFIER9 *id) override
    {
        if (adapter != 0 || !id)
            return D3DERR_INVALIDCALL;
        if (!m_real || m_real->GetAdapterIdentifier(0, flags, id) < 0)
            memset(id, 0, sizeof(*id));
        snprintf(id->Driver, sizeof(id->Driver), "BOZportable Vulkan");
        snprintf(id->Description, sizeof(id->Description), "%s (Vulkan)", g_vk.deviceName);
        id->VendorId = g_vk.props.vendorID;
        id->DeviceId = g_vk.props.deviceID;
        return D3D_OK;
    }
    UINT STDMETHODCALLTYPE GetAdapterModeCount(UINT adapter, D3DFORMAT f) override
    {
#ifdef BO1Z_SDL_MODES
        if (!m_real)
            return adapter == 0 ? (UINT)AndroidModes().size() : 0;
#endif
        return m_real ? m_real->GetAdapterModeCount(adapter, f) : 0;
    }
    HRESULT STDMETHODCALLTYPE EnumAdapterModes(UINT adapter, D3DFORMAT f, UINT mode, D3DDISPLAYMODE *m) override
    {
#ifdef BO1Z_SDL_MODES
        if (!m_real)
        {
            if (adapter != 0 || !m || mode >= AndroidModes().size())
                return D3DERR_INVALIDCALL;
            *m = AndroidModes()[mode];
            return D3D_OK;
        }
#endif
        return m_real ? m_real->EnumAdapterModes(adapter, f, mode, m) : D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE GetAdapterDisplayMode(UINT adapter, D3DDISPLAYMODE *m) override
    {
#ifdef BO1Z_SDL_MODES
        if (!m_real)
        {
            if (adapter != 0 || !m)
                return D3DERR_INVALIDCALL;
            *m = AndroidModes()[0]; // the panel's own
            return D3D_OK;
        }
#endif
        return m_real ? m_real->GetAdapterDisplayMode(adapter, m) : D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE CheckDeviceType(UINT adapter, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, BOOL) override
    {
        return adapter == 0 ? D3D_OK : D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE CheckDeviceFormat(UINT adapter, D3DDEVTYPE, D3DFORMAT, DWORD usage, D3DRESOURCETYPE type,
                                                D3DFORMAT fmt) override
    {
        if (adapter != 0)
            return D3DERR_INVALIDCALL;
        if (fmt == (D3DFORMAT)MAKEFOURCC('R', 'E', 'S', 'Z'))
            return (type == D3DRTYPE_SURFACE && (usage & D3DUSAGE_RENDERTARGET)) ? D3D_OK : D3DERR_NOTAVAILABLE; // the depth resolve trick
        if (fmt == (D3DFORMAT)MAKEFOURCC('N', 'U', 'L', 'L'))
            return (type == D3DRTYPE_SURFACE && (usage & D3DUSAGE_RENDERTARGET)) ? D3D_OK : D3DERR_NOTAVAILABLE;
        if (!FormatSupported(fmt))
            return D3DERR_NOTAVAILABLE; // RESZ, ATOC-style FOURCC queries, ... are not offered
        const FormatInfo &fi = GetFormat(fmt);
        if ((usage & D3DUSAGE_RENDERTARGET) && (fi.depth || fi.blockDim > 1))
            return D3DERR_NOTAVAILABLE;
        if ((usage & D3DUSAGE_DEPTHSTENCIL) && !fi.depth)
            return D3DERR_NOTAVAILABLE;
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(g_vk.phys, fi.vk, &fp);
        VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        if (usage & D3DUSAGE_RENDERTARGET)
            need |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
        if (usage & D3DUSAGE_DEPTHSTENCIL)
            need = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
        if ((usage & D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING) || (usage & D3DUSAGE_QUERY_FILTER))
            need |= (usage & D3DUSAGE_QUERY_FILTER) ? VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT : 0;
        return (fp.optimalTilingFeatures & need) == need ? D3D_OK : D3DERR_NOTAVAILABLE;
    }
    HRESULT STDMETHODCALLTYPE CheckDeviceMultiSampleType(UINT adapter, D3DDEVTYPE, D3DFORMAT, BOOL, D3DMULTISAMPLE_TYPE ms,
                                                         DWORD *quality) override
    {
        if (adapter != 0)
            return D3DERR_INVALIDCALL;
        if (quality)
            *quality = 1;
        if (ms <= D3DMULTISAMPLE_NONMASKABLE)
            return D3D_OK;
#ifdef BO1Z_ADRENO
        // not yet: with a multisampled depth buffer, depth of field read no depth on Adreno (aiming down sights blurred
        // the whole screen). The game falls back to no anti-aliasing
        return D3DERR_NOTAVAILABLE;
#endif
        const VkSampleCountFlags ok = g_vk.props.limits.framebufferColorSampleCounts & g_vk.props.limits.framebufferDepthSampleCounts;
        return (ms == 2 || ms == 4 || ms == 8 || ms == 16) && (ok & (VkSampleCountFlags)ms) ? D3D_OK : D3DERR_NOTAVAILABLE;
    }
    HRESULT STDMETHODCALLTYPE CheckDepthStencilMatch(UINT adapter, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, D3DFORMAT ds) override
    {
        return adapter == 0 && GetFormat(ds).depth ? D3D_OK : D3DERR_NOTAVAILABLE;
    }
    HRESULT STDMETHODCALLTYPE CheckDeviceFormatConversion(UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetDeviceCaps(UINT adapter, D3DDEVTYPE type, D3DCAPS9 *c) override
    {
        if (adapter != 0 || !c)
            return D3DERR_INVALIDCALL;
        // as the Metal renderer reports them (src/metal/mtl_render.mm): a full Direct3D 9 / shader model 3 device
        memset(c, 0, sizeof(*c));
        c->DeviceType = type;
        c->Caps = c->Caps2 = c->Caps3 = c->PresentationIntervals = c->CursorCaps = c->DevCaps = ~0u;
        c->PrimitiveMiscCaps = c->RasterCaps = c->ZCmpCaps = c->SrcBlendCaps = c->DestBlendCaps = c->AlphaCmpCaps = ~0u;
        c->ShadeCaps = c->TextureFilterCaps = c->CubeTextureFilterCaps = c->VolumeTextureFilterCaps = ~0u;
        c->TextureAddressCaps = c->VolumeTextureAddressCaps = c->LineCaps = c->StencilCaps = ~0u;
        c->TextureOpCaps = c->VertexProcessingCaps = c->DevCaps2 = c->DeclTypes = ~0u;
        c->StretchRectFilterCaps = c->VertexTextureFilterCaps = ~0u;
        c->TextureCaps = D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_ALPHA | D3DPTEXTURECAPS_PROJECTED |
                         D3DPTEXTURECAPS_CUBEMAP | D3DPTEXTURECAPS_VOLUMEMAP | D3DPTEXTURECAPS_MIPMAP |
                         D3DPTEXTURECAPS_MIPVOLUMEMAP | D3DPTEXTURECAPS_MIPCUBEMAP | D3DPTEXTURECAPS_NONPOW2CONDITIONAL;
        c->FVFCaps = 8;
        c->MaxTextureWidth = c->MaxTextureHeight = 16384;
        c->MaxVolumeExtent = 2048;
        c->MaxTextureRepeat = 8192;
        c->MaxTextureAspectRatio = 16384;
        c->MaxAnisotropy = 16;
        c->MaxVertexW = 1e10f;
        c->GuardBandLeft = c->GuardBandTop = -32768.0f;
        c->GuardBandRight = c->GuardBandBottom = 32768.0f;
        c->MaxTextureBlendStages = 8;
        c->MaxSimultaneousTextures = 8;
        c->MaxActiveLights = 8;
        c->MaxUserClipPlanes = 6;
        c->MaxVertexBlendMatrices = 4;
        c->MaxPointSize = 256.0f;
        c->MaxPrimitiveCount = 0x7FFFFF;
        c->MaxVertexIndex = 0x7FFFFF;
        c->MaxStreams = 16;
        c->MaxStreamStride = 508;
        c->VertexShaderVersion = D3DVS_VERSION(3, 0);
        c->MaxVertexShaderConst = 256;
        c->PixelShaderVersion = D3DPS_VERSION(3, 0);
        c->PixelShader1xMaxValue = 65504.0f;
        c->NumberOfAdaptersInGroup = 1;
        c->NumSimultaneousRTs = 4;
        c->VS20Caps.Caps = 1;
        c->VS20Caps.DynamicFlowControlDepth = 24;
        c->VS20Caps.NumTemps = 32;
        c->VS20Caps.StaticFlowControlDepth = 4;
        c->PS20Caps.Caps = 0x1F;
        c->PS20Caps.DynamicFlowControlDepth = 24;
        c->PS20Caps.NumTemps = 32;
        c->PS20Caps.StaticFlowControlDepth = 4;
        c->PS20Caps.NumInstructionSlots = 512;
        c->MaxVShaderInstructionsExecuted = 65535;
        c->MaxPShaderInstructionsExecuted = 65535;
        c->MaxVertexShader30InstructionSlots = 32768;
        c->MaxPixelShader30InstructionSlots = 32768;
        return D3D_OK;
    }
    HMONITOR STDMETHODCALLTYPE GetAdapterMonitor(UINT adapter) override
    {
        return m_real ? m_real->GetAdapterMonitor(adapter) : nullptr;
    }
    HRESULT STDMETHODCALLTYPE CreateDevice(UINT adapter, D3DDEVTYPE, HWND focus, DWORD behavior, D3DPRESENT_PARAMETERS *pp,
                                           IDirect3DDevice9 **out) override
    {
        if (adapter != 0 || !pp || !out)
            return D3DERR_INVALIDCALL;
        if (g_device)
            return D3DERR_NOTAVAILABLE; // one device at a time
        HWND wnd = pp->hDeviceWindow ? pp->hDeviceWindow : focus;
        Device *d = new Device(this, wnd, behavior, *pp);
        pp->BackBufferWidth = d->m_pp.BackBufferWidth;
        pp->BackBufferHeight = d->m_pp.BackBufferHeight;
        if (pp->BackBufferCount == 0)
            pp->BackBufferCount = 1;
        *out = d;
        return D3D_OK;
    }

  private:
    IDirect3D9 *m_real;
};

// r_asyncShaders and the in-game "compiling shaders" progress, through the BO1Dxvk_* names the engine looks up
static void SetParallelWarm(int on)
{
    if (g_device)
        g_device->SetAsync(on != 0);
}

static int GetWarmStatus(unsigned int *done, unsigned int *total)
{
    if (!g_device)
        return 0;
    g_device->CompileStatus(done, total);
    return 1;
}
} // namespace bo1vk

using namespace bo1vk;

static bool s_active = false;

IDirect3D9 *BO1Vk_Create9()
{
    if (!EnsureContext())
        return nullptr;
    s_active = true;
    return new D3D9(Direct3DCreate9(D3D_SDK_VERSION));
}

bool BO1Vk_Active()
{
    return s_active;
}

// Snapdragon GSR 1 from one surface over all of another (the scene upscale, RB_UpscaleScene); false: not done
bool BO1Vk_UpscaleSgsr(IDirect3DSurface9 *src, IDirect3DSurface9 *dst, float edgeSharpness)
{
    return s_active && bo1vk::g_device && bo1vk::g_device->UpscaleSgsr(src, dst, edgeSharpness);
}

// VR: a scope's view drawn on its lens's disc over an eye's picture (rb_backend.cpp); false: not done
bool BO1Vk_ScopeOnLens(IDirect3DSurface9 *src, IDirect3DSurface9 *dst, const float p[10])
{
    return s_active && bo1vk::g_device && bo1vk::g_device->ScopeOnLens(src, dst, p);
}

// Snapdragon GSR 2 (temporal): the scene's colour and depth over all of dst (RB_UpscaleScene); false: not done
bool BO1Vk_UpscaleSgsr2(IDirect3DSurface9 *color, IDirect3DBaseTexture9 *depth, IDirect3DSurface9 *dst,
                        const BO1VkSgsr2Params &p)
{
    return s_active && bo1vk::g_device && bo1vk::g_device->UpscaleSgsr2(color, depth, dst, p);
}

// foveated rendering on the scene's passes (Device::SetFoveation); slot < 0: off. Nothing without the native renderer
// (VR) the next draws are the arms, faded toward their cut edge by their vertices' alpha (rb_tess.cpp)
void BO1Vk_SetArmFade(bool on)
{
    if (s_active && bo1vk::g_device)
        bo1vk::g_device->SetArmFade(on);
}

namespace bo1vk
{
double GpuFrameRecentMs();
double XrFrameRecentMs();
}
// the headset's frames lately: the time from one to the next, ms (0: none yet)
float BO1Vk_XrFrameMs()
{
    return s_active ? (float)bo1vk::XrFrameRecentMs() : 0.0f;
}
// the GPU's time per frame lately, ms (0: not timed yet)
float BO1Vk_GpuFrameMs()
{
    return s_active ? (float)bo1vk::GpuFrameRecentMs() : 0.0f;
}

// the next draw is a full-screen filter (its scope needn't load the target when it covers it: Device::FullScreenNext)
void BO1Vk_FullScreenNext(bool on)
{
    if (s_active && bo1vk::g_device)
        bo1vk::g_device->FullScreenNext(on);
}

// a GPU timestamp at one of the renderer's scene phases (only with the phase timing on: Device::GpuPhase)
void BO1Vk_GpuPhase(int phase, int eye)
{
    if (s_active && bo1vk::g_device)
        bo1vk::g_device->GpuPhase(phase, eye);
}

void BO1Vk_SetFoveation(int slot, float cx, float cy, float inner, float outer, unsigned viewW, unsigned viewH)
{
    if (s_active && bo1vk::g_device)
        bo1vk::g_device->SetFoveation(slot, cx, cy, inner, outer, viewW, viewH);
}

void BO1Vk_LeaveExclusive()
{
    DEVLOCK;
    if (g_device)
        g_device->LeaveExclusive();
}

void *BO1Vk_Proc(const char *name)
{
    if (!s_active || !name)
        return nullptr;
    if (!strcmp(name, "BO1Dxvk_SetParallelWarm"))
        return (void *)&SetParallelWarm;
    if (!strcmp(name, "BO1Dxvk_GetWarmStatus"))
        return (void *)&GetWarmStatus;
    return nullptr;
}
