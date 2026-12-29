#ifdef BO1Z_HAS_NATIVE_VK
#if defined(BO1Z_HAS_OPENXR)
#include "../vr/bo1_xr_vk.h"
#endif
#include "../vulkan/vk_d3d9.h"
#endif
#include <win32/win_foreground.h>
#ifdef BO1Z_METAL
#include "../metal/mtl_d3d9.h"
#endif
#ifdef __APPLE__
#include <SDL3/SDL.h>
#endif
#include "r_init.h"
#ifdef __LINUX__
#include <linux/lin_local.h>
#endif
#if defined(__LINUX__) || defined(_WIN64)
#include <linux/lin_overlay.h>
#endif
#ifdef _WIN64
#include <win32/win_wndproc.h>
#endif
#include <win32/win_main.h>
#include <qcommon/common.h>

#include <dxerr.h>
#include <d3d9.h>
#include <string>
#include "rb_backend.h"
#include "r_dvars.h"
#include "r_vulkan.h"
#if defined(_WIN32) && !defined(BO1Z_METAL)
IDirect3D9 *R_CreateDxvk();
#endif
#include <database/db_registry.h>
#include "rb_logfile.h"
#include "r_buffers.h"
#include "r_rendertarget.h"
#include "r_model_lighting.h"
#include "r_staticmodelcache.h"
#include "r_utils.h"
#include "r_rendercmds.h"
#include "rb_superflare.h"
#include "rb_sky.h"
#include "rb_corona.h"
#include <win32/win_net.h>
#include <qcommon/threads.h>
#include <win32/win_workercmds.h>
#include "r_draw_method.h"
#include "r_water.h"
#include "r_image.h"
#include "r_font.h"
#include "r_water_load_obj.h"
#include "r_light.h"
#include "r_fog.h"
#include "r_wind.h"
#include "r_water_sim.h"
#include "r_debug.h"
#include "r_caps.h"
#include "rb_state.h"
#include "r_scene.h"
#include "rb_stream.h"
#include "r_stream.h"
#include <universal/com_buildinfo.h>
#include "r_cmds.h"
#include "r_state.h"
#include "r_model.h"
#include "r_vertexstream2.h"
#include "r_foliage.h"
#include "r_skybox.h"
#include "r_cinematic.h"
#include "rb_imagetouch.h"
#include "r_setstate_d3d.h"
#include <cgame/cg_scr_main.h>
#include <universal/com_workercmds.h>
#include <mjpeg/yuv.h>
#include <win32/win_common.h>
#include "rb_resource.h"
#include "r_state_utils.h"
#include "r_hw_nvidia.h"

int g_destroy_window;

GfxConfiguration gfxCfg;
vidConfig_t vidConfig;
DxGlobals dx;
r_global_permanent_t rgp;
r_globals_t rg;
GfxMetrics gfxMetrics;
GfxGlobals r_glob;
GfxWorldDpvsStatic *g_worldDpvs;
GfxWorldDraw *g_worldDraw;
GfxWorldDpvsPlanes *g_worldDpvsPlanes;

bool g_allocateMinimalResources;
GfxAssets gfxAssets;

const dvar_t *r_mode;
const dvar_t *r_displayRefresh;

int g_disableRendering;

void __cdecl    R_FatalInitError(const char *msg)
{
    Com_Printf(8, "********** DirectX returned an unrecoverable error code during initialization    **********\n");
    Com_Printf(8, "********** Initialization also happens while playing if DirectX loses a device **********\n");
    Com_Printf(8, "********** Consult the readme for how to continue from this problem                        **********\n");
    Com_Printf(8, "\n%s\n", msg);
    Sys_DirectXFatalError();
}

void __cdecl    R_FatalLockError(HRESULT hr)
{
    const char *unitScaleValue; // eax

    Com_Printf(8, "********** DirectX failed a call to lock a vertex buffer or an index buffer **********\n");
    unitScaleValue = R_ErrorDescription(hr);
    Com_Printf(8, "********** error information:    %s\n", unitScaleValue);
    Sys_DirectXFatalError();
}

const char *__cdecl R_ErrorDescription(HRESULT hr)
{
    return DXGetErrorDescriptionA(hr);
}

void __cdecl R_SetColorMappings()
{
    GfxGammaRamp gammaRamp; // [esp+0h] [ebp-208h] BYREF

    if ( vidConfig.deviceSupportsGamma )
    {
        R_CalcGammaRamp(&gammaRamp);
        RB_SetGammaRamp(&gammaRamp);
    }
}

void __cdecl R_CalcGammaRamp(GfxGammaRamp *gammaRamp)
{
    float unitScaleValue; // [esp+8h] [ebp-30h]
    float v2; // [esp+Ch] [ebp-2Ch]
    float v3; // [esp+18h] [ebp-20h]
    unsigned __int16 adjustedColorValue; // [esp+28h] [ebp-10h]
    unsigned __int16 colorTableIndex; // [esp+2Ch] [ebp-Ch]
    float exponent; // [esp+30h] [ebp-8h]

    iassert(gammaRamp);
    iassert(r_gamma->current.value > 0);
    exponent = 1.0 / r_gamma->current.value;
    for (colorTableIndex = 0; colorTableIndex < 0x100u; ++colorTableIndex)
    {
        if (exponent == 1.0)
        {
            adjustedColorValue = 257 * colorTableIndex;
        }
        else
        {
            // KB decompilation fix (MP and zombies), SP 0x006b6e04..0x006b6e45: (float)i * (float)(1/255) (mulss
            // [0x00A0ACD0]), the double CRT pow of the two floats, then * 65535.0f rounded (fadd qword [0x009D3F88];
            // fistp at 0x006b6e45) - not i / 255.0, powf and a truncation.
            v2 = (float)colorTableIndex * 0.0039215689f;
            unitScaleValue = (float)pow((double)v2, (double)exponent);
            iassert(unitScaleValue >= 0 && unitScaleValue < 1 + 0.5f / 65535);
            adjustedColorValue = I_RoundBiasToInt((float)(unitScaleValue * 65535.0f));
        }
        gammaRamp->entries[colorTableIndex] = adjustedColorValue;
    }
}

void __cdecl R_MakeDedicated(const GfxConfiguration *config)
{
    SetGfxConfig(config);
    if ( !r_loadForRenderer )
        R_RegisterDvars();
    Dvar_SetBool((dvar_s *)r_loadForRenderer, 0);
    Dvar_MakeLatchedValueCurrent((dvar_s *)r_loadForRenderer);
    DB_LoadGraphicsAssetsForPC();
}

void __cdecl SetGfxConfig(const GfxConfiguration *config)
{
    const char *unitScaleValue; // eax

    if ( !config && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 1192, 0, "%s", "config") )
        __debugbreak();
    if ( (!config->maxClientViews || config->maxClientViews > 4)
        && !Assert_MyHandler(
                    "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                    1193,
                    0,
                    "config->maxClientViews not in [1, GFX_MAX_CLIENT_VIEWS]\n\t%i not in [%i, %i]",
                    config->maxClientViews,
                    1,
                    4) )
    {
        __debugbreak();
    }
    if ( config->critSectCount != 75 )
    {
        unitScaleValue = va("%d != %d", config->critSectCount, 75);
        if ( !Assert_MyHandler(
                        "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                        1195,
                        0,
                        "%s\n\t%s",
                        "config->critSectCount == CRITSECT_COUNT",
                        unitScaleValue) )
            __debugbreak();
    }
    memcpy(&gfxCfg, config, sizeof(gfxCfg));
}

void __cdecl R_ReleaseForShutdownOrReset()
{
    IDirect3DSurface9 *v0; // [esp+0h] [ebp-24h]
    int i; // [esp+4h] [ebp-20h]
    int gpuIdx; // [esp+8h] [ebp-1Ch]
    IDirect3DSurface9 *v3; // [esp+Ch] [ebp-18h]
    IDirect3DSurface9 *var; // [esp+10h] [ebp-14h]
    IDirect3DSwapChain9 *varCopy; // [esp+14h] [ebp-10h]
    unsigned int fenceIter; // [esp+18h] [ebp-Ch]
    int windowIndex; // [esp+20h] [ebp-4h]

    for (windowIndex = 0; windowIndex < dx.windowCount; ++windowIndex)
    {
        do
        {
            if (r_logFile)
            {
                if (r_logFile->current.integer)
                    RB_LogPrint("dx.windows[windowIndex].swapChain->Release()\n");
            }
            varCopy = dx.windows[windowIndex].swapChain;
            dx.windows[windowIndex].swapChain = 0;
            R_ReleaseAndSetNULL<IDirect3DIndexBuffer9>(
                (IDirect3DSurface9 *)varCopy,
                "dx.windows[windowIndex].swapChain",
                "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                1374);
        } while (alwaysfails);
    }

    R_ShutdownRenderTargets();
    R_ShutdownModelLightingImage();
    R_ShutdownStaticModelCache();
    R_DestroyDynamicBuffers();
    R_DestroyParticleCloudBuffer();

    if (!g_allocateMinimalResources)
        R_ShutdownRenderBuffers();

    iassert(!gfxBuf.smodelCacheVb);

    if (dx.flushGpuQuery)
    {
        do
        {
            if (r_logFile && r_logFile->current.integer)
                RB_LogPrint("dx.flushGpuQuery->Release()\n");
            var = (IDirect3DSurface9 *)dx.flushGpuQuery;
            dx.flushGpuQuery = 0;
            R_ReleaseAndSetNULL<IDirect3DIndexBuffer9>(
                var,
                "dx.flushGpuQuery",
                "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                1392);
        } while (alwaysfails);
    }
    for (fenceIter = 0; fenceIter < ARRAY_COUNT(dx.fencePool); ++fenceIter)
    {
        if (dx.fencePool[fenceIter])
        {
            do
            {
                if (r_logFile && r_logFile->current.integer)
                    RB_LogPrint("dx.fencePool[fenceIter]->Release()\n");
                v3 = (IDirect3DSurface9 *)dx.fencePool[fenceIter];
                dx.fencePool[fenceIter] = 0;
                R_ReleaseAndSetNULL<IDirect3DIndexBuffer9>(
                    v3,
                    "dx.fencePool[fenceIter]",
                    "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                    1398);
            } while (alwaysfails);
        }
    }

    for (gpuIdx = 0; gpuIdx < ARRAY_COUNT(dx.swapFence); ++gpuIdx)
    {
        if (dx.swapFence[gpuIdx])
            dx.swapFence[gpuIdx] = NULL;
    }

    RB_FreeSuperFlareQueries();
    RB_FreeSunSpriteQueries();
    RB_FreeCoronaSpriteQueries();
    for (i = 0; i < 4; ++i)
    {
        if (gfxAssets.pixelCountQuery[i])
        {
            do
            {
                if (r_logFile && r_logFile->current.integer)
                    RB_LogPrint("gfxAssets.pixelCountQuery[gpuIdx]->Release()\n");
                v0 = (IDirect3DSurface9 *)gfxAssets.pixelCountQuery[i];
                gfxAssets.pixelCountQuery[i] = 0;
                R_ReleaseAndSetNULL<IDirect3DIndexBuffer9>(
                    v0,
                    "gfxAssets.pixelCountQuery[gpuIdx]",
                    "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                    1426);
            } while (alwaysfails);
        }
    }
}

void __cdecl R_UpdateGpuSyncType()
{
    // k1: the PC exes only ever store 0 here, whatever r_gpuSync says (SP 0x006B78BA in R_CreateDevice and 0x006D78E7
    // after R_GpuSyncModified; MP 0x006D929C / 0x006F5DF9 are the only writes to dx.gpuSync), so RB_EndSceneRendering
    // never waits on the GPU fence. KB used r_gpuSync (default "adaptive"), which made the backend spin every frame.
    dx.gpuSync = 0;
}

char __cdecl R_CreateDevice(const GfxWindowParms *wndParms)
{
    const char *v1; // eax
    _D3DPRESENT_PARAMETERS_ d3dpp; // [esp+0h] [ebp-44h] BYREF
    HWND__ *hwnd; // [esp+38h] [ebp-Ch]
    HRESULT hr; // [esp+3Ch] [ebp-8h]
    unsigned int behavior; // [esp+40h] [ebp-4h]

    hwnd = 0;
    if (!wndParms
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 2006, 0, "%s", "wndParms"))
    {
        __debugbreak();
    }
    if (dx.windowCount
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 2008, 0, "%s", "dx.windowCount == 0"))
    {
        __debugbreak();
    }
    if (!wndParms->hwnd
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 2009, 0, "%s", "wndParms->hwnd"))
    {
        __debugbreak();
    }
    hwnd = wndParms->hwnd;
    if (dx.device
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 2017, 0, "%s", "dx.device == NULL"))
    {
        __debugbreak();
    }
    dx.depthStencilFormat = (D3DFORMAT)R_GetDepthStencilFormat(D3DFMT_A8R8G8B8);
    R_SetD3DPresentParameters(&d3dpp, wndParms);
    // r_multithreaded_device is latched; apply any pending value here, at the
    // one place behavior flags can actually change (device CREATION — a Reset keeps
    // the old flags, so the resize path must NOT make it current).
    Dvar_MakeLatchedValueCurrent((dvar_s*)r_multithreaded_device);
    behavior = D3DCREATE_HARDWARE_VERTEXPROCESSING;

    const bool isDxvk = r_backend && r_backend->current.integer >= 2; // DXVK / native Vulkan: no D3D9 locking needed
    if (r_multithreaded_device->current.enabled && !isDxvk)
        behavior |= D3DCREATE_MULTITHREADED;

    hr = R_CreateDeviceInternal(hwnd, behavior, &d3dpp);
    if (hr >= 0)
    {
        if (!dx.device
            && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 2049, 1, "%s", "dx.device"))
        {
            __debugbreak();
        }
        return 1;
    }
    else
    {
        v1 = R_ErrorDescription(hr);
        Com_Printf(8, "Couldn't create a Direct3D device: %s\n", v1);
        return 0;
    }
}

void __cdecl R_SetD3DPresentParameters(_D3DPRESENT_PARAMETERS_ *d3dpp, const GfxWindowParms *wndParms)
{
    if ( !d3dpp && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 389, 0, "%s", "d3dpp") )
        __debugbreak();
    if ( !wndParms
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 390, 0, "%s", "wndParms") )
    {
        __debugbreak();
    }
    R_SetupAntiAliasing(wndParms);
    memset((unsigned __int8 *)d3dpp, 0, sizeof(_D3DPRESENT_PARAMETERS_));
    d3dpp->BackBufferHeight = wndParms->displayHeight;
    d3dpp->BackBufferWidth = wndParms->displayWidth;
    d3dpp->BackBufferFormat = D3DFMT_A8R8G8B8;
    d3dpp->BackBufferCount = (Sys_IsHeadlessClient() && !wndParms->fullscreen && dx.multiSampleType == D3DMULTISAMPLE_NONE) ? 1 : 2;
    d3dpp->MultiSampleType = dx.multiSampleType;
    d3dpp->MultiSampleQuality = dx.multiSampleQuality;
    d3dpp->SwapEffect = D3DSWAPEFFECT_DISCARD;
    // zombies: a headless client screenshots its back buffer after Present (r_screenshot.cpp); COPY keeps it
    // (COPY allows no multisampling: headless forces r_aaSamples 1)
    if ( Sys_IsHeadlessClient() && !wndParms->fullscreen && dx.multiSampleType == D3DMULTISAMPLE_NONE )
        d3dpp->SwapEffect = D3DSWAPEFFECT_COPY;
    d3dpp->EnableAutoDepthStencil = 0;
    d3dpp->AutoDepthStencilFormat = dx.depthStencilFormat;
    d3dpp->PresentationInterval = r_vsync->current.enabled ? 1 : 0x80000000;
    if ( !wndParms->hwnd
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 425, 0, "%s", "wndParms->hwnd") )
    {
        __debugbreak();
    }
    d3dpp->hDeviceWindow = wndParms->hwnd;
    d3dpp->Flags = 0;
    if ( wndParms->fullscreen )
    {
        d3dpp->Windowed = 0;
        d3dpp->FullScreen_RefreshRateInHz = wndParms->hz;
    }
    else
    {
        d3dpp->Windowed = 1;
        d3dpp->FullScreen_RefreshRateInHz = 0;
    }
}

void __cdecl R_SetupAntiAliasing(const GfxWindowParms *wndParms)
{
    _D3DMULTISAMPLE_TYPE multiSampleCount; // [esp+0h] [ebp-Ch]
    DWORD qualityLevels; // [esp+8h] [ebp-4h] BYREF

    if ( !wndParms
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 295, 0, "%s", "wndParms") )
    {
        __debugbreak();
    }
    if ( (wndParms->aaSamples < 1 || wndParms->aaSamples > 16)
        && !Assert_MyHandler(
                    "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                    309,
                    0,
                    "wndParms->aaSamples not in [1, 16]\n\t%i not in [%i, %i]",
                    wndParms->aaSamples,
                    1,
                    16) )
    {
        __debugbreak();
    }
    if ( r_reflectionProbeGenerate->current.enabled )
        multiSampleCount = D3DMULTISAMPLE_NONMASKABLE;
    else
        multiSampleCount = (_D3DMULTISAMPLE_TYPE)wndParms->aaSamples;
    while ( multiSampleCount > D3DMULTISAMPLE_NONMASKABLE )
    {
        dx.multiSampleType = multiSampleCount;
        //if ( ((int (__thiscall *)(IDirect3D9 *, IDirect3D9 *, unsigned int, int, int, bool, _D3DMULTISAMPLE_TYPE, unsigned int *))dx.d3d9->CheckDeviceMultiSampleType)(
        //             dx.d3d9,
        //             dx.d3d9,
        //             0,
        //             1,
        //             21,
        //             !wndParms->fullscreen,
        //             multiSampleCount,
        //             &qualityLevels) >= 0 )
        if (dx.d3d9->CheckDeviceMultiSampleType(0, D3DDEVTYPE_HAL, D3DFMT_A8R8G8B8, !wndParms->fullscreen, multiSampleCount, &qualityLevels) >= 0)
        {
            Com_Printf(8, "Using %ix anti-aliasing\n", multiSampleCount);
            dx.multiSampleQuality = 0;
            return;
        }

        //--multiSampleCount;
        multiSampleCount = (_D3DMULTISAMPLE_TYPE)((int)multiSampleCount - 1);
    }
    dx.multiSampleType = D3DMULTISAMPLE_NONE;
    dx.multiSampleQuality = 0;
}

HRESULT __cdecl R_CreateDeviceInternal(HWND__ *hwnd, unsigned int behavior, _D3DPRESENT_PARAMETERS_ *d3dpp)
{
    int DeviceType; // eax
    unsigned __int8 res; // [esp+3h] [ebp-21h] BYREF
    HRESULT getModeSuccessCode; // [esp+4h] [ebp-20h]
    _D3DDISPLAYMODE getModeResult; // [esp+8h] [ebp-1Ch] BYREF
    HRESULT hr; // [esp+1Ch] [ebp-8h]
    int attempt; // [esp+20h] [ebp-4h]

    Com_Printf(8, "Creating Direct3D device...\n");
    attempt = 0;
    while ( 1 )
    {
        dx.adapterNativeIsValid = R_GetMonitorDimensions(&dx.adapterNativeWidth, &dx.adapterNativeHeight);
#ifdef __LINUX__
        d3dpp->hDeviceWindow = hwnd ? hwnd : static_cast<HWND>(Lin_GetDXVKWindowHandle());
#else
        d3dpp->hDeviceWindow = 0;
#endif
        DeviceType = R_GetDeviceType();
        //hr = ((int (__thiscall *)(IDirect3D9 *, IDirect3D9 *, unsigned int, int, HWND__ *, unsigned int, _D3DPRESENT_PARAMETERS_ *, IDirect3DDevice9 **))dx.d3d9->CreateDevice)(
        //             dx.d3d9,
        //             dx.d3d9,
        //             dx.adapterIndex,
        //             DeviceType,
        //             hwnd,
        //             behavior,
        //             d3dpp,
        //             &dx.device);
        if ( Sys_IsHeadlessClient() ) // zombies: a 9Ex device (see R_PreCreateWindow); windowed, so no display mode
            hr = ((IDirect3D9Ex *)dx.d3d9)->CreateDeviceEx(dx.adapterIndex, (D3DDEVTYPE)DeviceType, hwnd, behavior, d3dpp, NULL, bo1_ppcast<IDirect3DDevice9Ex>(&dx.device));
        else
        hr = dx.d3d9->CreateDevice(dx.adapterIndex, (D3DDEVTYPE)DeviceType, hwnd, behavior, d3dpp, bo1_pp(&dx.device));
        if ( hr >= 0 )
            break;
        Sleep(0x64u);
        if ( hr != -2005530520 )
            ++attempt;
        if ( attempt == 20 )
        {
            if ( !dx.adapterIndex )
                return hr;
            dx.adapterIndex = 0;
            return R_CreateDeviceInternal(hwnd, behavior, d3dpp);
        }
    }
    dx.nvStereoActivated = 0;
    dx.nvStereoHandle = 0;
    if ( !NvAPI_Stereo_CreateHandleFromIUnknown(+dx.device, bo1_pp(&dx.nvStereoHandle)) )
    {
        NvAPI_Stereo_IsActivated(dx.nvStereoHandle, &res);
        dx.nvStereoActivated = res != 0;
    }
    getModeSuccessCode = dx.d3d9->GetAdapterDisplayMode(dx.adapterIndex, &getModeResult);
    if ( getModeSuccessCode < 0 )
    {
        dx.adapterFullscreenWidth = d3dpp->BackBufferWidth;
        dx.adapterFullscreenHeight = d3dpp->BackBufferHeight;
    }
    else
    {
        dx.adapterFullscreenWidth = getModeResult.Width;
        dx.adapterFullscreenHeight = getModeResult.Height;
    }
#ifdef __APPLE__
    R_MacDxvkInitStreams(dx.device);
#endif
#ifdef __LINUX__
    Lin_OverlayInit(g_sdlWindow, dx.device);
#elif defined(_WIN64)
    Lin_OverlayInit(g_wv.hWnd, dx.device);
#endif
    return hr;
}

bool __cdecl R_GetMonitorDimensions(int *width, int *height)
{
#if defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
    // (Linux too: the display's own size from SDL; the monitor query below has no real monitor behind it there, and
    // the auto aspect ratio came out 4:3 on a 16:9 screen)
    // Retina: the display's size in pixels (the window clamp below r_mode used points, so a 2048x1280 r_mode on a
    // 1440x900-point screen ran at 1440x900)
    if ( const SDL_DisplayMode *dm = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay()) )
    {
        *width = (int)(dm->w * dm->pixel_density + 0.5f);
        *height = (int)(dm->h * dm->pixel_density + 0.5f);
        if ( *width > 0 && *height > 0 )
            return 1;
    }
#endif
    tagMONITORINFO mi; // [esp+0h] [ebp-2Ch] BYREF
    HMONITOR__ *adapterMonitor; // [esp+28h] [ebp-4h]

    adapterMonitor = dx.d3d9->GetAdapterMonitor(dx.adapterIndex);
    mi.cbSize = 40;
    if ( GetMonitorInfoA(adapterMonitor, &mi) )
    {
        *width = mi.rcMonitor.right - mi.rcMonitor.left;
        *height = mi.rcMonitor.bottom - mi.rcMonitor.top;
        return 1;
    }
    else
    {
        *width = GetSystemMetrics(0);
        *height = GetSystemMetrics(1);
        return *width > 0 && *height > 0;
    }
}

int __cdecl R_GetDeviceType()
{
    unsigned int v0; // eax
    _D3DADAPTER_IDENTIFIER9 id; // [esp+4h] [ebp-458h] BYREF
    unsigned int Adapter; // [esp+458h] [ebp-4h]

    if ( r_gpuDevice )
        Dvar_MakeLatchedValueCurrent((dvar_s*)r_gpuDevice);
    const char *pref = (r_gpuDevice && r_gpuDevice->current.string) ? r_gpuDevice->current.string : "";
    const bool havePref = pref[0] && _stricmp(pref, "auto") != 0;
    bool matchedPref = false;
    dx.adapterIndex = 0;
    for ( Adapter = 0; ; ++Adapter )
    {
        v0 = dx.d3d9->GetAdapterCount();
        if ( Adapter >= v0 )
            break;
        if ( dx.d3d9->GetAdapterIdentifier(Adapter, 0, &id) >= 0 )
        {
            if (strstr(id.Description, "PerfHUD"))
            {
                dx.adapterIndex = Adapter;
                return 2;
            }
            if ( havePref && !matchedPref )
            {
                // case-insensitive substring match against adapter description
                const size_t plen = strlen(pref);
                for ( const char *p = id.Description; *p; ++p )
                {
                    if ( _strnicmp(p, pref, plen) == 0 )
                    {
                        dx.adapterIndex = Adapter;
                        matchedPref = true;
                        break;
                    }
                }
            }
        }
    }
    return 1;
}

// borderless: BO1Zombies's own full-screen borderless mode (L11; neither BO1 exe has one). r_fullscreen 0 +
// r_borderless 1: a WS_POPUP window without a frame over the whole monitor at vid_xpos/vid_ypos (else the primary), the
// back buffer at the monitor's size (r_mode / r_customMode ignored), D3D windowed. A windowed device is not lost when
// the window loses focus (Alt+Tab, a click on another monitor) and the display mode never changes. r_fullscreen 1 is
// still exclusive full screen; r_fullscreen 0 + r_borderless 0 the normal window.
bool R_DxvkActive(); // r_init.cpp: the device runs on DXVK
static bool s_borderlessWindow; // borderless: the game window is the borderless one now
// r_sceneScale (experimental): the 3D scene at this share of the display, the HUD / menus at full size. The engine
// sizes its scene viewports and full-screen scene targets by vidConfig.sceneWidth / sceneHeight (a console feature).
// Vulkan (DXVK): Render Resolution scales only the 3D scene (the HUD and menus stay at the full back buffer size)
static bool R_RenderScaleIs3DOnly()
{
#ifdef __ANDROID__
    return true; // the game's own Vulkan renderer: the scene upscaled (Snapdragon GSR), the HUD sharp at full size
#else
    return R_DxvkActive();
#endif
}

static float s_appliedRenderScale = -1.0f;

static void R_ApplySceneScale(GfxWindowParms *wndParms)
{
    float s = r_sceneScale ? r_sceneScale->current.value : 1.0f;
    if ( R_RenderScaleIs3DOnly() && r_renderScale )
    {
        if ( s <= 1.0f ) // r_sceneScale above 1 (a supersampled test) wins
            s = r_renderScale->current.value < s ? r_renderScale->current.value : s;
        s_appliedRenderScale = r_renderScale->current.value;
    }
    if ( s >= 0.995f && s <= 1.005f ) // (above 1: the scene supersampled, for measuring the GPU at VR-like sizes)
        return;
    wndParms->sceneWidth = ((int)((float)wndParms->displayWidth * s + 0.5f)) & ~1;
    wndParms->sceneHeight = ((int)((float)wndParms->displayHeight * s + 0.5f)) & ~1;
    Com_Printf(8, "r_sceneScale %.2f: scene %i x %i, display %i x %i\n", s, wndParms->sceneWidth, wndParms->sceneHeight,
               wndParms->displayWidth, wndParms->displayHeight);
}

// s_appliedRenderScale: the r_renderScale the back buffer / scene was last sized with: a different one makes
// vid_restart resize (Apply Video)

// borderless + r_renderScale: the window covers the monitor (these), the back buffer is the smaller drawing resolution
static int s_borderlessWindowW, s_borderlessWindowH;

int R_BorderlessWindowWidth() { return s_borderlessWindowW; }
int R_BorderlessWindowHeight() { return s_borderlessWindowH; }
static int s_borderlessDpiAware = -1; // borderless: -1 not tried, else the result of R_BorderlessMakeDpiAware

bool __cdecl R_IsBorderlessWindow()
{
    return s_borderlessWindow;
}

// borderless: what R_SetWndParms will pick (the headless client never goes exclusive, see there)
static bool R_BorderlessWanted()
{
    if ( !r_borderless || !r_borderless->current.enabled )
        return false;
    return !Dvar_GetBool("r_fullscreen") || Sys_IsHeadlessClient();
}

// borderless: 4K monitors often run at 200% scaling. A DPI-unaware process sees each one as 1920x1080 and the DWM
// stretches its window, so the borderless back buffer would hold a quarter of the monitor's pixels. The process
// becomes per-monitor DPI aware (v2, else v1, else system aware) before the game window exists, and only when that
// window is created borderless, so the r_fullscreen 0/1 paths keep their DPI-unaware behaviour. A window switched to
// borderless later by vid_restart keeps the awareness it was created with (R_BorderlessLogWindow prints it).
static void R_BorderlessMakeDpiAware()
{
    typedef BOOL(WINAPI * SetProcessDpiAwarenessContextFn)(HANDLE value);
    typedef BOOL(WINAPI * SetProcessDPIAwareFn)();
    HMODULE user32;
    SetProcessDpiAwarenessContextFn setContext;
    SetProcessDPIAwareFn setAware;
    const char *how;

    if ( s_borderlessDpiAware >= 0 )
        return;
    s_borderlessDpiAware = 0;
    how = "none";
    user32 = GetModuleHandleA("user32.dll");
    setContext = user32 ? (SetProcessDpiAwarenessContextFn)GetProcAddress(user32, "SetProcessDpiAwarenessContext") : 0;
    setAware = user32 ? (SetProcessDPIAwareFn)GetProcAddress(user32, "SetProcessDPIAware") : 0;
    // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = -4, DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE = -3 (Windows 10 1607+)
    DWORD err = 0;
    if ( setContext && setContext((HANDLE)-4) )
        how = "per-monitor v2";
    else
    {
        err = GetLastError();
        // the process default was set already (ERROR_ACCESS_DENIED): the game window gets per-monitor v2 anyway, from
        // its thread's awareness when it is created (a system-aware window is rescaled by Windows when exclusive full
        // screen changes the monitor's scaling: 2560x1440 at 150% drew 1707x960)
        typedef HANDLE(WINAPI * SetThreadCtxFn)(HANDLE value);
        SetThreadCtxFn setThread = user32 ? (SetThreadCtxFn)GetProcAddress(user32, "SetThreadDpiAwarenessContext") : 0;
        if ( setThread && setThread((HANDLE)-4) )
            how = "per-monitor v2 (the game window's thread)";
        else if ( setContext && setContext((HANDLE)-3) )
            how = "per-monitor";
        else if ( setAware && setAware() )
            how = "system";
    }
    s_borderlessDpiAware = IsProcessDPIAware() ? 1 : 0;
    Com_Printf(8, "borderless: process DPI awareness set: %s (DPI aware %i, error %lu)\n", how, s_borderlessDpiAware,
               (unsigned long)err);
}

// borderless: the DPI awareness of a window (0 unaware, 1 system, 2 per monitor; -1 unknown before Windows 10 1607)
static int R_BorderlessWindowDpiAwareness(HWND hwnd)
{
    typedef HANDLE(WINAPI * GetWindowDpiAwarenessContextFn)(HWND hwnd);
    typedef int(WINAPI * GetAwarenessFromDpiAwarenessContextFn)(HANDLE value);
    HMODULE user32;
    GetWindowDpiAwarenessContextFn getContext;
    GetAwarenessFromDpiAwarenessContextFn getAwareness;

    user32 = GetModuleHandleA("user32.dll");
    getContext = user32 ? (GetWindowDpiAwarenessContextFn)GetProcAddress(user32, "GetWindowDpiAwarenessContext") : 0;
    getAwareness = user32
        ? (GetAwarenessFromDpiAwarenessContextFn)GetProcAddress(user32, "GetAwarenessFromDpiAwarenessContext")
        : 0;
    if ( !getContext || !getAwareness )
        return -1;
    return getAwareness(getContext(hwnd));
}

// borderless: L21 - a borderless run behaves as if r_mode were the back buffer's (the monitor's) size. vidConfig
// already follows the window parms; this makes the r_mode dvar say the same, so the video settings menu shows the
// mode actually drawn and applying it from there does not ask for a different one. Set internally (current and
// latched together, so no vid_restart is queued), and only when the adapter lists that mode.
// the r_mode exclusive full screen had before borderless set it to the monitor's size (put back for full screen, unless
// the player changed r_mode since), and what borderless set it to
static int s_modeBeforeBorderless = -1, s_modeSyncedTo = -1;

static void R_BorderlessSyncMode(int width, int height)
{
    char modeText[32];
    int modeIndex;

    if ( !r_mode )
        return;
    Com_sprintf(modeText, sizeof(modeText), "%ix%i", width, height);
    if ( !I_stricmp(Dvar_EnumToString(r_mode), modeText) )
        return;
    for ( modeIndex = 0; dx.resolutionNameTable[modeIndex]; ++modeIndex )
    {
        if ( !I_stricmp(dx.resolutionNameTable[modeIndex], modeText) )
        {
            Com_Printf(8, "borderless: r_mode %s -> %s (the back buffer's size)\n", Dvar_EnumToString(r_mode), modeText);
            if ( s_modeBeforeBorderless < 0 )
                s_modeBeforeBorderless = r_mode->current.integer;
            Dvar_SetInt((dvar_s *)r_mode, modeIndex);
            s_modeSyncedTo = modeIndex;
            return;
        }
    }
    Com_Printf(8, "borderless: r_mode %s kept: the adapter lists no %s mode\n", Dvar_EnumToString(r_mode), modeText);
}

// borderless: the window parms - the monitor at (vid_xpos, vid_ypos), else the primary; its full rect, no frame
static void R_BorderlessSetWndParms(GfxWindowParms *wndParms)
{
    POINT pt;
    MONITORINFO mi;

    pt.x = Dvar_GetInt("vid_xpos");
    pt.y = Dvar_GetInt("vid_ypos");
    mi.cbSize = sizeof(mi);
    if ( !GetMonitorInfoA(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi) )
    {
        mi.rcMonitor.left = 0;
        mi.rcMonitor.top = 0;
        mi.rcMonitor.right = GetSystemMetrics(SM_CXSCREEN);
        mi.rcMonitor.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    s_borderlessWindowW = mi.rcMonitor.right - mi.rcMonitor.left;
    s_borderlessWindowH = mi.rcMonitor.bottom - mi.rcMonitor.top;
    // the back buffer: the monitor scaled by r_renderScale (even sizes); presenting stretches it over the window
    // (Vulkan (DXVK): the back buffer stays the monitor's size; R_ApplySceneScale scales the 3D scene instead)
    const float scale = R_RenderScaleIs3DOnly() ? 1.0f : (r_renderScale ? r_renderScale->current.value : 1.0f);
    s_appliedRenderScale = r_renderScale ? r_renderScale->current.value : 1.0f;
    wndParms->displayWidth = s_borderlessWindowW;
    wndParms->displayHeight = s_borderlessWindowH;
    if ( scale < 0.995f )
    {
        wndParms->displayWidth = ((int)((float)s_borderlessWindowW * scale + 0.5f)) & ~1;
        wndParms->displayHeight = ((int)((float)s_borderlessWindowH * scale + 0.5f)) & ~1;
        Com_Printf(8, "borderless: drawing at %i x %i (r_renderScale %.2f), window %i x %i\n", wndParms->displayWidth,
                   wndParms->displayHeight, scale, s_borderlessWindowW, s_borderlessWindowH);
    }
    wndParms->sceneWidth = wndParms->displayWidth;
    wndParms->sceneHeight = wndParms->displayHeight;
    R_ApplySceneScale(wndParms);
    R_BorderlessSyncMode(wndParms->displayWidth, wndParms->displayHeight);
    wndParms->hz = 60;
    wndParms->x = mi.rcMonitor.left;
    wndParms->y = mi.rcMonitor.top;
    wndParms->hwnd = 0;
    wndParms->aaSamples = r_aaSamples->current.integer;
}

// borderless: one line of evidence - the window's style, its client rect on screen against its monitor's rect, the back
// buffer, whether it is minimized, and the DPI awareness. Only for the borderless window.
// the game window: where it is, on which monitor, and the mode dvars (tests of full screen / borderless switches)
void R_LogGameWindow(const char *when)
{
    HWND hwnd = dx.windows[0].hwnd;
    if ( !hwnd )
        return;
#ifdef _WIN32
    RECT wr;
    GetWindowRect(hwnd, &wr);
    MONITORINFOEXA mi;
    mi.cbSize = sizeof(mi);
    GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    Com_Printf(8, "window (%s): rect %ld,%ld - %ld,%ld on %s (monitor %ld,%ld - %ld,%ld), r_fullscreen %d r_borderless %d "
                  "vid_xpos %d vid_ypos %d, style %08lx%s%s\n",
               when, wr.left, wr.top, wr.right, wr.bottom, mi.szDevice, mi.rcMonitor.left, mi.rcMonitor.top,
               mi.rcMonitor.right, mi.rcMonitor.bottom, Dvar_GetBool("r_fullscreen") ? 1 : 0,
               r_borderless && r_borderless->current.enabled ? 1 : 0, Dvar_GetInt("vid_xpos"), Dvar_GetInt("vid_ypos"),
               (unsigned long)GetWindowLongA(hwnd, GWL_STYLE), IsIconic(hwnd) ? " minimised" : "",
               (GetWindowLongA(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) ? " topmost" : "");
#else
    // macOS / Linux: the window's position and the mode dvars (no monitor names or extended styles there)
    RECT wr;
    GetWindowRect(hwnd, &wr);
    Com_Printf(8, "window (%s): rect %ld,%ld - %ld,%ld, r_fullscreen %d r_borderless %d vid_xpos %d vid_ypos %d\n", when,
               (long)wr.left, (long)wr.top, (long)wr.right, (long)wr.bottom, Dvar_GetBool("r_fullscreen") ? 1 : 0,
               r_borderless && r_borderless->current.enabled ? 1 : 0, Dvar_GetInt("vid_xpos"), Dvar_GetInt("vid_ypos"));
#endif
}

void __cdecl R_BorderlessLogWindow(const char *when)
{
    HWND hwnd;
    RECT client;
    POINT origin;
    MONITORINFO mi;
    int match;

    hwnd = dx.windows[0].hwnd;
    if ( !s_borderlessWindow || !hwnd )
        return;
    GetClientRect(hwnd, &client);
    origin.x = 0;
    origin.y = 0;
    ClientToScreen(hwnd, &origin);
    mi.cbSize = sizeof(mi);
    if ( !GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi) )
        memset(&mi.rcMonitor, 0, sizeof(mi.rcMonitor));
    match = origin.x == mi.rcMonitor.left && origin.y == mi.rcMonitor.top
        && client.right - client.left == mi.rcMonitor.right - mi.rcMonitor.left
        && client.bottom - client.top == mi.rcMonitor.bottom - mi.rcMonitor.top
        && dx.windows[0].width == client.right - client.left && dx.windows[0].height == client.bottom - client.top;
    Com_Printf(
        8,
        "borderless: %s: style 0x%08x exstyle 0x%08x client (%i,%i) %ix%i monitor (%i,%i) %ix%i back buffer %ix%i "
        "match %i iconic %i foreground %i DPI aware process %i window %i\n",
        when,
        (unsigned int)GetWindowLongA(hwnd, GWL_STYLE),
        (unsigned int)GetWindowLongA(hwnd, GWL_EXSTYLE),
        origin.x,
        origin.y,
        client.right - client.left,
        client.bottom - client.top,
        mi.rcMonitor.left,
        mi.rcMonitor.top,
        mi.rcMonitor.right - mi.rcMonitor.left,
        mi.rcMonitor.bottom - mi.rcMonitor.top,
        dx.windows[0].width,
        dx.windows[0].height,
        match,
        IsIconic(hwnd) ? 1 : 0,
        GetForegroundWindow() == hwnd ? 1 : 0,
        IsProcessDPIAware() ? 1 : 0,
        R_BorderlessWindowDpiAwareness(hwnd));
}

void __cdecl R_CheckResizeWindow()
{
    if ( Dvar_HasLatchedValue(r_aspectRatio)
        || Dvar_HasLatchedValue(r_mode)
        || Dvar_HasLatchedValue(r_fullscreen)
        || Dvar_HasLatchedValue(r_aaSamples)
        || Dvar_HasLatchedValue(r_displayRefresh)
        || Dvar_HasLatchedValue(r_vsync)
        || Dvar_HasLatchedValue(r_fullscreen)
        || Dvar_HasLatchedValue(r_borderless) // borderless: vid_restart applies a changed r_borderless
        || (r_renderScale && s_appliedRenderScale > 0.0f
            && fabsf(r_renderScale->current.value - s_appliedRenderScale) > 0.001f) ) // a new render resolution
    {
        dx.resizeWindow = 1;
        while ( dx.resizeWindow )
            NET_Sleep(5u);
        Sys_WaitD3DDeviceOKEvent();
    }
}

void __cdecl R_ResizeWindow()
{
    HWND hwnd; // [esp+0h] [ebp-44h]
    DWORD exStyle; // [esp+4h] [ebp-40h]
    unsigned int style; // [esp+8h] [ebp-3Ch]
    GfxWindowParms wndParms; // [esp+Ch] [ebp-38h] BYREF
    tagRECT rc; // [esp+34h] [ebp-10h] BYREF

    Dvar_MakeLatchedValueCurrent((dvar_s*)r_aspectRatio);
    Dvar_MakeLatchedValueCurrent((dvar_s*)r_mode);
    Dvar_MakeLatchedValueCurrent((dvar_s*)r_fullscreen);
    Dvar_MakeLatchedValueCurrent((dvar_s*)r_aaSamples);
    Dvar_MakeLatchedValueCurrent((dvar_s*)r_vsync);
    Dvar_MakeLatchedValueCurrent((dvar_s*)r_fullscreen);
    Dvar_MakeLatchedValueCurrent((dvar_s*)r_displayRefresh);
    Dvar_MakeLatchedValueCurrent((dvar_s*)r_borderless); // borderless
#ifdef BO1Z_HAS_NATIVE_VK
    // the native renderer's exclusive full screen: the desktop mode back before the borderless / windowed window is
    // sized and placed from the monitors (a smaller game mode shifts the other monitors, and the window went to one)
    if ( BO1Vk_Active() && !Dvar_GetBool("r_fullscreen") )
        BO1Vk_LeaveExclusive();
#endif
    R_SetWndParms(&wndParms);
    R_StoreWindowSettings(&wndParms);
    hwnd = dx.windows[0].hwnd;
    if (!dx.windows[0].hwnd
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 2739, 0, "%s", "hwnd"))
    {
        __debugbreak();
    }
    R_SetWndParms(&wndParms);
    dx.windows[0].width = wndParms.displayWidth;
    dx.windows[0].height = wndParms.displayHeight;
    if (wndParms.borderless)
    {
        // borderless: WS_POPUP, no frame, not topmost (HWND_NOTOPMOST below, as the window)
        exStyle = 0;
        style = WS_POPUP;
    }
    else if (wndParms.fullscreen)
    {
        exStyle = 8;
        style = 0x80000000;
    }
    else
    {
        exStyle = 0;
        style = 13107200;
    }
    rc.left = 0;
    rc.right = wndParms.displayWidth;
    rc.top = 0;
    rc.bottom = wndParms.displayHeight;
    if ( wndParms.borderless && s_borderlessWindowW > 0 )
    {
        rc.right = s_borderlessWindowW; // the monitor; the back buffer may be smaller (r_renderScale)
        rc.bottom = s_borderlessWindowH;
    }
    AdjustWindowRectEx(&rc, style, 0, exStyle);
    SetWindowLongA(hwnd, -16, style);
    SetWindowPos(
        hwnd,
        (HWND)(intptr_t)(wndParms.fullscreen - 2),
        wndParms.x,
        wndParms.y,
        rc.right - rc.left,
        rc.bottom - rc.top,
        0x60u);
    s_borderlessWindow = wndParms.borderless; // borderless
    if (wndParms.borderless)
    {
        Com_Printf(
            8,
            "Resizing %i x %i borderless window at (%i, %i)\n",
            wndParms.displayWidth,
            wndParms.displayHeight,
            wndParms.x,
            wndParms.y);
        R_BorderlessLogWindow("resized");
    }
    else if (wndParms.fullscreen)
        Com_Printf(
            8,
            "Resizing %i x %i fullscreen at (%i, %i)\n",
            wndParms.displayWidth,
            wndParms.displayHeight,
            wndParms.x,
            wndParms.y);
    else
        Com_Printf(
            8,
            "Resizing %i x %i window at (%i, %i)\n",
            wndParms.displayWidth,
            wndParms.displayHeight,
            wndParms.x,
            wndParms.y);
}

void __cdecl R_StoreWindowSettings(const GfxWindowParms *wndParms)
{
    const char *unitScaleValue; // eax
    bool v2; // [esp+0h] [ebp-3Ch]
    int monitorHeight; // [esp+2Ch] [ebp-10h]
    int monitorWidth; // [esp+30h] [ebp-Ch]
    int aspectHeight; // [esp+38h] [ebp-4h]

    if ( !r_aspectRatio
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 476, 0, "%s", "r_aspectRatio") )
    {
        __debugbreak();
    }
    vidConfig.sceneWidth = wndParms->sceneWidth;
    vidConfig.sceneHeight = wndParms->sceneHeight;
    vidConfig.displayWidth = wndParms->displayWidth;
    vidConfig.displayHeight = wndParms->displayHeight;
    vidConfig.displayFrequency = wndParms->hz;
    vidConfig.isFullscreen = wndParms->fullscreen;
    switch ( r_aspectRatio->current.integer )
    {
        case 0:
            if ( vidConfig.isFullscreen && dx.adapterNativeIsValid )
            {
                monitorWidth = dx.adapterNativeWidth;
                monitorHeight = dx.adapterNativeHeight;
            }
            else
            {
                monitorWidth = vidConfig.displayWidth;
                monitorHeight = vidConfig.displayHeight;
            }
            // KB decompilation fix (MP and zombies): round, not truncate (SP 0x006b696f: fld; fadd qword [0x009D3F88]; fistp).
            // With auto aspect at 1280x768 / 1600x960 / 800x480 the exe picks 16:10 where the truncation picked 16:9.
            aspectHeight = I_RoundBiasToInt((float)((float)((float)monitorHeight * 16.0) / (float)monitorWidth));
            if ( aspectHeight == 10 )
            {
                vidConfig.aspectRatioWindow = 1.6f;
            }
            else if ( aspectHeight >= 10 )
            {
                vidConfig.aspectRatioWindow = (1.0f + (1.0f / 3.0f));
            }
            else
            {
                //vidConfig.aspectRatioWindow = FLOAT_1_7777778;
                vidConfig.aspectRatioWindow = 1.7777778f;
            }
            break;
        case 1:
            vidConfig.aspectRatioWindow = (1.0f + (1.0f / 3.0f));
            break;
        case 2:
            vidConfig.aspectRatioWindow = 1.6f;
            break;
        case 3:
            vidConfig.aspectRatioWindow = 1.7777778f;
            break;
        default:
            unitScaleValue = va("unhandled case, aspectRatio = %i\n", r_aspectRatio->current.integer);
            if ( !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 521, 1, unitScaleValue) )
                __debugbreak();
            break;
    }
#if defined(BO1Z_HAS_OPENXR)
    // VR: the game's flat screen (menus, loading screens) is shown on a 16:9 panel in the headset, from a square back
    // buffer: its 2D laid out for 16:9 (anamorphic: squeezed into the square, stretched back out on the panel); the
    // eyes take their own fields of view from the headset
    if ( bo1xr::Enabled() )
        vidConfig.aspectRatioWindow = 1.7777778f;
#endif
    if ( !com_wideScreen
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 537, 0, "%s", "com_wideScreen") )
    {
        __debugbreak();
    }
    if ( vidConfig.aspectRatioWindow == 1.3333334 )
        Dvar_SetBool((dvar_s *)com_wideScreen, 0);
    else
        Dvar_SetBool((dvar_s *)com_wideScreen, 1);
    vidConfig.aspectRatioScenePixel = (double)vidConfig.sceneHeight
                                                                    * vidConfig.aspectRatioWindow
                                                                    / (double)vidConfig.sceneWidth;
    if ( vidConfig.isFullscreen )
        vidConfig.aspectRatioDisplayPixel = (float)((float)dx.adapterFullscreenHeight * vidConfig.aspectRatioWindow)
                                                                            / (float)dx.adapterFullscreenWidth;
    else
        vidConfig.aspectRatioDisplayPixel = 1.0f;
    vidConfig.isToolMode = 0;
    v2 = r_reflectionProbeGenerate && r_reflectionProbeGenerate->current.enabled;
    vidConfig.isToolMode = v2;
}

void __cdecl R_SetWndParms(GfxWindowParms *wndParms)
{
    const char *resolutionString; // [esp+0h] [ebp-Ch]
    int refreshRate; // [esp+4h] [ebp-8h] BYREF
    const char *refreshRateString; // [esp+8h] [ebp-4h]

    wndParms->fullscreen = Dvar_GetBool("r_fullscreen");
    if ( Sys_IsHeadlessClient() ) // zombies: a headless client never goes fullscreen (that changes the display mode)
        wndParms->fullscreen = 0;
#ifdef __APPLE__
    // macOS: the D3D device is always windowed. DXVK's exclusive full screen changes the NSWindow from the render thread,
    // which AppKit aborts on; full screen is the SDL window's own (desktop) full screen, set on the main thread
    // (Lin_FullscreenFrame).
    wndParms->fullscreen = 0;
#endif
    // borderless: r_fullscreen 0 + r_borderless 1 - the monitor's rect; r_mode, r_customMode and the clamp below are unused
    wndParms->borderless = !wndParms->fullscreen && r_borderless && r_borderless->current.enabled;
    if ( wndParms->borderless )
    {
        R_BorderlessSetWndParms(wndParms);
        return;
    }
    if ( wndParms->fullscreen && s_modeBeforeBorderless >= 0 )
    {
        if ( r_mode->current.integer == s_modeSyncedTo ) // not changed since borderless set it
        {
            Dvar_SetInt((dvar_s *)r_mode, s_modeBeforeBorderless);
            Com_Printf(8, "full screen: r_mode %s again (as before borderless)\n", Dvar_EnumToString(r_mode));
        }
        s_modeBeforeBorderless = s_modeSyncedTo = -1;
    }
    if ( wndParms->fullscreen || !R_SetCustomResolution(wndParms) )
    {
        resolutionString = Dvar_EnumToString(r_mode);
        sscanf(resolutionString, "%ix%i", &wndParms->displayWidth, &wndParms->displayHeight);
    }
    // zombies HARNESS ONLY: no monitor clamp for the headless client (see R_SetCustomResolution).
    if ( !wndParms->fullscreen && !Sys_IsHeadlessClient() )
    {
        if ( !dx.adapterNativeIsValid )
            dx.adapterNativeIsValid = R_GetMonitorDimensions(&dx.adapterNativeWidth, &dx.adapterNativeHeight);
        if ( wndParms->displayWidth > dx.adapterNativeWidth || wndParms->displayHeight > dx.adapterNativeHeight )
        {
            wndParms->displayWidth = dx.adapterNativeWidth;
            wndParms->displayHeight = dx.adapterNativeHeight;
        }
    }
#if defined(BO1Z_HAS_OPENXR)
    if ( bo1xr::Enabled() )
    {
        // VR: each eye is drawn at this size (square, as the headset's views are), whatever the desktop's: the window
        // isn't what's seen
        static const dvar_t *s_eye = _Dvar_RegisterInt("vr_eyeSize", 1216, 640, 4096, 1u,
                                                       "VR: the size each eye is drawn at (pixels, square)");
        wndParms->displayWidth = wndParms->displayHeight = s_eye->current.integer & ~1;
    }
#endif
    wndParms->sceneWidth = wndParms->displayWidth;
    wndParms->sceneHeight = wndParms->displayHeight;
    R_ApplySceneScale(wndParms);
    if ( wndParms->fullscreen )
    {
        refreshRateString = Dvar_EnumToString(r_displayRefresh);
        sscanf(refreshRateString, "%i Hz", &refreshRate);
        // the launcher's Refresh Rate "Match Display" (the default): the rate the display already runs at
        {
            extern int R_DesktopRefreshHz();
            const int desktopHz = R_DesktopRefreshHz();
            if ( Dvar_GetBool("bo1_refreshAuto") && desktopHz > 1 )
                refreshRate = desktopHz;
        }
        wndParms->hz = R_ClosestRefreshRateForMode(wndParms->displayWidth, wndParms->displayHeight, refreshRate);
    }
    else
    {
        wndParms->hz = 60;
    }
    wndParms->x = Dvar_GetInt("vid_xpos");
    wndParms->y = Dvar_GetInt("vid_ypos");
    wndParms->hwnd = 0;
    wndParms->aaSamples = r_aaSamples->current.integer;
}

// the refresh rate the primary display runs at now (0: unknown)
int R_DesktopRefreshHz()
{
#ifdef _WIN32
    DEVMODEA dm = {};
    dm.dmSize = sizeof(dm);
    if ( EnumDisplaySettingsA(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1 )
        return (int)dm.dmDisplayFrequency;
#else
    if ( const SDL_DisplayMode *sdm = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay()) )
        return (int)(sdm->refresh_rate + 0.5f);
#endif
    return 0;
}

int __cdecl R_ClosestRefreshRateForMode(unsigned int width, unsigned int height, int refreshRate)
{
    const char *v4; // eax
    int top; // [esp+0h] [ebp-10h]
    int bot; // [esp+4h] [ebp-Ch]
    int comparison; // [esp+8h] [ebp-8h]
    int mid; // [esp+Ch] [ebp-4h]

    bot = 0;
    top = dx.displayModeCount - 1;
    while ( bot <= top )
    {
        mid = (bot + top) / 2;
        comparison = (int)(dx.displayModes[mid].Width - width);
        if ( !comparison )
        {
            comparison = (int)(dx.displayModes[mid].Height - height);
            if ( !comparison )
            {
                comparison = (int)(dx.displayModes[mid].RefreshRate - refreshRate);
                if ( !comparison )
                    return refreshRate;
            }
        }
        if ( comparison >= 0 )
            top = mid - 1;
        else
            bot = mid + 1;
    }
    if ( top < 0
        && !Assert_MyHandler(
                    "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                    2327,
                    0,
                    "%s\n\t(top) = %i",
                    "(top >= 0)",
                    top) )
    {
        __debugbreak();
    }
    if ( top != bot - 1
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 2328, 0, "%s", "top == bot - 1") )
    {
        __debugbreak();
    }
    if ( dx.displayModes[top].Width == width && dx.displayModes[top].Height == height )
        return dx.displayModes[top].RefreshRate;
    if ( dx.displayModes[bot].Width != width || dx.displayModes[bot].Height != height )
    {
        v4 = va(
                     "%i = (%i %i), %i = (%i %i), want (%i %i)",
                     top,
                     dx.displayModes[top].Width,
                     dx.displayModes[bot].Height,
                     bot,
                     dx.displayModes[bot].Width,
                     dx.displayModes[bot].Height,
                     width,
                     height);
        if ( !Assert_MyHandler(
                        "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                        2331,
                        0,
                        "%s\n\t%s",
                        "dx.displayModes[bot].Width == width && dx.displayModes[bot].Height == height",
                        v4) )
            __debugbreak();
    }
    return dx.displayModes[bot].RefreshRate;
}

bool __cdecl R_SetCustomResolution(GfxWindowParms *wndParms)
{
    int monitorHeight; // [esp+0h] [ebp-8h] BYREF
    int monitorWidth; // [esp+4h] [ebp-4h] BYREF

    if ( sscanf(r_customMode->current.string, "%ix%i", &wndParms->displayWidth, &wndParms->displayHeight) != 2 )
        return 0;
    // zombies HARNESS ONLY: the headless client draws on a private desktop and only reads its back buffer, so it
    // may use a mode larger than this PC's monitor (x6 c31: HUD screenshots at 3840x2160). Normal runs keep
    // the retail monitor check.
    if ( Sys_IsHeadlessClient() )
        return 1;
    return !R_GetMonitorDimensions(&monitorWidth, &monitorHeight)
            || wndParms->displayWidth <= monitorWidth && wndParms->displayHeight <= monitorHeight;
}

void __cdecl R_AllocateMinimalResources()
{
    g_allocateMinimalResources = 1;
}

void __cdecl R_SetIsMultiplayer(bool isMp)
{
    r_glob.isMultiplayer = isMp;
}

void __cdecl R_InitThreads()
{
    if ( r_glob.isRenderingRemoteUpdate
        && !Assert_MyHandler(
                    "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                    3198,
                    0,
                    "%s",
                    "!r_glob.isRenderingRemoteUpdate") )
    {
        __debugbreak();
    }
    Com_Printf(8, "Trying SMP acceleration...\n");
    R_InitRenderThread();
    R_InitWorkerThreads();
    Com_Printf(8, "...succeeded.\n");
}

void __cdecl R_Init()
{

    Com_Printf(8, "----- R_Init -----\n");
    r_glob.remoteScreenLastSceneResolveTarget = 0;
    Swap_Init();
    R_Register();
    R_InitGlobalStructs();
    R_InitDrawMethod();
    R_InitGraphicsApi();
    RB_RegisterBackendAssets();
    R_InitWater();
    dx.sunSpriteSamples = RB_CalcSunSpriteSamples();
    Com_Printf(8, "Sun sprite occlusion query: %u samples\n", dx.sunSpriteSamples);
    if ( !dx.sunSpriteSamples )
    {
        Com_Printf(8, "Sun sprite occlusion query calibration failed; reverting to low-quality sun visibility test");
        RB_FreeSunSpriteQueries();
    }
}

// The renderer choices players see are Vulkan (native) and Direct3D 9. The D3D9 + Vulkan presenter mode is retired
// (native runs XeSS / FSR itself): a saved "vulkan" becomes native. A saved DXVK choice from the old menus becomes native
// once; DXVK stays reachable from the console (r_backend dxvk) and as native's automatic fallback.
// Windows only: elsewhere the menus never offered these, and Mac / Linux read "DXVK active" from r_backend itself
static void R_RetireBackends()
{
#if defined(_WIN32) && !defined(BO1Z_METAL)
    if ( !r_backend )
        return;
    const dvar_s *rev = Dvar_FindVar("r_backendRev");
    const int be = r_backend->current.integer;
    if ( be == 1 || ( be == 2 && rev && rev->current.integer < 1 ) )
    {
        Com_Printf(8, "r_backend %s: now the native Vulkan renderer\n", be == 1 ? "vulkan (retired)" : "dxvk (from the old menu)");
        Dvar_SetIntByName("r_backend", 3);
    }
    if ( rev && rev->current.integer < 1 )
        Dvar_SetIntByName("r_backendRev", 1);
#endif
#ifdef __ANDROID__
    // configs saved before the mobile defaults: the depth prepass off (see r_dvars.cpp)
    const dvar_s *mrev = Dvar_FindVar("r_mobileRev");
    if ( mrev && mrev->current.integer < 1 )
    {
        Dvar_SetBoolByName("r_depthPrepass", false);
        Dvar_SetIntByName("r_mobileRev", 1);
    }
#endif
}

void R_InitGraphicsApi()
{
    GfxWindowParms wndParms; // [esp+4h] [ebp-28h] BYREF

    iassert((dx.device != NULL) == (dx.d3d9 != NULL));

    if ( !dx.device )
        R_RetireBackends();

    if ( dx.device )
    {
        R_InitSystems();
    }
    else
    {
        // borderless: DPI aware before the adapter / monitor choice and the window. The native Vulkan renderer's
        // exclusive full screen too: it sets the display mode itself, and a DPI-unaware window there would be a quarter
        // of a 4K monitor at 200% scaling, stretched
        if ( R_BorderlessWanted()
             || ( r_backend && r_backend->current.integer == 3 && Dvar_GetBool("r_fullscreen") && !Sys_IsHeadlessClient() ) )
            R_BorderlessMakeDpiAware();
        R_PreCreateWindow();
        while ( 1 )
        {
            R_SetWndParms(&wndParms);
            if ( R_CreateGameWindow(&wndParms) )
                break;
            if ( !R_ReduceWindowSettings() )
                R_FatalInitError("Couldn't initialize renderer");
        }
    }
}

void R_InitSystems()
{
    R_InitImages();
    Material_Init();
    R_InitFonts();
    R_InitLoadWater();
    R_InitLightDefs();
    R_ClearFogs();
    R_InitWind();
    R_InitWaterSimulation();
    R_InitDebug();
    rg.registered = 1;
}

char __cdecl R_PreCreateWindow()
{
    _D3DADAPTER_IDENTIFIER9 adapterId; // [esp+4h] [ebp-458h] BYREF

    if ( dx.d3d9 )
    {
        if ( !Assert_MyHandler(
                        "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                        1774,
                        1,
                        "D3D re-initialized before being shutdown") )
            __debugbreak();
    }
    else
    {
        Com_Printf(8, "Getting Direct3D 9 interface...\n");
        if ( Sys_IsHeadlessClient() )
        {
            // zombies: a headless client's window is on a desktop that is never the input desktop. Plain Direct3D 9
            // refuses that desktop (GetDeviceCaps D3DERR_NOTAVAILABLE, CreateDevice D3DERR_INVALIDCALL); Direct3D 9Ex
            // renders there and Present returns S_PRESENT_OCCLUDED (MEASURED with build\probe\d3dprobe.cpp, notes/x5-client-report.md).
            // 9Ex has no managed pool: r_image.cpp makes those textures dynamic default-pool ones in this mode.
            IDirect3D9Ex *d3d9ex = NULL;
            HRESULT hrEx = Direct3DCreate9Ex(D3D_SDK_VERSION, &d3d9ex);
            if ( hrEx < 0 )
                Com_Printf(8, "bo1_headless_client: Direct3DCreate9Ex failed: %s (0x%08x)\n", R_ErrorDescription(hrEx), hrEx);
            dx.d3d9 = d3d9ex;
        }
        else
        {
#ifdef BO1Z_METAL
            // BO1_RENDERER=metal: the native Metal renderer (src/metal); otherwise / on failure DXVK + MoltenVK
            if ( BO1Metal_Wanted() )
                dx.d3d9 = BO1Metal_Create9();
            if ( !dx.d3d9 )
#endif
#if !defined(_WIN32) && defined(BO1Z_HAS_NATIVE_VK)
            // Linux / Android: r_backend native is the game's own Vulkan renderer; otherwise (or without a Vulkan 1.3
            // device) DXVK-Native, which the game links
            {
                if ( r_backend && r_backend->current.integer == 3 )
                {
                    dx.d3d9 = BO1Vk_Create9();
                    if ( dx.d3d9 )
                        Com_Printf(8, "Renderer: Vulkan (native)\n");
                    else
                        Com_PrintWarning(8, "r_backend native: no Vulkan 1.3 device with push descriptors; using DXVK\n");
                }
            }
            if ( !dx.d3d9 )
#endif
#if defined(_WIN32) && !defined(BO1Z_METAL)
#ifdef BO1Z_HAS_NATIVE_VK
            // r_backend native: the game's own Vulkan renderer (src/vulkan); without a Vulkan 1.3 GPU, DXVK
            if ( r_backend && r_backend->current.integer == 3 )
            {
                if ( r_gpuDevice )
                    Dvar_MakeLatchedValueCurrent((dvar_s*)r_gpuDevice);
                const char *gpu = r_gpuDevice && r_gpuDevice->current.string ? r_gpuDevice->current.string : "";
                SetEnvironmentVariableA("DXVK_FILTER_DEVICE_NAME", gpu[0] && _stricmp(gpu, "auto") ? gpu : nullptr);
                dx.d3d9 = BO1Vk_Create9();
                if ( dx.d3d9 )
                    Com_Printf(8, "Renderer: Vulkan (native)\n");
                else
                    Com_PrintWarning(8, "r_backend native: no Vulkan 1.3 device with push descriptors; using DXVK\n");
            }
            if ( !dx.d3d9 && r_backend && r_backend->current.integer >= 2 )
#else
            // r_backend dxvk: the whole renderer on Vulkan through DXVK's Direct3D 9 (dxvk\d3d9.dll next to the game)
            if ( r_backend && r_backend->current.integer >= 2 )
#endif
                dx.d3d9 = R_CreateDxvk();
            if ( !dx.d3d9 )
#endif
            dx.d3d9 = Direct3DCreate9(0x20u);
        }
        if ( !dx.d3d9 )
        {
            Com_Printf(8, "Direct3D 9 failed to initialize\n");
            return 0;
        }
    }
    dx.adapterIndex = R_ChooseAdapter();
    R_StoreDirect3DCaps(dx.adapterIndex);
    R_EnumDisplayModes(dx.adapterIndex);
    dx.nvInitialized = 0;
    if ( !dx.d3d9->GetAdapterIdentifier(dx.adapterIndex, 0, &adapterId) )
    {
        dx.vendorId = adapterId.VendorId;
        if ( adapterId.VendorId == 4318 )
            dx.nvInitialized = NvAPI_Initialize() == 0;
    }
    return 1;
}

#if defined(_WIN32) && !defined(BO1Z_METAL)
// the game's own Vulkan layer (bo1z_vklayer.dll, next to the game): it adds the device features Intel XeSS needs to the
// device DXVK makes. Turned on for this process only, through the Vulkan loader's environment variables and a manifest
// written into dxvk\ (the layer's path in it is this folder's)
static void R_EnableDxvkLayer(const std::wstring &dir)
{
    const std::wstring dll = dir + L"bo1z_vklayer.dll";
    if ( GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES )
        return;
    std::string path;
    for ( wchar_t c : dll )
    {
        if ( c == L'\\' )
            path += "\\\\";
        else if ( c < 0x80 )
            path += (char)c;
        else
        {
            char utf8[8] = {};
            const int n = WideCharToMultiByte(CP_UTF8, 0, &c, 1, utf8, sizeof(utf8), nullptr, nullptr);
            path.append(utf8, n > 0 ? n : 0);
        }
    }
    const std::string json = "{\n  \"file_format_version\": \"1.2.0\",\n  \"layer\": {\n"
                             "    \"name\": \"VK_LAYER_BOZPORTABLE_xess\",\n    \"type\": \"GLOBAL\",\n"
                             "    \"library_path\": \"" + path + "\",\n    \"api_version\": \"1.3.0\",\n"
                             "    \"implementation_version\": \"1\",\n"
                             "    \"description\": \"BOZportable: Intel XeSS's device features on DXVK's Vulkan device\"\n  }\n}\n";
    const std::wstring layerDir = dir + L"dxvk";
    const std::wstring manifest = layerDir + L"\\bo1z_vklayer.json";
    HANDLE f = CreateFileW(manifest.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if ( f == INVALID_HANDLE_VALUE )
        return;
    DWORD written = 0;
    WriteFile(f, json.data(), (DWORD)json.size(), &written, nullptr);
    CloseHandle(f);
    SetEnvironmentVariableW(L"VK_ADD_LAYER_PATH", layerDir.c_str());
    wchar_t existing[1024] = {};
    std::wstring layers = L"VK_LAYER_BOZPORTABLE_xess";
    if ( GetEnvironmentVariableW(L"VK_INSTANCE_LAYERS", existing, 1024) && existing[0] )
        layers = std::wstring(existing) + L";" + layers;
    SetEnvironmentVariableW(L"VK_INSTANCE_LAYERS", layers.c_str());
}

static HMODULE s_dxvk; // dxvk\d3d9.dll once loaded
static bool s_dxvkInUse; // the device runs on DXVK (r_backend dxvk, or native handing over for an upscaler)

bool R_DxvkActive()
{
#ifdef BO1Z_HAS_NATIVE_VK
    // the native renderer answers DXVK's interop interfaces too: the upscalers and the 3D-only render scale run on it
    if ( BO1Vk_Active() )
        return true;
#endif
    return s_dxvkInUse;
}

// an export of the loaded DXVK (the BOZportable build's BO1Dxvk_* functions); null without DXVK or with the official one
void *BO1_DxvkProc(const char *name)
{
#ifdef BO1Z_HAS_NATIVE_VK
    if ( BO1Vk_Active() )
        return BO1Vk_Proc(name); // the native renderer answers the same questions
#endif
    return s_dxvk ? (void *)GetProcAddress(s_dxvk, name) : nullptr;
}

// DXVK's Direct3D 9 (Vulkan), loaded from the game folder's dxvk\ subfolder; null (Windows' Direct3D 9 is used) when
// it is missing or has no Vulkan device to run on
IDirect3D9 *R_CreateDxvk()
{
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir = exe;
    dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);
    if ( !s_dxvk )
    {
        // its log goes to main\ (not next to the game), errors and warnings only
        const std::wstring logDir = dir + L"main";
        SetEnvironmentVariableW(L"DXVK_LOG_PATH", logDir.c_str());
        if ( !GetEnvironmentVariableW(L"DXVK_LOG_LEVEL", nullptr, 0) )
            SetEnvironmentVariableW(L"DXVK_LOG_LEVEL", L"warn");
        // keep DXVK's shader state cache inside the portable folder (<exe>\cache)
        if ( !GetEnvironmentVariableW(L"DXVK_STATE_CACHE_PATH", nullptr, 0) )
        {
            const std::wstring cacheDir = dir + L"cache";
            CreateDirectoryW(cacheDir.c_str(), nullptr);
            SetEnvironmentVariableW(L"DXVK_STATE_CACHE_PATH", cacheDir.c_str());
        }
        // the upscaler works on DXVK's Vulkan images directly (r_dxvk_upscale.cpp): DXVK must not move them to other
        // memory behind its back (memory defragmentation)
        {
            wchar_t cfg[2048] = {};
            std::wstring config = L"dxvk.enableMemoryDefrag = False";
            const bool hasCfg = GetEnvironmentVariableW(L"DXVK_CONFIG", cfg, 2048) && cfg[0];
            if ( !hasCfg || !wcsstr(cfg, L"numCompilerThreads") )
                config += L";dxvk.numCompilerThreads = 4";
            if ( hasCfg )
                config = std::wstring(cfg) + L";" + config;
            SetEnvironmentVariableW(L"DXVK_CONFIG", config.c_str());
        }
        // preferred GPU filter for DXVK (dGPU / iGPU selection)
        if ( r_gpuDevice )
            Dvar_MakeLatchedValueCurrent((dvar_s*)r_gpuDevice);
        if ( r_gpuDevice && r_gpuDevice->current.string && r_gpuDevice->current.string[0]
             && _stricmp(r_gpuDevice->current.string, "auto") != 0 )
        {
            SetEnvironmentVariableA("DXVK_FILTER_DEVICE_NAME", r_gpuDevice->current.string);
        }
        else
        {
            SetEnvironmentVariableA("DXVK_FILTER_DEVICE_NAME", nullptr);
        }
        R_EnableDxvkLayer(dir);
        s_dxvk = LoadLibraryExW((dir + L"dxvk\\d3d9.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    }
    if ( !s_dxvk )
    {
        Com_PrintWarning(8, "r_backend dxvk: dxvk\\d3d9.dll is missing (rebuild the game); using Direct3D 9\n");
        return nullptr;
    }
    typedef IDirect3D9 *(WINAPI * CreateFn)(UINT);
    CreateFn create = (CreateFn)GetProcAddress(s_dxvk, "Direct3DCreate9");
    IDirect3D9 *d3d = create ? create(D3D_SDK_VERSION) : nullptr;
    s_dxvkInUse = d3d != nullptr;
    if ( d3d )
    {
        Com_Printf(8, "Renderer: Vulkan (DXVK Direct3D 9)\n");
        Com_Printf(8, "DXVK: %s\n", GetProcAddress(s_dxvk, "BO1Dxvk_SetParallelWarm")
                                         ? "BOZportable build (shaders can compile in the background, r_asyncShaders)"
                                         : "official build (shaders compile when first drawn)");
    }
    else
        Com_PrintWarning(8, "r_backend dxvk: DXVK found no Vulkan device; using Direct3D 9\n");
    return d3d;
}
#endif
#if !(defined(_WIN32) && !defined(BO1Z_METAL))
bool R_DxvkActive()
{
    return r_backend && r_backend->current.integer == 2;
}
#endif

void __cdecl R_StoreDirect3DCaps(unsigned int adapterIndex)
{
    unsigned int MaxUserClipPlanes; // [esp+0h] [ebp-138h]
    unsigned int MaxTextureHeight; // [esp+4h] [ebp-134h]
    _D3DCAPS9 caps; // [esp+8h] [ebp-130h] BYREF

    R_GetDirect3DCaps(adapterIndex, &caps);
    R_PickRenderer(&caps);
    if ( (int)caps.MaxTextureHeight < (int)caps.MaxTextureWidth )
        MaxTextureHeight = caps.MaxTextureHeight;
    else
        MaxTextureHeight = caps.MaxTextureWidth;
    vidConfig.maxTextureSize = MaxTextureHeight;
    vidConfig.maxTextureMaps = 16;
    vidConfig.deviceSupportsGamma = (caps.Caps2 & 0x20000) != 0;
    if ( Sys_IsHeadlessClient() ) // zombies: a headless client never sets a gamma ramp (it belongs to the user's display)
        vidConfig.deviceSupportsGamma = 0;
    if ( (int)caps.MaxUserClipPlanes < 6 )
        MaxUserClipPlanes = caps.MaxUserClipPlanes;
    else
        MaxUserClipPlanes = 6;
    gfxMetrics.maxClipPlanes = MaxUserClipPlanes;
    gfxMetrics.hasAnisotropicMinFilter = (caps.TextureFilterCaps & 0x400) != 0;
    gfxMetrics.hasAnisotropicMagFilter = (caps.TextureFilterCaps & 0x4000000) != 0;
    gfxMetrics.maxAnisotropy = caps.MaxAnisotropy;
    gfxMetrics.slopeScaleDepthBias = (caps.RasterCaps & 0x2000000) != 0;
    gfxMetrics.canMipCubemaps = (caps.TextureCaps & 0x10000) != 0;
    gfxMetrics.hasTransparencyMsaa = R_CheckTransparencyMsaa(adapterIndex);
    R_SetShadowmapFormats_DX(adapterIndex);
}

void __cdecl R_GetDirect3DCaps(unsigned int adapterIndex, _D3DCAPS9 *caps)
{
    const char *v2; // eax
    const char *v3; // eax
    int hr; // [esp+0h] [ebp-8h]
    int attempt; // [esp+4h] [ebp-4h]

    if ( !dx.d3d9 && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 606, 0, "%s", "dx.d3d9") )
        __debugbreak();
    attempt = 0;
    while ( 1 )
    {
        hr = dx.d3d9->GetDeviceCaps(adapterIndex, D3DDEVTYPE_HAL, caps);
        if ( hr >= 0 )
            break;
        Sleep(0x64u);
        if ( ++attempt == 20 )
        {
            v2 = R_ErrorDescription(hr);
            v3 = va("GetDeviceCaps failed: %s", v2);
            R_FatalInitError(v3);
        }
    }
}

void __cdecl R_PickRenderer(_D3DCAPS9 *caps)
{
    Com_Printf(
        8,
        "Pixel shader version is %i.%i\n",
        BYTE1(caps->PixelShaderVersion),
        (unsigned __int8)caps->PixelShaderVersion);
    Com_Printf(
        8,
        "Vertex shader version is %i.%i\n",
        BYTE1(caps->VertexShaderVersion),
        (unsigned __int8)caps->VertexShaderVersion);
    R_CheckDxCaps(caps);
}

bool __cdecl R_CheckTransparencyMsaa(unsigned int adapterIndex)
{
    return r_aaSamples->current.integer != 1
            && dx.d3d9->CheckDeviceFormat(
                     adapterIndex,
                     D3DDEVTYPE_HAL,
                     D3DFMT_X8R8G8B8,
                     0,
                     D3DRTYPE_SURFACE,
                     (_D3DFORMAT)1094800211) == 0;
}

void __cdecl R_SetShadowmapFormats_DX(unsigned int adapterIndex)
{
    _D3DFORMAT colorFormat; // [esp+0h] [ebp-30h]
    unsigned int formatIndex; // [esp+8h] [ebp-28h]
    _D3DFORMAT depthFormat; // [esp+Ch] [ebp-24h]
    _D3DFORMAT formats[4][2]; // [esp+10h] [ebp-20h]

    *(_QWORD *)&formats[0][0] = 0x170000004BLL;
    *(_QWORD *)&formats[1][0] = 0x170000004BLL;
    *(_QWORD *)&formats[2][0] = 0x160000004BLL;
    *(_QWORD *)&formats[3][0] = 0x150000004BLL;

    if ( NV_UseShadowNullColorRenderTarget() )
        formats[0][0] = (_D3DFORMAT)1280070990;

    for ( formatIndex = 0; formatIndex < 4; ++formatIndex )
    {
        depthFormat = formats[formatIndex][0];
        colorFormat = formats[formatIndex][1];
        if ( (!NV_UseShadowNullColorRenderTarget()
             || colorFormat != 1280070990
             || !(dx.d3d9->CheckDeviceFormat(adapterIndex, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, 1, (D3DRESOURCETYPE)1, (D3DFORMAT)1280070990))
            && !dx.d3d9->CheckDepthStencilMatch(
                        adapterIndex,
                        D3DDEVTYPE_HAL,
                        D3DFMT_X8R8G8B8,
                        colorFormat,
                        depthFormat)
            && !dx.d3d9->CheckDeviceFormat(
                        adapterIndex,
                        D3DDEVTYPE_HAL,
                        D3DFMT_X8R8G8B8,
                        2u,
                        D3DRTYPE_TEXTURE,
                        depthFormat) ))
        {
            gfxMetrics.shadowmapFormatPrimary = depthFormat;
            gfxMetrics.shadowmapFormatSecondary = colorFormat;
            gfxMetrics.shadowmapBuildTechType = 2;
            gfxMetrics.hasHardwareShadowmap = 1;
            gfxMetrics.shadowmapSamplerState = 98;
            Dvar_SetBoolByName("ui_showShadowOptions", 1);
            return;
        }
    }
    gfxMetrics.shadowmapFormatPrimary = D3DFMT_R32F;
    gfxMetrics.shadowmapFormatSecondary = D3DFMT_D24X8;
    gfxMetrics.shadowmapBuildTechType = 3;
    gfxMetrics.hasHardwareShadowmap = 0;
    gfxMetrics.shadowmapSamplerState = 97;
    Dvar_SetBool((dvar_s *)sm_enable, 0);
    Dvar_SetBoolByName("ui_showShadowOptions", 0);
}

void __cdecl R_EnumDisplayModes(unsigned int adapterIndex)
{
    const char *unitScaleValue; // eax
    int v2; // eax
    int v3; // eax
    int refreshRateCount; // [esp+0h] [ebp-C30h]
    int resolutionCount; // [esp+4h] [ebp-C2Ch]
    int availableResolutions[256][2]; // [esp+8h] [ebp-C28h] BYREF
    HRESULT hr; // [esp+80Ch] [ebp-424h]
    unsigned int modeCountReported; // [esp+810h] [ebp-420h]
    unsigned int modeIndex; // [esp+814h] [ebp-41Ch]
    int resolutionIndex; // [esp+818h] [ebp-418h]
    int defaultRefreshRateIndex; // [esp+81Ch] [ebp-414h]
    int availableRefreshRates[257]; // [esp+820h] [ebp-410h] BYREF
    char *modeText; // [esp+C24h] [ebp-Ch]
    int refreshRateIndex; // [esp+C28h] [ebp-8h]
    int defaultResolutionIndex; // [esp+C2Ch] [ebp-4h]

    modeCountReported = dx.d3d9->GetAdapterModeCount(adapterIndex, D3DFMT_X8R8G8B8);
    dx.displayModeCount = 0;
    for ( modeIndex = 0; modeIndex < modeCountReported && dx.displayModeCount < 0x100; ++modeIndex )
    {
        hr = dx.d3d9->EnumAdapterModes(
                     adapterIndex,
                     D3DFMT_X8R8G8B8,
                     modeIndex,
                     &dx.displayModes[dx.displayModeCount]);
        if ( hr >= 0 )
        {
            if ( !dx.displayModes[dx.displayModeCount].RefreshRate )
                dx.displayModes[dx.displayModeCount].RefreshRate = 60;
            ++dx.displayModeCount;
        }
    }
    qsort(dx.displayModes, dx.displayModeCount, 0x10u, (int (__cdecl *)(const void *, const void *))R_CompareDisplayModes);
    resolutionCount = 0;
    refreshRateCount = 0;
    for ( modeIndex = 0; modeIndex < dx.displayModeCount; ++modeIndex )
    {
        resolutionCount = R_AddValidResolution(
                                                dx.displayModes[modeIndex].Width,
                                                dx.displayModes[modeIndex].Height,
                                                resolutionCount,
                                                availableResolutions);
        refreshRateCount = R_AddValidRefreshRate(
                                                 dx.displayModes[modeIndex].RefreshRate,
                                                 refreshRateCount,
                                                 availableRefreshRates);
    }
    modeText = dx.modeText;
    if ( !resolutionCount )
    {
        unitScaleValue = va("No valid resolutions of %i x %i or above found", 800, 600);
        R_FatalInitError(unitScaleValue);
    }
    defaultResolutionIndex = 0;
    for ( resolutionIndex = 0; resolutionIndex < resolutionCount; ++resolutionIndex )
    {
        dx.resolutionNameTable[resolutionIndex] = modeText;
        v2 = sprintf(modeText, "%ix%i", availableResolutions[resolutionIndex][0], availableResolutions[resolutionIndex][1]);
        modeText += v2 + 1;
        if ( availableResolutions[defaultResolutionIndex][0] < 640 || availableResolutions[defaultResolutionIndex][1] < 480 )
            defaultResolutionIndex = resolutionIndex;
    }
    dx.resolutionNameTable[resolutionIndex] = 0;
#ifdef __ANDROID__
    // Android: the panel's own resolution (the largest mode; the window is always the full screen)
    defaultResolutionIndex = resolutionCount - 1;
#endif
#ifdef __APPLE__
    // macOS: the modes are display pixels. Default to the largest that leaves room for the menu bar and
    // the Dock (Lin_CreateWindow sizes the window in points so its Retina drawable is exactly this size).
    if ( resolutionCount > 1 )
    {
        const int maxW = availableResolutions[resolutionCount - 1][0];
        const int maxH = availableResolutions[resolutionCount - 1][1];
        for ( int k = 0; k < resolutionCount; ++k )
        {
            if ( availableResolutions[k][0] <= maxW * 85 / 100 && availableResolutions[k][1] <= maxH * 85 / 100 )
                defaultResolutionIndex = k;
        }
        Com_Printf(8, "macOS: %d window sizes, largest %dx%d, default %s\n", resolutionCount, maxW, maxH,
                   (const char *)dx.resolutionNameTable[defaultResolutionIndex]);
    }
#endif
    // x64: dvar enum tables are native string arrays; dx keeps the retail-layout copy
    static const char *s_resolutionNames[257];
    for ( int k = 0; k <= resolutionIndex; ++k )
        s_resolutionNames[k] = dx.resolutionNameTable[k];
    r_mode = _Dvar_RegisterEnum(
                         "r_mode",
                         s_resolutionNames,
                         defaultResolutionIndex,
                         0x21u,
                         "Direct X resolution mode");
    qsort(availableRefreshRates, refreshRateCount, 4u, (int (__cdecl *)(const void *, const void *))R_CompareRefreshRates);
    defaultRefreshRateIndex = 0;
    for ( refreshRateIndex = 0; refreshRateIndex < refreshRateCount; ++refreshRateIndex )
    {
        dx.refreshRateNameTable[refreshRateIndex] = modeText;
        v3 = sprintf(modeText, "%i Hz", availableRefreshRates[refreshRateIndex]);
        modeText += v3 + 1;
        if ( availableRefreshRates[defaultRefreshRateIndex] < 60 )
            defaultRefreshRateIndex = refreshRateIndex;
    }
    dx.refreshRateNameTable[refreshRateIndex] = 0;
    // BOZportable: the default is the rate the display already runs at (retail took the first one >= 60 Hz, so a
    // 120 / 144 Hz display went to 60 Hz in fullscreen and VSync held the game at 60 fps)
    {
        extern int R_DesktopRefreshHz();
        const int desktopHz = R_DesktopRefreshHz();
        if ( desktopHz > 1 && refreshRateCount > 0 )
        {
            int best = defaultRefreshRateIndex;
            for ( int k = 0; k < refreshRateCount; ++k )
                if ( abs(availableRefreshRates[k] - desktopHz) < abs(availableRefreshRates[best] - desktopHz) )
                    best = k;
            defaultRefreshRateIndex = best;
            Com_Printf(8, "display: %d Hz, default refresh rate %d Hz\n", desktopHz, availableRefreshRates[best]);
        }
    }
    static const char *s_refreshRateNames[257];
    for ( int k = 0; k <= refreshRateIndex; ++k )
        s_refreshRateNames[k] = dx.refreshRateNameTable[k];
    r_displayRefresh = _Dvar_RegisterEnum(
                                             "r_displayRefresh",
                                             s_refreshRateNames,
                                             defaultRefreshRateIndex,
                                             0x221u,
                                             "Refresh rate");
}

int __cdecl R_CompareDisplayModes(unsigned int *e0, unsigned int *e1)
{
    int delta; // [esp+0h] [ebp-Ch]

    delta = *e0 - *e1;
    if ( *e0 == *e1 )
    {
        delta = e0[1] - e1[1];
        if ( !delta )
            return e0[2] - e1[2];
    }
    return delta;
}

int __cdecl R_AddValidRefreshRate(int refreshRate, int rateCount, int *availableRefreshRates)
{
    int rateIndex; // [esp+4h] [ebp-4h]
    int rateIndexa; // [esp+4h] [ebp-4h]

    for ( rateIndex = 0; rateIndex < rateCount; ++rateIndex )
    {
        if ( availableRefreshRates[rateIndex] == refreshRate )
            return rateCount;
    }
    for ( rateIndexa = rateCount; rateIndexa > 0 && availableRefreshRates[rateIndexa - 1] > refreshRate; --rateIndexa )
        availableRefreshRates[rateIndexa] = availableRefreshRates[rateIndexa - 1];
    availableRefreshRates[rateIndexa] = refreshRate;
    return rateCount + 1;
}

int __cdecl R_CompareRefreshRates(unsigned int *e0, unsigned int *e1)
{
    return *e0 - *e1;
}

int __cdecl R_AddValidResolution(int width, int height, int resolutionCount, int (*availableResolutions)[2])
{
    if ( resolutionCount < 0
        && !Assert_MyHandler(
                    "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                    1483,
                    0,
                    "%s\n\t(resolutionCount) = %i",
                    "(resolutionCount >= 0)",
                    resolutionCount) )
    {
        __debugbreak();
    }
    if ( resolutionCount > 0
        && (*availableResolutions)[2 * resolutionCount - 2] == width
        && (*availableResolutions)[2 * resolutionCount - 1] == height )
    {
        return resolutionCount;
    }
    if ( width < 800 || height < 600 )
        return resolutionCount;
    (*availableResolutions)[2 * resolutionCount] = width;
    (*availableResolutions)[2 * resolutionCount + 1] = height;
    return resolutionCount + 1;
}

unsigned int __cdecl R_ChooseAdapter()
{
    unsigned int foundAdapterIndex; // [esp+14h] [ebp-470h]
    unsigned int adapterIndex; // [esp+1Ch] [ebp-468h]
    HMONITOR__ *desiredMonitor; // [esp+20h] [ebp-464h]
    unsigned int adapterCount; // [esp+24h] [ebp-460h]
    _D3DADAPTER_IDENTIFIER9 id; // [esp+2Ch] [ebp-458h] BYREF

    desiredMonitor = R_ChooseMonitor();
    foundAdapterIndex = 0;
    adapterCount = dx.d3d9->GetAdapterCount();
    for ( adapterIndex = 0; adapterIndex < adapterCount; ++adapterIndex )
    {
        if ( desiredMonitor )
        {
            if ( dx.d3d9->GetAdapterMonitor(adapterIndex) != desiredMonitor )
                continue;
            foundAdapterIndex = adapterIndex;
        }
        if ( dx.d3d9->GetAdapterIdentifier(adapterIndex, 0, &id) >= 0
            && !strcmp(id.Description, "NVIDIA NVPerfHUD") )
        {
            return adapterIndex;
        }
    }
    return foundAdapterIndex;
}

struct GfxEnumMonitors // sizeof=0x8
{                                       // XREF: R_ChooseMonitor/r
    int monitorIndex;                   // XREF: R_ChooseMonitor+23/w
    HMONITOR__ *foundMonitor;           // XREF: R_ChooseMonitor+26/w
};

HMONITOR__ *__cdecl R_ChooseMonitor()
{
    POINT pt; // [esp+0h] [ebp-10h]
    GfxEnumMonitors enumData; // [esp+8h] [ebp-8h] BYREF

    if ( Dvar_GetBool("r_fullscreen") )
    {
        enumData.monitorIndex = r_monitor->current.integer;
        enumData.foundMonitor = 0;
        EnumDisplayMonitors(0, 0, (MONITORENUMPROC)R_MonitorEnumCallback, (LPARAM)&enumData);
        if ( enumData.foundMonitor )
            return enumData.foundMonitor;
    }
    pt.x = Dvar_GetInt("vid_xpos");
    pt.y = Dvar_GetInt("vid_ypos");
    return MonitorFromPoint(pt, 1u);
}

int __stdcall R_MonitorEnumCallback(HMONITOR__ *monitorHandle, HDC__ *hdc, tagRECT *rect, GfxEnumMonitors *userData)
{
    if ( --userData->monitorIndex )
    {
        return 1;
    }
    else
    {
        userData->foundMonitor = monitorHandle;
        return 0;
    }
}

char __cdecl R_CreateGameWindow(GfxWindowParms *wndParms)
{
    // zombies: the one place the game window is created; headless (a dedicated server) must never get here. The
    // headless client may: tools\headless.ps1 -Client starts it on the private desktop WinSta0\bo1_headless, so
    // its window is never on the user's desktop (see win_main.cpp)
    if ( Sys_IsHeadless() && !Sys_IsHeadlessClient() )
        Com_Error(ERR_FATAL, "bo1_headless: the renderer tried to create the game window");
    if ( Sys_IsHeadlessClient() && wndParms->fullscreen )
        Com_Error(ERR_FATAL, "bo1_headless_client: the renderer tried to create a fullscreen window");
    if ( !R_CreateWindow(wndParms) )
        return 0;

    if ( !R_InitHardware(wndParms) )
        return 0;

    dx.targetWindowIndex = 0;
    ShowWindow(wndParms->hwnd, 5);
    R_BorderlessLogWindow("created"); // borderless
    return 1;
}

char __cdecl R_InitHardware(const GfxWindowParms *wndParms)
{
    unsigned int nvInitialized; // ecx
    int v3; // [esp+0h] [ebp-3Ch]
    unsigned int numAFRGroups; // [esp+4h] [ebp-38h]
    int count; // [esp+14h] [ebp-28h]
    NV_GET_CURRENT_SLI_STATE sliState; // [esp+18h] [ebp-24h] BYREF
    bool failed; // [esp+3Bh] [ebp-1h]

    if ( !R_CreateDevice(wndParms) )
        return 0;
    if ( R_Vk_IsEnabled() )
    {
        if ( !R_Vk_Init(wndParms->hwnd, wndParms->displayWidth, wndParms->displayHeight) )
            Com_Printf(8, "Vulkan experimental backend failed to initialize; continuing on D3D9.\n");
    }
    if ( useFastFile->current.enabled )
        DB_LoadGraphicsAssetsForPC();
    R_UpdateGpuSyncType();
    dx.gpuCount = 1;
#ifdef BO1_MULTI_GPU
    if ( r_multiGpu->current.enabled )
    {
        if ( dx.vendorId == 4318 )
        {
            nvInitialized = dx.nvInitialized;
            if ( dx.nvInitialized )
            {
                sliState.version = 65564;
                if ( !NvAPI_D3D_GetCurrentSLIState(dx.device, &sliState) )
                {
                    if ( sliState.numAFRGroups >= 4 )
                    {
                        numAFRGroups = 4;
                    }
                    else
                    {
                        nvInitialized = sliState.numAFRGroups;
                        numAFRGroups = sliState.numAFRGroups;
                    }
                    dx.gpuCount = numAFRGroups;
                }
            }
        }
        if ( dx.vendorId == 4098 )
        {
            count = AtiQueryMgpuCount((void *)nvInitialized);
            if ( count < 1 )
                count = 1;
            if ( count >= 4 )
                v3 = 4;
            else
                v3 = count;
            dx.gpuCount = v3;
        }
    }
#endif
    Com_Printf(8, "Using %d GPU(s).\n", dx.gpuCount);
    R_StoreWindowSettings(wndParms);
    RB_InitSceneViewport();
    //BLOPS_NULLSUB();
    failed = R_CreateForInitOrReset() == 0;
    if ( failed )
        return 0;
    Com_Printf(8, "Setting initial state...\n");
    RB_SetInitialState();
    R_InitGamma();
    R_InitScene();
    R_InitSystems();
    //BLOPS_NULLSUB();
    R_FinishAttachingToWindow(wndParms);
    return 1;
}

void R_InitGamma()
{
    Dvar_SetModified(r_gamma);
}

void __cdecl R_FinishAttachingToWindow(const GfxWindowParms *wndParms)
{
    iassert((dx.windowCount >= 0 && dx.windowCount < ((1 / (((((0) ? (0x7fffffff) : (-0x7fffffff)) * (((0) & ~1) == 0))) / (0x7fffffff)) == 1) ? 5 : 1)));
    iassert(dx.windows[dx.windowCount].swapChain);

    dx.windows[dx.windowCount].hwnd = wndParms->hwnd;
    dx.windows[dx.windowCount].width = wndParms->displayWidth;
    dx.windows[dx.windowCount].height = wndParms->displayHeight;
    dx.windowCount++;
}

char __cdecl R_CreateForInitOrReset()
{
    const char *v0; // eax
    int gpuIdx; // [esp+8h] [ebp-10h]
    int hr; // [esp+Ch] [ebp-Ch]
    unsigned int fenceIter; // [esp+10h] [ebp-8h]

    Com_Printf(8, "Initializing render targets...\n");
    R_InitRenderTargets();
    RB_StreamInit();
    R_StreamInit();
    if ( !g_allocateMinimalResources )
    {
        R_InitRenderBuffers();
        R_InitModelLightingImage();
        Com_Printf(8, "Initializing static model cache...\n");
        R_InitStaticModelCache();
    }
    Com_Printf(8, "Initializing dynamic buffers...\n");
    R_CreateDynamicBuffers();
    if ( !g_allocateMinimalResources )
    {
        Com_Printf(8, "Initializing particle cloud buffer...\n");
        R_CreateParticleCloudBuffer();
    }

    Com_Printf(8, "Creating Direct3D queries...\n");
    dx.nextFence = 0;


    //hr = dx.device->CreateQuery(D3DQUERYTYPE_EVENT, &dx.gpuSyncDelay);
    hr = dx.device->CreateQuery(D3DQUERYTYPE_EVENT, bo1_pp(&dx.flushGpuQuery));

    if ( hr >= 0 )
    {
        for (fenceIter = 0; fenceIter < 8; ++fenceIter)
        {
            hr = dx.device->CreateQuery(D3DQUERYTYPE_EVENT, bo1_pp(&dx.fencePool[fenceIter]));
            iassert(hr >= 0); // ADD
        }
            
        if ( !g_allocateMinimalResources )
        {
            RB_AllocSunSpriteQueries();
            RB_AllocCoronaSpriteQueries();
            RB_AllocSuperFlareQueries();
            for ( gpuIdx = 0; gpuIdx < 4; ++gpuIdx )
                gfxAssets.pixelCountQuery[gpuIdx] = RB_HW_AllocOcclusionQuery();
        }
        return 1;
    }
    else
    {
        v0 = R_ErrorDescription(hr);
        Com_Printf(8, "Event query creation failed: %s (0x%08x)\n", v0, hr);
        return 0;
    }
}

IDirect3DQuery9 *__cdecl RB_HW_AllocOcclusionQuery()
{
    const char *v0; // eax
    int hr; // [esp+0h] [ebp-8h]
    IDirect3DQuery9 *query; // [esp+4h] [ebp-4h] BYREF


    hr = dx.device->CreateQuery(D3DQUERYTYPE_OCCLUSION, &query);
    //hr = ((int (__thiscall *)(IDirect3DDevice9 *, IDirect3DDevice9 *, int, IDirect3DQuery9 **))dx.device->CreateQuery)(
    //             dx.device,
    //             dx.device,
    //             9,
    //             &query);
    if ( hr >= 0 )
        return query;
    v0 = R_ErrorDescription(hr);
    Com_Printf(8, "Occlusion query creation failed: %s (0x%08x)\n", v0, hr);
    return 0;
}

char __cdecl R_CreateWindow(GfxWindowParms *wndParms)
{
    const char *BuildOfficialNameR; // eax
    int x; // [esp-20h] [ebp-3Ch]
    int y; // [esp-1Ch] [ebp-38h]
    int v5; // [esp-18h] [ebp-34h]
    int v6; // [esp-14h] [ebp-30h]
    DWORD exStyle; // [esp+0h] [ebp-1Ch]
    DWORD style; // [esp+4h] [ebp-18h]
    HINSTANCE__ *hinst; // [esp+8h] [ebp-14h]
    tagRECT rc; // [esp+Ch] [ebp-10h] BYREF

    if (!wndParms
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 2230, 0, "%s", "wndParms"))
    {
        __debugbreak();
    }
    if (wndParms->hwnd
        && !Assert_MyHandler(
            "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
            2231,
            0,
            "%s",
            "wndParms->hwnd == NULL"))
    {
        __debugbreak();
    }
#ifdef __LINUX__
    BuildOfficialNameR = Com_GetBuildOfficialNameR();
    if (!Lin_CreateWindow(BuildOfficialNameR, wndParms->displayWidth, wndParms->displayHeight, wndParms->fullscreen))
    {
        Com_Printf(8, "Couldn't create a window.\n");
        return 0;
    }
    wndParms->hwnd = static_cast<HWND>(Lin_GetDXVKWindowHandle());
    s_borderlessWindow = wndParms->borderless;
    Com_Printf(8, "Game window successfully created.\n");
    return 1;
#else
    if (wndParms->borderless)
    {
        // borderless: a visible WS_POPUP window without a frame, exactly the monitor's rect; not topmost
        Com_Printf(
            8,
            "Attempting %i x %i borderless window at (%i, %i)\n",
            wndParms->displayWidth,
            wndParms->displayHeight,
            wndParms->x,
            wndParms->y);
        exStyle = 0;
        style = WS_POPUP | WS_VISIBLE;
    }
    else if (wndParms->fullscreen)
    {
        Com_Printf(
            8,
            "Attempting %i x %i fullscreen with 32 bpp at %i hz\n",
            wndParms->displayWidth,
            wndParms->displayHeight,
            wndParms->hz);
        exStyle = 8;
        style = 0x80000000;
    }
    else
    {
        Com_Printf(
            8,
            "Attempting %i x %i window at (%i, %i)\n",
            wndParms->displayWidth,
            wndParms->displayHeight,
            wndParms->x,
            wndParms->y);
        exStyle = 0;
        style = 281542656;
    }
    rc.left = 0;
    rc.right = wndParms->displayWidth;
    rc.top = 0;
    rc.bottom = wndParms->displayHeight;
    if ( wndParms->borderless && s_borderlessWindowW > 0 )
    {
        rc.right = s_borderlessWindowW; // the monitor; the back buffer may be smaller (r_renderScale)
        rc.bottom = s_borderlessWindowH;
    }
    AdjustWindowRectEx(&rc, style, 0, exStyle);
    hinst = GetModuleHandleA(0);
    v6 = rc.bottom - rc.top;
    v5 = rc.right - rc.left;
    y = wndParms->y;
    x = wndParms->x;
    BuildOfficialNameR = Com_GetBuildOfficialNameR();
    wndParms->hwnd = CreateWindowExA(exStyle, "CoDBlackOps", BuildOfficialNameR, style, x, y, v5, v6, 0, 0, hinst, 0);
    if (wndParms->hwnd)
    {
        if (!wndParms->fullscreen)
        {
            SetWindowPos(wndParms->hwnd, (HWND)0xFFFFFFFE, 0, 0, 0, 0, 3u);
            if ( !Sys_IsHeadlessClient() ) // zombies: a headless client never changes focus
                SetFocus(wndParms->hwnd);
        }
        s_borderlessWindow = wndParms->borderless; // borderless
#ifdef _WIN32
        // (its icon is BOZportable's, resource 1 of the exe, from the window class: win_main.cpp Win_RegisterClass)
        // started by the launcher (or from Explorer before the window existed), Windows left the game behind other
        // windows: bring it to the front (a headless client never takes focus)
        bool BO1_Precompiling();
        if ( !Sys_IsHeadlessClient() && !BO1_Precompiling() ) // the launcher's shader precompile run stays behind it
            Win_BringToForeground(wndParms->hwnd);
#endif
        Com_Printf(8, "Game window successfully created.\n");
        return 1;
    }
    else
    {
        Com_Printf(8, "Couldn't create a window.\n");
        return 0;
    }
#endif
}

char __cdecl R_ReduceWindowSettings()
{
    if ( r_aaSamples->current.integer <= 1 )
    {
        if ( r_displayRefresh->current.integer <= 0 || vidConfig.displayFrequency <= 0x3C )
        {
            if ( r_mode->current.integer <= 0 || vidConfig.displayWidth <= 0x280 && vidConfig.displayHeight <= 0x1E0 )
            {
                return 0;
            }
            else
            {
                Dvar_SetInt((dvar_s *)r_mode, r_mode->current.integer - 1);
                return 1;
            }
        }
        else
        {
            Dvar_SetInt((dvar_s *)r_displayRefresh, r_displayRefresh->current.integer - 1);
            return 1;
        }
    }
    else
    {
        Dvar_SetInt((dvar_s *)r_aaSamples, r_aaSamples->current.integer - 1);
        return 1;
    }
}

void R_Register()
{
    R_RegisterDvars();
    R_RegisterCmds();
    //BLOPS_NULLSUB();
}

void R_InitGlobalStructs()
{
    memset((unsigned __int8 *)&rg, 0, sizeof(rg));
    memset((unsigned __int8 *)&rgp, 0, sizeof(rgp));
    RB_InitBackendGlobalStructs();
    g_drawConsts.identityPlacement.base.quat[0] = 0.0f;
    g_drawConsts.identityPlacement.base.quat[1] = 0.0f;
    g_drawConsts.identityPlacement.base.quat[2] = 0.0f;
    g_drawConsts.identityPlacement.base.quat[3] = 1.0f;
    g_drawConsts.identityPlacement.base.origin[0] = 0.0f;
    g_drawConsts.identityPlacement.base.origin[1] = 0.0f;
    g_drawConsts.identityPlacement.base.origin[2] = 0.0f;
    g_drawConsts.identityPlacement.scale = 1.0f;
    MatrixIdentity44(rg.identityViewParms.viewMatrix.m);
    MatrixIdentity44(rg.identityViewParms.projectionMatrix.m);
    MatrixIdentity44(rg.identityViewParms.viewProjectionMatrix.m);
    MatrixIdentity44(rg.identityViewParms.inverseViewProjectionMatrix.m);
}

void __cdecl R_ShutdownStreams()
{
    if ( dx.device )
        R_ClearAllStreamSources(&gfxCmdBufState.prim);
#ifdef __APPLE__
    R_MacDxvkReleaseDummyVertexBuffer();
#endif
}

void __cdecl R_ShutdownInternal()
{

    if ( rg.registered )
    {
        R_SyncRenderThread();
        rg.registered = 0;
        Sys_ClearRGRegisteredEvent();
        r_glob.startedRenderThread = 0;
        R_StreamSyncThenFlush(0);
        R_StreamShutdown();
        R_ShutdownStreams();
        R_ShutdownMaterialUsage();
        R_ShutdownDebug();
        R_SaveLightVisHistory();
        R_ShutdownLightDefs();
        R_ShutdownWorld();
        R_ShutdownModels();
        if ( !useFastFile->current.enabled )
        {
            R_ShutdownLoadWater();
            R_ShutdownFonts();
            Material_Shutdown();
            R_ShutdownImages();
        }
        R_VertexStream2_Shutdown();
        R_FoliageShutdown();
        R_ClearSkyboxModel();
        R_ResetModelLighting();
        rgp.world = 0;
        R_UnlockSkinnedCache();
        R_FlushStaticModelCache();
        if ( g_destroy_window )
        {
            R_ShutdownDirect3D();
            R_ShutdownRenderCommands();
        }
        R_UnregisterCmds();
    }
}

void R_ShutdownDirect3D()
{
    R_ShutdownDirect3DInternal();
}

void R_ShutdownDirect3DInternal()
{
    R_Vk_Shutdown();
    R_FreeWaterSimulationBuffers();
    if (useFastFile->current.enabled)
        R_UnloadGraphicsAssets();
    R_Cinematic_Shutdown();
    R_ReleaseForShutdownOrReset();
    while (dx.windowCount)
    {
        if (!dx.windows[--dx.windowCount].hwnd
            && !Assert_MyHandler(
                "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                3029,
                0,
                "%s",
                "dx.windows[dx.windowCount].hwnd"))
        {
            __debugbreak();
        }
#ifdef __LINUX__
        Lin_DestroyWindow();
#else
        if (IsWindow(dx.windows[dx.windowCount].hwnd))
            DestroyWindow(dx.windows[dx.windowCount].hwnd);
#endif
        dx.windows[dx.windowCount].hwnd = 0;
    }
    if (dx.device)
    {
#if defined(__LINUX__) || defined(_WIN64)
        Lin_OverlayShutdown();
#endif
        NvAPI_Stereo_DestroyHandle(dx.nvStereoHandle);
        dx.nvStereoHandle = 0;
        extern void RB_ReleaseSceneUpscale();
        RB_ReleaseSceneUpscale();
#ifdef _WIN32
        extern void R_DxvkUpscaleShutdown();
        R_DxvkUpscaleShutdown(); // its Vulkan objects live on DXVK's device, which goes with this one
#endif
        //((void(__thiscall *)(IDirect3DDevice9 *, IDirect3DDevice9 *))dx.device->Release)(dx.device, dx.device);
        dx.device->Release();
        dx.device = 0;
    }
    if (dx.d3d9)
    {
        //dx.d3d9->Release(dx.d3d9);
        dx.d3d9->Release();
        dx.d3d9 = 0;
    }
}

void R_UnloadGraphicsAssets()
{
    DB_ShutdownXAssets();
}

void __cdecl R_Shutdown(int destroyWindow)
{
    if ( Sys_QueryD3DShutdownEvent()
        && !Assert_MyHandler(
                    "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                    3389,
                    0,
                    "%s",
                    "Sys_QueryD3DShutdownEvent() == qfalse") )
    {
        __debugbreak();
    }
    g_destroy_window = destroyWindow;
    Sys_SetD3DShutdownEvent();
    while ( Sys_QueryD3DShutdownEvent() )
        NET_Sleep(1u);
}

void __cdecl R_UnloadWorld()
{
    if ( !useFastFile->current.enabled
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 3408, 0, "%s", "IsFastFileLoad()") )
    {
        __debugbreak();
    }
    if ( rgp.world )
        Sys_Error((char*)"Cannot unload bsp while it is in use");
}

void __cdecl R_BeginRegistrationInternal()
{
    if ( rg.registered
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 3418, 0, "%s", "!rg.registered") )
    {
        __debugbreak();
    }
    R_Init();
    if ( (!dx.d3d9 || !dx.device)
        && !Assert_MyHandler(
                    "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                    3431,
                    0,
                    "%s",
                    "dx.d3d9 && dx.device") )
    {
        __debugbreak();
    }
    Sys_WaitRGRegisteredEvent();
    if ( !rg.registered
        && !Assert_MyHandler(
                    "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                    3435,
                    1,
                    "%s",
                    "rg.registered == true") )
    {
        __debugbreak();
    }
}

void __cdecl R_BeginRegistration(vidConfig_t *vidConfigOut)
{
    Sys_SetRGRegisteredEvent();
    while ( Sys_QueryRGRegisteredEvent() )
        NET_Sleep(0);
    if ( !vidConfigOut
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 3491, 0, "%s", "vidConfigOut") )
    {
        __debugbreak();
    }
    memcpy(vidConfigOut, &vidConfig, sizeof(vidConfig_t));
    if ( r_glob.startedRenderThread
        && !Assert_MyHandler(
                    "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp",
                    3495,
                    0,
                    "%s",
                    "!r_glob.startedRenderThread") )
    {
        __debugbreak();
    }
    r_glob.startedRenderThread = 1;
    //BLOPS_NULLSUB();
}

void __cdecl R_EndRegistration()
{
    if ( !rg.registered
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 3505, 0, "%s", "rg.registered") )
    {
        __debugbreak();
    }
    //BLOPS_NULLSUB();
    if ( !useFastFile->current.enabled )
    {
        R_SyncRenderThread();
        RB_TouchAllImages();
    }
}

void __cdecl R_TrackStatistics(trStatistics_t *stats)
{
    rg.globalstats = stats;
}

void __cdecl R_SyncGpu()
{
    R_FinishGpuFence();
}

void __cdecl R_UpdateTeamColors(const float *color_allies, const float *color_axis)
{
    Byte4PackRgba(color_allies, (unsigned __int8 *)&rg.color_allies);
    Byte4PackRgba(color_axis, (unsigned __int8 *)&rg.color_axis);
}

void __cdecl R_ConfigureRenderer(const GfxConfiguration *config)
{
    SetGfxConfig(config);
    R_InitRenderCommands();
}

char __cdecl R_ReleaseLostDeviceAssets2()
{

    while ( !R_FinishedFrontendWorkerCmds() )
        NET_Sleep(1u);
    yuv_lost_device();
    Com_Printf(8, " - R_Cinematic_BeginLostDevice()...\n");
    R_Cinematic_BeginLostDevice();
    Com_Printf(8, "DB_BeginRecoverLostDevice()...\n");
    while ( !Sys_IsDatabaseReady() )
    {
        if ( r_glob.isRenderingRemoteUpdate )
            Sys_LeaveCriticalSection(CRITSECT_DBHASH);
        RB_Resource_Update(5);
        NET_Sleep(1u);
        if ( r_glob.isRenderingRemoteUpdate )
            Sys_EnterCriticalSection(CRITSECT_DBHASH);
    }
    DB_BeginRecoverLostDevice();
    Com_Printf(8, "R_ResetModelLighting()...\n");
    R_ResetModelLighting();
    Com_Printf(8, "R_ReleaseAllModels()...\n");
    R_ReleaseAllModels();
    Com_Printf(8, "R_ReleaseLostImages()...\n");
    R_ReleaseLostImages();
    // BOZportable: the Vulkan presenter's copy surfaces are default-pool resources too: Reset failed (and retried
    // forever, a hang) while they existed
#ifdef _WIN32
    R_Vk_ReleaseD3DResources(); // the presenter exists on Windows only
#endif
    extern void RB_ReleaseSceneUpscale();
    RB_ReleaseSceneUpscale();
    Com_Printf(8, "R_ReleaseWorld()...\n");
    R_ReleaseWorld();
    return 1;
}

char __cdecl R_RecoverLostDevice()
{
    if ( !dx.device
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 3951, 0, "%s", "dx.device") )
    {
        __debugbreak();
    }
    Com_Printf(8, "Recovering lost device...\n");
    Com_Printf(8, "R_ResetDevice()...\n");
    if ( !R_ResetDevice() )
        return 0;
    yuv_recover_device();
    Com_Printf(8, "R_ReloadWorld()...\n");
    R_ReloadWorld();
    Com_Printf(8, "R_ReloadLostImages()...\n");
    R_ReloadLostImages();
    Com_Printf(8, "R_OptimizeAllModels()...\n");
    R_OptimizeAllModels();
    Com_Printf(8, "DB_EndRecoverLostDevice()...\n");
    DB_EndRecoverLostDevice();
    Com_Printf(8, "R_Cinematic_EndLostDevice()...\n");
    R_Cinematic_EndLostDevice();
    Com_Printf(8, "R_AbortRenderCommands()...\n");
    R_AbortRenderCommands();
    Com_Printf(8, "R_PushRemoteScreenUpdate()...\n");
    Com_Printf(8, "Finished recovering lost device.\n");
    return 1;
}

char __cdecl R_ResetDevice()
{
    _D3DPRESENT_PARAMETERS_ d3dpp; // [esp+0h] [ebp-74h] BYREF
    GfxWindowParms wndParms; // [esp+3Ch] [ebp-38h] BYREF
    tagRECT rc; // [esp+64h] [ebp-10h] BYREF

    wndParms.hwnd = dx.windows[0].hwnd;
    wndParms.x = 0;
    wndParms.y = 0;
    wndParms.displayWidth = dx.windows[0].width;
    wndParms.displayHeight = dx.windows[0].height;
    wndParms.sceneWidth = dx.windows[0].width;
    wndParms.sceneHeight = dx.windows[0].height;
    wndParms.hz = vidConfig.displayFrequency;
    wndParms.fullscreen = vidConfig.isFullscreen != 0;
    wndParms.aaSamples = r_aaSamples->current.integer;
    wndParms.borderless = s_borderlessWindow; // borderless
    R_SetD3DPresentParameters(&d3dpp, &wndParms);
    if (d3dpp.Windowed)
        Com_Printf(8, "Resetting %i x %i window.\n", d3dpp.BackBufferWidth, d3dpp.BackBufferHeight);
    else
        Com_Printf(8, "Resetting %i x %i fullscreen.\n", d3dpp.BackBufferWidth, d3dpp.BackBufferHeight);
#if defined(__LINUX__) || defined(_WIN64)
    Lin_OverlayPreReset();
#endif
    if (dx.device->Reset(&d3dpp))
        return 0;
#ifdef __APPLE__
    R_MacDxvkInitStreams(dx.device);
#endif
#if defined(__LINUX__) || defined(_WIN64)
    Lin_OverlayPostReset();
#endif
#ifndef __LINUX__
    if (wndParms.fullscreen)
    {
        SetWindowPos(wndParms.hwnd, (HWND)(/*HWND_MESSAGE*/-3 | 0x2), 0, 0, 0, 0, 3u);
    }
    else if (wndParms.borderless)
    {
        // borderless: no frame to add - the window stays exactly the back buffer's (the monitor's) size, not topmost
        SetWindowPos(wndParms.hwnd, HWND_NOTOPMOST, 0, 0, s_borderlessWindowW > 0 ? s_borderlessWindowW : wndParms.displayWidth,
                     s_borderlessWindowH > 0 ? s_borderlessWindowH : wndParms.displayHeight, 0x62u);
    }
    else
    {
        rc.left = 0;
        rc.right = wndParms.displayWidth;
        rc.top = 0;
        rc.bottom = wndParms.displayHeight;
        AdjustWindowRectEx(&rc, 0xC80000u, 0, 0);
        SetWindowPos(wndParms.hwnd, (HWND)0xFFFFFFFE, wndParms.x, wndParms.y, rc.right - rc.left, rc.bottom - rc.top, 0x62u);
    }
#endif
    if (!R_CreateForInitOrReset())
        R_FatalInitError("Couldn't reinitialize after a lost Direct3D device");
    R_BorderlessLogWindow("reset"); // borderless
    R_InitCmdBufSourceState(&gfxCmdBufSourceState, &gfxCmdBufInput, 0);
    R_InitCmdBufState(&gfxCmdBufState);
    RB_InitSceneViewport();
    R_SetRenderTargetSize(&gfxCmdBufSourceState, R_RENDERTARGET_FRAME_BUFFER);
    R_SetRenderTarget(gfxCmdBufContext, R_RENDERTARGET_FRAME_BUFFER);
    return 1;
}

void __cdecl R_ComErrorCleanup()
{
    const char *v1; // eax
    int hr; // [esp+4h] [ebp-4h]

    if (!Sys_IsMainThread()
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp", 4028, 0, "%s", "Sys_IsMainThread()"))
    {
        __debugbreak();
    }
    R_AbortRenderCommands();
    R_SyncRenderThread();
    if (dx.inScene)
    {
        if (r_logFile && r_logFile->current.integer)
            RB_LogPrint("dx.device->EndScene()\n");
        hr = dx.device->EndScene();
        if (hr < 0)
        {
            ++g_disableRendering;
            v1 = R_ErrorDescription(hr);
            Com_Error(
                ERR_FATAL,
                "C:\\projects_pc\\cod\\codsrc\\src\\gfx_d3d\\r_init.cpp (%i) dx.device->EndScene() failed: %s\n",
                4036,
                v1);
        }
        dx.inScene = 0;
    }
}

bool __cdecl R_StereoActivated()
{
    return dx.nvStereoActivated;
}

