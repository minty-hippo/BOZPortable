// BOZportable: Direct3D 9 on Metal (see mtl_d3d9.h).
//
// Stage 1: the Direct3D 9 objects the engine creates (device, swap chain, textures, surfaces, buffers, shaders,
// declarations, queries) exist and behave (locks return memory, descriptions are right, queries answer), the
// device presents to a CAMetalLayer on the game's SDL window, and Clear clears the back buffer. Draws are counted
// but not yet issued (stage 2: textures on the GPU, shaders translated to MSL, pipelines, draws).
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <Foundation/Foundation.h>


#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "mtl_d3d9.h"
#include "mtl_internal.h"

void Com_Printf(int channel, const char *fmt, ...);

namespace bo1mtl
{
void Log(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fprintf(stderr, "[metal] %s\n", buf);
    Com_Printf(8, "[metal] %s\n", buf);
}

// ---------------------------------------------------------------------------------------------------------------------
// formats
const FormatInfo &GetFormat(D3DFORMAT f)
{
    static const FormatInfo kUnknown = { MTLPixelFormatInvalid, 4, 1, false, false };
    static const struct
    {
        D3DFORMAT d3d;
        FormatInfo info;
    } kTable[] = {
        { D3DFMT_A8R8G8B8, { MTLPixelFormatBGRA8Unorm, 4, 1, false, false } },
        { D3DFMT_X8R8G8B8, { MTLPixelFormatBGRA8Unorm, 4, 1, false, false } },
        { D3DFMT_A8B8G8R8, { MTLPixelFormatRGBA8Unorm, 4, 1, false, false } },
        { D3DFMT_X8B8G8R8, { MTLPixelFormatRGBA8Unorm, 4, 1, false, false } },
        { D3DFMT_R5G6B5, { MTLPixelFormatB5G6R5Unorm, 2, 1, false, false } },
        { D3DFMT_A1R5G5B5, { MTLPixelFormatBGR5A1Unorm, 2, 1, false, false } },
        { D3DFMT_A4R4G4B4, { MTLPixelFormatABGR4Unorm, 2, 1, false, false } },
        { D3DFMT_A2R10G10B10, { MTLPixelFormatRGB10A2Unorm, 4, 1, false, false } },
        { D3DFMT_A2B10G10R10, { MTLPixelFormatRGB10A2Unorm, 4, 1, false, false } },
        { D3DFMT_A8, { MTLPixelFormatA8Unorm, 1, 1, false, false } },
        { D3DFMT_L8, { MTLPixelFormatR8Unorm, 1, 1, false, false } },
        { D3DFMT_A8L8, { MTLPixelFormatRG8Unorm, 2, 1, false, false } },
        { D3DFMT_L16, { MTLPixelFormatR16Unorm, 2, 1, false, false } },
        { D3DFMT_V8U8, { MTLPixelFormatRG8Snorm, 2, 1, false, false } },
        { D3DFMT_G16R16, { MTLPixelFormatRG16Unorm, 4, 1, false, false } },
        { D3DFMT_A16B16G16R16, { MTLPixelFormatRGBA16Unorm, 8, 1, false, false } },
        { D3DFMT_R16F, { MTLPixelFormatR16Float, 2, 1, false, false } },
        { D3DFMT_G16R16F, { MTLPixelFormatRG16Float, 4, 1, false, false } },
        { D3DFMT_A16B16G16R16F, { MTLPixelFormatRGBA16Float, 8, 1, false, false } },
        { D3DFMT_R32F, { MTLPixelFormatR32Float, 4, 1, false, false } },
        { D3DFMT_G32R32F, { MTLPixelFormatRG32Float, 8, 1, false, false } },
        { D3DFMT_A32B32G32R32F, { MTLPixelFormatRGBA32Float, 16, 1, false, false } },
        { D3DFMT_DXT1, { MTLPixelFormatBC1_RGBA, 8, 4, false, false } },
        { D3DFMT_DXT2, { MTLPixelFormatBC2_RGBA, 16, 4, false, false } },
        { D3DFMT_DXT3, { MTLPixelFormatBC2_RGBA, 16, 4, false, false } },
        { D3DFMT_DXT4, { MTLPixelFormatBC3_RGBA, 16, 4, false, false } },
        { D3DFMT_DXT5, { MTLPixelFormatBC3_RGBA, 16, 4, false, false } },
        { (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '1'), { MTLPixelFormatBC4_RUnorm, 8, 4, false, false } },
        { (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '2'), { MTLPixelFormatBC5_RGUnorm, 16, 4, false, false } },
        { D3DFMT_D24S8, { MTLPixelFormatDepth32Float_Stencil8, 4, 1, true, true } },
        { D3DFMT_D24X8, { MTLPixelFormatDepth32Float_Stencil8, 4, 1, true, true } },
        { D3DFMT_D24FS8, { MTLPixelFormatDepth32Float_Stencil8, 4, 1, true, true } },
        { D3DFMT_D16, { MTLPixelFormatDepth32Float_Stencil8, 2, 1, true, true } },
        { D3DFMT_D16_LOCKABLE, { MTLPixelFormatDepth32Float_Stencil8, 2, 1, true, true } },
        { D3DFMT_D32, { MTLPixelFormatDepth32Float_Stencil8, 4, 1, true, true } },
        { D3DFMT_D32F_LOCKABLE, { MTLPixelFormatDepth32Float_Stencil8, 4, 1, true, true } },
        { (D3DFORMAT)MAKEFOURCC('I', 'N', 'T', 'Z'), { MTLPixelFormatDepth32Float_Stencil8, 4, 1, true, true } },
        { (D3DFORMAT)MAKEFOURCC('D', 'F', '2', '4'), { MTLPixelFormatDepth32Float_Stencil8, 4, 1, true, true } },
        { (D3DFORMAT)MAKEFOURCC('D', 'F', '1', '6'), { MTLPixelFormatDepth32Float_Stencil8, 4, 1, true, true } },
        { (D3DFORMAT)MAKEFOURCC('N', 'U', 'L', 'L'), { MTLPixelFormatInvalid, 0, 1, false, false } },
        { (D3DFORMAT)MAKEFOURCC('R', 'E', 'S', 'Z'), { MTLPixelFormatInvalid, 0, 1, false, false } },
        { (D3DFORMAT)MAKEFOURCC('S', 'S', 'A', 'A'), { MTLPixelFormatInvalid, 0, 1, false, false } },
    };
    for (const auto &e : kTable)
        if (e.d3d == f)
            return e.info;
    return kUnknown;
}

bool FormatSupported(D3DFORMAT f)
{
    return GetFormat(f).mtl != MTLPixelFormatInvalid || f == (D3DFORMAT)MAKEFOURCC('N', 'U', 'L', 'L') ||
           f == (D3DFORMAT)MAKEFOURCC('R', 'E', 'S', 'Z') || f == (D3DFORMAT)MAKEFOURCC('S', 'S', 'A', 'A');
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

// ---------------------------------------------------------------------------------------------------------------------
// the Metal device and the layer we present to (one game window)
id<MTLDevice> g_device;
id<MTLCommandQueue> g_queue;
CAMetalLayer *g_layer;
SDL_MetalView g_view;
std::mutex g_frameMx;
std::atomic<uint64_t> g_waitReadbackNs, g_waitFrameNs, g_waitDrawableNs, g_readbacks, g_uploads, g_bufferAllocs;
std::atomic<uint64_t> g_frameIndex{ 1 }, g_completedFrame{ 0 };
std::atomic<uint64_t> g_endPassNs, g_presentNs, g_encodeNs, g_frameIntervalNs;

bool EnsureDevice()
{
    if (g_device)
        return true;
    g_device = MTLCreateSystemDefaultDevice();
    if (!g_device)
        return false;
    g_queue = [g_device newCommandQueue];
    Log("device: %s", [[g_device name] UTF8String]);
    return true;
}

bool AttachLayer(SDL_Window *window)
{
    if (g_layer)
        return true;
    struct Ctx
    {
        SDL_Window *w;
        SDL_MetalView view;
        CAMetalLayer *layer;
    } ctx = { window, nullptr, nil };
    // the view is created on the main thread (AppKit)
    SDL_RunOnMainThread(
        [](void *p) {
            Ctx *c = (Ctx *)p;
            c->view = SDL_Metal_CreateView(c->w);
            if (c->view)
                c->layer = (__bridge CAMetalLayer *)SDL_Metal_GetLayer(c->view);
        },
        &ctx, true);
    if (!ctx.layer)
    {
        Log("could not create a Metal view on the game window: %s", SDL_GetError());
        return false;
    }
    g_view = ctx.view;
    g_layer = ctx.layer;
    g_layer.device = g_device;
    g_layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    g_layer.framebufferOnly = NO; // the engine reads the back buffer back (screenshots, post effects)
    g_layer.maximumDrawableCount = 3;
    return true;
}
} // namespace bo1mtl

using namespace bo1mtl;

bool BO1Metal_Wanted()
{
    const char *r = getenv("BO1_RENDERER");
    return r && !strcasecmp(r, "metal");
}

IDirect3D9 *BO1Metal_Create9()
{
    @autoreleasepool
    {
        if (!EnsureDevice())
        {
            Log("no Metal device; using the default renderer");
            return nullptr;
        }
        return CreateD3D9();
    }
}
