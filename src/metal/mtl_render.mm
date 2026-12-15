// BOZportable Metal renderer: passes, clears, blits, draws and presenting; and the IDirect3D9 object.
// MetalFX before the Direct3D 9 headers (their "#define interface struct" breaks Objective-C headers)
#import <MetalFX/MetalFX.h>
#include "mtl_device.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <pthread.h>
#include <string>

namespace bo1mtl
{
static inline uint64_t CurrentTid()
{
    uint64_t tid = 0;
    pthread_threadid_np(nullptr, &tid);
    return tid;
}
// ---------------------------------------------------------------------------------------------------------------------
// built-in shaders: a full-target quad that clears (colour) or copies a texture
static const char *kUtilSource = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct QuadArgs { float4 uvRect; float4 color; float depth; float pad[3]; };
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut quad_vs(uint vid [[vertex_id]], constant QuadArgs &a [[buffer(0)]])
{
    float2 c = float2(float(vid & 1u), float(vid >> 1u));
    VOut o;
    o.pos = float4(c.x * 2.0 - 1.0, 1.0 - c.y * 2.0, a.depth, 1.0);
    o.uv = mix(a.uvRect.xy, a.uvRect.zw, c);
    return o;
}
fragment float4 color_fs(VOut i [[stage_in]], constant QuadArgs &a [[buffer(0)]]) { return a.color; }
fragment float4 tex_fs(VOut i [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]])
{
    return t.sample(s, i.uv);
}
fragment float4 gamma_fs(VOut i [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]],
                         constant float *ramp [[buffer(1)]])
{
    float4 c = saturate(t.sample(s, i.uv));
    uint3 ix = uint3(c.rgb * 255.0 + 0.5);
    return float4(ramp[ix.r], ramp[256 + ix.g], ramp[512 + ix.b], 1.0);
}
kernel void resolve_cs(texture2d_ms<float, access::read> src [[texture(0)]],
                       texture2d<float, access::write> dst [[texture(1)]],
                       uint2 gid [[thread_position_in_grid]])
{
    const uint w = dst.get_width(), h = dst.get_height();
    if (gid.x >= w || gid.y >= h)
        return;
    const uint n = src.get_num_samples();
    float4 c = float4(0.0);
    for (uint s = 0; s < n; ++s)
        c += src.read(gid, s);
    dst.write(c / float(n), gid);
}
)MSL";

struct QuadArgs
{
    float uvRect[4];
    float color[4];
    float depth;
    float pad[3];
};

static id<MTLLibrary> s_utilLib;
static std::map<std::string, id<MTLRenderPipelineState>> s_utilPipes;
static id<MTLComputePipelineState> s_resolvePipe;
static id<MTLSamplerState> s_linearClamp, s_pointClamp;

static bool UtilInit()
{
    if (s_utilLib)
        return true;
    NSError *err = nil;
    s_utilLib = [g_device newLibraryWithSource:[NSString stringWithUTF8String:kUtilSource] options:nil error:&err];
    if (!s_utilLib)
    {
        Log("built-in shaders failed to compile: %s", err ? [[err localizedDescription] UTF8String] : "?");
        return false;
    }
    MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
    sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
    sd.sAddressMode = sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
    s_linearClamp = [g_device newSamplerStateWithDescriptor:sd];
    sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterNearest;
    s_pointClamp = [g_device newSamplerStateWithDescriptor:sd];
    return true;
}

// colour: one colour attachment of `color` (fragment fn by name); depth-only: no fragment function
static id<MTLRenderPipelineState> UtilPipe(const char *frag, MTLPixelFormat color, MTLPixelFormat depth, uint32_t writeMask,
                                           NSUInteger samples = 1)
{
    if (!UtilInit())
        return nil;
    const std::string key = std::string(frag ? frag : "-") + "/" + std::to_string((int)color) + "/" +
                            std::to_string((int)depth) + "/" + std::to_string(writeMask) + "/" + std::to_string(samples);
    auto it = s_utilPipes.find(key);
    if (it != s_utilPipes.end())
        return it->second;
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.rasterSampleCount = samples;
    pd.vertexFunction = [s_utilLib newFunctionWithName:@"quad_vs"];
    if (frag)
        pd.fragmentFunction = [s_utilLib newFunctionWithName:[NSString stringWithUTF8String:frag]];
    if (color != MTLPixelFormatInvalid)
    {
        pd.colorAttachments[0].pixelFormat = color;
        MTLColorWriteMask m = MTLColorWriteMaskNone;
        if (writeMask & 1)
            m |= MTLColorWriteMaskRed;
        if (writeMask & 2)
            m |= MTLColorWriteMaskGreen;
        if (writeMask & 4)
            m |= MTLColorWriteMaskBlue;
        if (writeMask & 8)
            m |= MTLColorWriteMaskAlpha;
        pd.colorAttachments[0].writeMask = m;
    }
    if (depth != MTLPixelFormatInvalid)
    {
        pd.depthAttachmentPixelFormat = depth;
        if (depth == MTLPixelFormatDepth32Float_Stencil8 || depth == MTLPixelFormatStencil8)
            pd.stencilAttachmentPixelFormat = depth;
    }
    NSError *err = nil;
    id<MTLRenderPipelineState> ps = [g_device newRenderPipelineStateWithDescriptor:pd error:&err];
    if (!ps)
        Log("utility pipeline %s failed: %s", key.c_str(), err ? [[err localizedDescription] UTF8String] : "?");
    s_utilPipes[key] = ps;
    return ps;
}

static void ColorOf(D3DCOLOR c, float out[4])
{
    out[0] = ((c >> 16) & 0xFF) / 255.0f;
    out[1] = ((c >> 8) & 0xFF) / 255.0f;
    out[2] = (c & 0xFF) / 255.0f;
    out[3] = ((c >> 24) & 0xFF) / 255.0f;
}

static bool HasStencil(MTLPixelFormat f)
{
    return f == MTLPixelFormatDepth32Float_Stencil8 || f == MTLPixelFormatStencil8;
}

// ---------------------------------------------------------------------------------------------------------------------
// command buffers: one per frame across passes, blits, clears and resolves, committed on Present or explicit wait.
id<MTLCommandBuffer> Device::CurrentCommands()
{
    if (!m_cmd)
        m_cmd = [g_queue commandBuffer];
    return m_cmd;
}

id<MTLCommandBuffer> Device::BeginWork(bool *oneShot)
{
    if (HasPendingWork() && CurrentTid() == m_renderTid.load(std::memory_order_acquire))
    {
        EndPass(false);
        FlushPendingClears();
        *oneShot = false;
        return CurrentCommands();
    }
    *oneShot = true;
    return [g_queue commandBuffer];
}

void Device::EndWork(id<MTLCommandBuffer> cb, bool oneShot, size_t stagedBytes)
{
    if (oneShot)
    {
        [cb commit];
        return;
    }
    m_pendingUploadBytes += stagedBytes;
    if (m_pendingUploadBytes >= (32u << 20))
        CommitCommands(false);
}

void Device::CommitCommands(bool wait)
{
    EndPass(true);
    if (m_cmd)
    {
        id<MTLCommandBuffer> cb = m_cmd;
        m_cmd = nil;
        m_pendingUploadBytes = 0;
        TrackGpu(cb);
        [cb commit];
        if (wait)
            [cb waitUntilCompleted];
    }
}

id<MTLCommandBuffer> DeviceBeginWork(IDirect3DDevice9 *dev, bool *oneShot)
{
    if (dev)
        return static_cast<Device *>(dev)->BeginWork(oneShot);
    *oneShot = true;
    return [g_queue commandBuffer];
}

void DeviceEndWork(IDirect3DDevice9 *dev, id<MTLCommandBuffer> cb, bool oneShot, size_t stagedBytes)
{
    if (dev)
        static_cast<Device *>(dev)->EndWork(cb, oneShot, stagedBytes);
    else if (oneShot)
        [cb commit];
}

void DeviceFlushWork(IDirect3DDevice9 *dev, bool wait)
{
    if (dev)
        static_cast<Device *>(dev)->CommitCommands(wait);
}

void Device::EndPass(bool flushClears)
{
    const uint64_t t0 = SDL_GetTicksNS();
    struct T
    {
        uint64_t t0;
        ~T() { g_endPassNs += SDL_GetTicksNS() - t0; }
    } timer{ t0 };
    if (m_enc)
    {
        extern void RecordMsaaPassEnd(DrawCaches *dc, Surface *depth);
        RecordMsaaPassEnd(m_dc, m_depth);
        [m_enc endEncoding];
        m_enc = nil;
    }
    if (flushClears && m_pend.any)
        FlushPendingClears();
}

static MTLRenderPassDescriptor *PassFor(Surface *color, Surface *depth)
{
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    if (color)
    {
        color->MarkWritten();
        rp.colorAttachments[0].texture = color->Tex();
        rp.colorAttachments[0].level = color->m_level;
        rp.colorAttachments[0].slice = color->m_slice;
        rp.colorAttachments[0].loadAction = MTLLoadActionLoad;
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    }
    if (depth && depth->Tex())
    {
        depth->MarkWritten();
        ++depth->m_depthWriteGen;
        id<MTLTexture> t = depth->Tex();
        rp.depthAttachment.texture = t;
        rp.depthAttachment.loadAction = MTLLoadActionLoad;
        rp.depthAttachment.storeAction = MTLStoreActionStore;
        if (HasStencil(t.pixelFormat))
        {
            rp.stencilAttachment.texture = t;
            rp.stencilAttachment.loadAction = MTLLoadActionLoad;
            rp.stencilAttachment.storeAction = MTLStoreActionStore;
        }
    }
    return rp;
}

// pending clears that no pass picked up: encoded as a clear-only pass
void Device::FlushPendingClears()
{
    PendingClears p = m_pend;
    m_pend = PendingClears();
    if (!p.any)
        return;
    @autoreleasepool
    {
        for (int a = 0; a < 4; ++a)
            if (p.color[a] && p.colorSurf[a] && p.colorSurf[a]->Tex())
            {
                p.colorSurf[a]->MarkWritten();
                id<MTLTexture> t = p.colorSurf[a]->Tex();
                MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
                rp.colorAttachments[0].texture = t;
                rp.colorAttachments[0].level = p.colorSurf[a]->m_level;
                rp.colorAttachments[0].slice = p.colorSurf[a]->m_slice;
                rp.colorAttachments[0].loadAction = MTLLoadActionClear;
                rp.colorAttachments[0].clearColor = MTLClearColorMake(p.rgba[a][0], p.rgba[a][1], p.rgba[a][2], p.rgba[a][3]);
                rp.colorAttachments[0].storeAction = MTLStoreActionStore;
                // combine depth clear when sizes & sampleCounts match
                if ((p.depth || p.stencil) && p.depthSurf && p.depthSurf->Tex() &&
                    p.depthSurf->Tex().width == std::max<NSUInteger>(1, t.width >> p.colorSurf[a]->m_level) &&
                    p.depthSurf->Tex().height == std::max<NSUInteger>(1, t.height >> p.colorSurf[a]->m_level) &&
                    p.depthSurf->Tex().sampleCount == t.sampleCount)
                {
                    p.depthSurf->MarkWritten();
                    if (p.depth)
                        ++p.depthSurf->m_depthWriteGen;
                    id<MTLTexture> dt = p.depthSurf->Tex();
                    rp.depthAttachment.texture = dt;
                    rp.depthAttachment.loadAction = p.depth ? MTLLoadActionClear : MTLLoadActionLoad;
                    rp.depthAttachment.clearDepth = p.z;
                    rp.depthAttachment.storeAction = MTLStoreActionStore;
                    if (HasStencil(dt.pixelFormat))
                    {
                        rp.stencilAttachment.texture = dt;
                        rp.stencilAttachment.loadAction = p.stencil ? MTLLoadActionClear : MTLLoadActionLoad;
                        rp.stencilAttachment.clearStencil = p.s;
                        rp.stencilAttachment.storeAction = MTLStoreActionStore;
                    }
                    p.depth = p.stencil = false;
                }
                [[CurrentCommands() renderCommandEncoderWithDescriptor:rp] endEncoding];
            }
        if ((p.depth || p.stencil) && p.depthSurf && p.depthSurf->Tex())
        {
            MTLRenderPassDescriptor *rp = PassFor(nullptr, p.depthSurf);
            if (p.depth)
            {
                rp.depthAttachment.loadAction = MTLLoadActionClear;
                rp.depthAttachment.clearDepth = p.z;
            }
            if (p.stencil && rp.stencilAttachment.texture)
            {
                rp.stencilAttachment.loadAction = MTLLoadActionClear;
                rp.stencilAttachment.clearStencil = p.s;
            }
            [[CurrentCommands() renderCommandEncoderWithDescriptor:rp] endEncoding];
        }
    }
    for (int a = 0; a < 4; ++a)
        if (p.colorSurf[a])
            p.colorSurf[a]->Release();
    if (p.depthSurf)
        p.depthSurf->Release();
}

void Device::FlushPendingColorClear(DWORD index)
{
    if (index >= 4 || !m_pend.color[index])
        return;
    Surface *s = m_pend.colorSurf[index];
    m_pend.color[index] = false;
    m_pend.colorSurf[index] = nullptr;
    m_pend.RecomputeAny();
    if (s && s->Tex())
    {
        MTLRenderPassDescriptor *rp = PassFor(s, nullptr);
        rp.colorAttachments[0].loadAction = MTLLoadActionClear;
        rp.colorAttachments[0].clearColor =
            MTLClearColorMake(m_pend.rgba[index][0], m_pend.rgba[index][1], m_pend.rgba[index][2], m_pend.rgba[index][3]);
        [[CurrentCommands() renderCommandEncoderWithDescriptor:rp] endEncoding];
    }
    if (s)
        s->Release();
}

void Device::FlushPendingDepthClear()
{
    if (!m_pend.depth && !m_pend.stencil)
        return;
    Surface *s = m_pend.depthSurf;
    const bool d = m_pend.depth, st = m_pend.stencil;
    const float z = m_pend.z;
    const uint32_t sv = m_pend.s;
    m_pend.depth = m_pend.stencil = false;
    m_pend.depthSurf = nullptr;
    m_pend.RecomputeAny();
    if (s && s->Tex())
    {
        MTLRenderPassDescriptor *rp = PassFor(nullptr, s);
        if (d)
        {
            rp.depthAttachment.loadAction = MTLLoadActionClear;
            rp.depthAttachment.clearDepth = z;
        }
        if (st && rp.stencilAttachment.texture)
        {
            rp.stencilAttachment.loadAction = MTLLoadActionClear;
            rp.stencilAttachment.clearStencil = sv;
        }
        [[CurrentCommands() renderCommandEncoderWithDescriptor:rp] endEncoding];
    }
    if (s)
        s->Release();
}

// ---------------------------------------------------------------------------------------------------------------------
// clears (D3D9: clipped to the viewport, the scissor rect when enabled, and the rects given)
void Device::ClearTargets(DWORD count, const D3DRECT *rects, DWORD flags, D3DCOLOR color, float z, DWORD stencil)
{
    m_renderTid.store(CurrentTid(), std::memory_order_release);
    Surface *rt0 = m_rt[0];
    if (!rt0)
        return;
    EndPass(false);
    ++m_clearsThisFrame;
    RECT area = { (LONG)m_vp.X, (LONG)m_vp.Y, (LONG)(m_vp.X + m_vp.Width), (LONG)(m_vp.Y + m_vp.Height) };
    if (m_rs[D3DRS_SCISSORTESTENABLE])
    {
        area.left = std::max(area.left, m_scissor.left);
        area.top = std::max(area.top, m_scissor.top);
        area.right = std::min(area.right, m_scissor.right);
        area.bottom = std::min(area.bottom, m_scissor.bottom);
    }
    area.right = std::min<LONG>(area.right, (LONG)rt0->m_w);
    area.bottom = std::min<LONG>(area.bottom, (LONG)rt0->m_h);
    {
        // a clear of whole targets: deferred into the next pass's load action
        bool deferrable = !(count && rects) && area.left <= 0 && area.top <= 0 && area.right >= (LONG)rt0->m_w &&
                          area.bottom >= (LONG)rt0->m_h;
        if (deferrable && (flags & D3DCLEAR_TARGET))
            for (int a = 0; a < 4 && deferrable; ++a)
                if (m_rt[a] && m_rt[a]->Tex())
                    deferrable = (m_rs[a == 0 ? D3DRS_COLORWRITEENABLE : D3DRS_COLORWRITEENABLE1 + a - 1] & 0xF) == 0xF &&
                                 m_rt[a]->m_w == rt0->m_w && m_rt[a]->m_h == rt0->m_h;
        if (deferrable && (flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) && m_depth && m_depth->Tex())
            deferrable = m_depth->m_w == rt0->m_w && m_depth->m_h == rt0->m_h;
        if (deferrable)
        {
            float rgba[4];
            ColorOf(color, rgba);
            if (flags & D3DCLEAR_TARGET)
                for (int a = 0; a < 4; ++a)
                    if (m_rt[a] && m_rt[a]->Tex())
                    {
                        if (m_pend.color[a] && m_pend.colorSurf[a] != m_rt[a])
                            FlushPendingColorClear((DWORD)a);
                        m_pend.color[a] = true;
                        if (m_pend.colorSurf[a] != m_rt[a])
                        {
                            if (m_pend.colorSurf[a])
                                m_pend.colorSurf[a]->Release();
                            m_pend.colorSurf[a] = m_rt[a];
                            m_pend.colorSurf[a]->AddRef();
                        }
                        memcpy(m_pend.rgba[a], rgba, sizeof(rgba));
                        if (m_rt[a]->m_format == D3DFMT_X8R8G8B8 || m_rt[a]->m_format == D3DFMT_X8B8G8R8)
                            m_pend.rgba[a][3] = 1.0f;
                    }
            if ((flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) && m_depth)
            {
                if ((m_pend.depth || m_pend.stencil) && m_pend.depthSurf != m_depth)
                    FlushPendingDepthClear();
                if (m_pend.depthSurf != m_depth)
                {
                    if (m_pend.depthSurf)
                        m_pend.depthSurf->Release();
                    m_pend.depthSurf = m_depth;
                    m_pend.depthSurf->AddRef();
                }
                if (flags & D3DCLEAR_ZBUFFER)
                {
                    m_pend.depth = true;
                    m_pend.z = z;
                }
                if (flags & D3DCLEAR_STENCIL)
                {
                    m_pend.stencil = true;
                    m_pend.s = stencil & 0xFF;
                }
            }
            m_pend.RecomputeAny();
            return;
        }
    }
    FlushPendingClears();
    const DWORD n = (count && rects) ? count : 1;
    for (DWORD i = 0; i < n; ++i)
    {
        RECT r = area;
        if (count && rects)
        {
            r.left = std::max<LONG>(r.left, rects[i].x1);
            r.top = std::max<LONG>(r.top, rects[i].y1);
            r.right = std::min<LONG>(r.right, rects[i].x2);
            r.bottom = std::min<LONG>(r.bottom, rects[i].y2);
        }
        if (r.right <= r.left || r.bottom <= r.top)
            continue;
        const bool full = r.left == 0 && r.top == 0 && r.right == (LONG)rt0->m_w && r.bottom == (LONG)rt0->m_h;
        float rgba[4];
        ColorOf(color, rgba);

        // colour targets
        if (flags & D3DCLEAR_TARGET)
            for (int a = 0; a < 4; ++a)
            {
                Surface *s = m_rt[a];
                if (!s || !s->Tex())
                    continue;
                const DWORD wm = m_rs[a == 0 ? D3DRS_COLORWRITEENABLE : D3DRS_COLORWRITEENABLE1 + a - 1] & 0xF;
                MTLRenderPassDescriptor *rp = PassFor(s, nullptr);
                const bool fullMask = wm == 0xF;
                ColorOf(color, rgba);
                if (s->m_format == D3DFMT_X8R8G8B8 || s->m_format == D3DFMT_X8B8G8R8)
                    rgba[3] = 1.0f; // no alpha in the format: reads as 1 when blending
                if (full && fullMask)
                {
                    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
                    rp.colorAttachments[0].clearColor = MTLClearColorMake(rgba[0], rgba[1], rgba[2], rgba[3]);
                }
                id<MTLRenderCommandEncoder> e = [CurrentCommands() renderCommandEncoderWithDescriptor:rp];
                if (!(full && fullMask) && wm)
                {
                    id<MTLRenderPipelineState> ps = UtilPipe("color_fs", s->Tex().pixelFormat, MTLPixelFormatInvalid, wm, s->Tex().sampleCount);
                    if (ps)
                    {
                        QuadArgs qa = {};
                        memcpy(qa.color, rgba, sizeof(rgba));
                        [e setRenderPipelineState:ps];
                        [e setScissorRect:(MTLScissorRect){ (NSUInteger)r.left, (NSUInteger)r.top,
                                                            (NSUInteger)std::min<LONG>(r.right, s->m_w) - r.left,
                                                            (NSUInteger)std::min<LONG>(r.bottom, s->m_h) - r.top }];
                        [e setVertexBytes:&qa length:sizeof(qa) atIndex:0];
                        [e setFragmentBytes:&qa length:sizeof(qa) atIndex:0];
                        [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                    }
                }
                [e endEncoding];
            }

        // depth / stencil
        if ((flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) && m_depth && m_depth->Tex())
        {
            id<MTLTexture> dt = m_depth->Tex();
            const bool stencilFmt = HasStencil(dt.pixelFormat);
            const bool dFull = full && r.right == (LONG)m_depth->m_w && r.bottom == (LONG)m_depth->m_h;
            MTLRenderPassDescriptor *rp = PassFor(nullptr, m_depth);
            if (dFull)
            {
                if (flags & D3DCLEAR_ZBUFFER)
                {
                    rp.depthAttachment.loadAction = MTLLoadActionClear;
                    rp.depthAttachment.clearDepth = z;
                }
                if ((flags & D3DCLEAR_STENCIL) && stencilFmt)
                {
                    rp.stencilAttachment.loadAction = MTLLoadActionClear;
                    rp.stencilAttachment.clearStencil = stencil & 0xFF;
                }
            }
            id<MTLRenderCommandEncoder> e = [CurrentCommands() renderCommandEncoderWithDescriptor:rp];
            if (!dFull)
            {
                id<MTLRenderPipelineState> ps = UtilPipe(nullptr, MTLPixelFormatInvalid, dt.pixelFormat, 0, dt.sampleCount);
                if (ps)
                {
                    MTLDepthStencilDescriptor *dd = [MTLDepthStencilDescriptor new];
                    dd.depthCompareFunction = MTLCompareFunctionAlways;
                    dd.depthWriteEnabled = (flags & D3DCLEAR_ZBUFFER) != 0;
                    if (stencilFmt && (flags & D3DCLEAR_STENCIL))
                    {
                        MTLStencilDescriptor *st = [MTLStencilDescriptor new];
                        st.stencilCompareFunction = MTLCompareFunctionAlways;
                        st.depthStencilPassOperation = MTLStencilOperationReplace;
                        st.writeMask = 0xFF;
                        dd.frontFaceStencil = dd.backFaceStencil = st;
                    }
                    QuadArgs qa = {};
                    qa.depth = z;
                    [e setRenderPipelineState:ps];
                    [e setDepthStencilState:[g_device newDepthStencilStateWithDescriptor:dd]];
                    [e setStencilReferenceValue:stencil & 0xFF];
                    [e setScissorRect:(MTLScissorRect){ (NSUInteger)r.left, (NSUInteger)r.top,
                                                        (NSUInteger)std::min<LONG>(r.right, m_depth->m_w) - r.left,
                                                        (NSUInteger)std::min<LONG>(r.bottom, m_depth->m_h) - r.top }];
                    [e setVertexBytes:&qa length:sizeof(qa) atIndex:0];
                    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                }
            }
            [e endEncoding];
        }
    }
}

void Device::ClearSurface(Surface *s, const RECT *r, D3DCOLOR color)
{
    if (!s)
        return;
    if (!s->Tex())
    {
        // system memory: fill the CPU copy (32-bit formats only)
        if (RowPitch(s->m_format, 1) == 4)
        {
            const RECT rr = r ? *r : RECT{ 0, 0, (LONG)s->m_w, (LONG)s->m_h };
            for (LONG y = rr.top; y < rr.bottom; ++y)
                for (LONG x = rr.left; x < rr.right; ++x)
                    ((uint32_t *)(s->Cpu() + (size_t)y * s->Pitch()))[x] = color;
        }
        return;
    }
    const RECT rr = r ? *r : RECT{ 0, 0, (LONG)s->m_w, (LONG)s->m_h };
    const bool full = rr.left <= 0 && rr.top <= 0 && rr.right >= (LONG)s->m_w && rr.bottom >= (LONG)s->m_h;
    float rgba[4];
    ColorOf(color, rgba);
    MTLRenderPassDescriptor *rp = PassFor(s, nullptr);
    if (full)
    {
        rp.colorAttachments[0].loadAction = MTLLoadActionClear;
        rp.colorAttachments[0].clearColor = MTLClearColorMake(rgba[0], rgba[1], rgba[2], rgba[3]);
    }
    id<MTLRenderCommandEncoder> e = [CurrentCommands() renderCommandEncoderWithDescriptor:rp];
    if (!full)
        if (id<MTLRenderPipelineState> ps = UtilPipe("color_fs", s->Tex().pixelFormat, MTLPixelFormatInvalid, 0xF, s->Tex().sampleCount))
        {
            QuadArgs qa = {};
            memcpy(qa.color, rgba, sizeof(rgba));
            [e setRenderPipelineState:ps];
            [e setScissorRect:(MTLScissorRect){ (NSUInteger)std::max<LONG>(0, rr.left), (NSUInteger)std::max<LONG>(0, rr.top),
                                                (NSUInteger)(std::min<LONG>(rr.right, s->m_w) - std::max<LONG>(0, rr.left)),
                                                (NSUInteger)(std::min<LONG>(rr.bottom, s->m_h) - std::max<LONG>(0, rr.top)) }];
            [e setVertexBytes:&qa length:sizeof(qa) atIndex:0];
            [e setFragmentBytes:&qa length:sizeof(qa) atIndex:0];
            [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
        }
    [e endEncoding];
}

// compute MSAA resolve: reads each sample once and writes directly to a 1x target without re-storing MSAA
bool Device::ComputeResolve(id<MTLTexture> src, id<MTLTexture> dst)
{
    if (!src || !dst || !(src.usage & MTLTextureUsageShaderRead) || !(dst.usage & MTLTextureUsageShaderWrite))
        return false;
    if (!UtilInit())
        return false;
    if (!s_resolvePipe)
    {
        id<MTLFunction> fn = [s_utilLib newFunctionWithName:@"resolve_cs"];
        if (!fn)
            return false;
        NSError *err = nil;
        s_resolvePipe = [g_device newComputePipelineStateWithFunction:fn error:&err];
        if (!s_resolvePipe)
            return false;
    }
    id<MTLComputeCommandEncoder> ce = [CurrentCommands() computeCommandEncoder];
    [ce setComputePipelineState:s_resolvePipe];
    [ce setTexture:src atIndex:0];
    [ce setTexture:dst atIndex:1];
    const MTLSize tg = MTLSizeMake(16, 16, 1);
    const MTLSize grid = MTLSizeMake((dst.width + 15) / 16, (dst.height + 15) / 16, 1);
    [ce dispatchThreadgroups:grid threadsPerThreadgroup:tg];
    [ce endEncoding];
    return true;
}

// RESZ depth resolve: copies/resolves the current depth surface into a bound INTZ texture
void Device::ResolveDepth(Surface *src, id<MTLTexture> dst)
{
    if (!src || !src->Tex() || !dst)
        return;
    EndPass(false);
    FlushPendingClears();
    id<MTLTexture> st = src->Tex();
    if (st.width != dst.width || st.height != dst.height || st.pixelFormat != dst.pixelFormat)
        return;
    extern void RecordMsaaPredDepth(DrawCaches *dc, id<MTLTexture> tex);
    RecordMsaaPredDepth(m_dc, dst);
    // Skip if depth has not been written since we last resolved into this exact INTZ texture
    if (src->m_lastResolveDstTex == dst && src->m_lastResolveSrcGen == src->m_depthWriteGen &&
        Surface::TexWriteGen(dst) == src->m_lastResolveDstGen)
        return;
    if (st.sampleCount <= 1)
    {
        id<MTLBlitCommandEncoder> blit = [CurrentCommands() blitCommandEncoder];
        [blit copyFromTexture:st
                  sourceSlice:0
                  sourceLevel:0
                 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:MTLSizeMake(st.width, st.height, 1)
                    toTexture:dst
             destinationSlice:0
             destinationLevel:0
            destinationOrigin:MTLOriginMake(0, 0, 0)];
        [blit endEncoding];
        Surface::BumpTexWriteGen(dst);
        src->m_lastResolveDstTex = dst;
        src->m_lastResolveSrcGen = src->m_depthWriteGen;
        src->m_lastResolveDstGen = Surface::TexWriteGen(dst);
        return;
    }
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.depthAttachment.texture = st;
    rp.depthAttachment.loadAction = MTLLoadActionLoad;
    rp.depthAttachment.storeAction = MTLStoreActionStoreAndMultisampleResolve;
    rp.depthAttachment.resolveTexture = dst;
    rp.depthAttachment.depthResolveFilter = MTLMultisampleDepthResolveFilterSample0;
    if (HasStencil(st.pixelFormat))
    {
        rp.stencilAttachment.texture = st;
        rp.stencilAttachment.loadAction = MTLLoadActionLoad;
        rp.stencilAttachment.storeAction = MTLStoreActionStore;
    }
    [[CurrentCommands() renderCommandEncoderWithDescriptor:rp] endEncoding];
    Surface::BumpTexWriteGen(dst);
    src->m_lastResolveDstTex = dst;
    src->m_lastResolveSrcGen = src->m_depthWriteGen;
    src->m_lastResolveDstGen = Surface::TexWriteGen(dst);
}

// scaled copy between GPU surfaces: a textured quad into the destination rect
void Device::BlitScaled(Surface *src, const RECT &sr, Surface *dst, const RECT &dr, bool linear)
{
    id<MTLTexture> st = src->Resolved(), dt = dst->Tex();
    if (!st || !dt || GetFormat(src->m_format).depth || GetFormat(dst->m_format).depth)
        return; // a multisampled destination (the back buffer with MSAA) takes the quad in every sample
    const bool srcResolved = st != src->Tex();
    const NSUInteger srcLevel = srcResolved ? 0 : src->m_level, srcSlice = srcResolved ? 0 : src->m_slice;
    if (!(dt.usage & MTLTextureUsageRenderTarget))
    {
        static bool once;
        if (!once)
            Log("StretchRect into a texture that is not a render target is not supported yet");
        once = true;
        return;
    }
    const uint32_t wm = (dst->m_format == D3DFMT_X8R8G8B8 || dst->m_format == D3DFMT_X8B8G8R8) ? 0x7u : 0xFu;
    id<MTLRenderPipelineState> ps = UtilPipe("tex_fs", dt.pixelFormat, MTLPixelFormatInvalid, wm, dt.sampleCount);
    if (!ps)
        return;
    const float lw = (float)std::max<NSUInteger>(1, st.width >> srcLevel);
    const float lh = (float)std::max<NSUInteger>(1, st.height >> srcLevel);
    QuadArgs qa = {};
    qa.uvRect[0] = sr.left / lw;
    qa.uvRect[1] = sr.top / lh;
    qa.uvRect[2] = sr.right / lw;
    qa.uvRect[3] = sr.bottom / lh;
    id<MTLTexture> view = st;
    if (st.textureType == MTLTextureTypeCube || st.mipmapLevelCount > 1)
        view = [st newTextureViewWithPixelFormat:st.pixelFormat
                                     textureType:MTLTextureType2D
                                          levels:NSMakeRange(srcLevel, 1)
                                          slices:NSMakeRange(srcSlice, 1)];
    MTLRenderPassDescriptor *rp = PassFor(dst, nullptr);
    id<MTLRenderCommandEncoder> e = [CurrentCommands() renderCommandEncoderWithDescriptor:rp];
    [e setRenderPipelineState:ps];
    [e setViewport:(MTLViewport){ (double)dr.left, (double)dr.top, (double)(dr.right - dr.left),
                                  (double)(dr.bottom - dr.top), 0.0, 1.0 }];
    [e setVertexBytes:&qa length:sizeof(qa) atIndex:0];
    [e setFragmentTexture:view atIndex:0];
    [e setFragmentSamplerState:linear ? s_linearClamp : s_pointClamp atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    [e endEncoding];
}

// ---------------------------------------------------------------------------------------------------------------------
// MetalFX: the 3D scene drawn at Render Resolution, upscaled into the back buffer by Apple's spatial upscaler (the HUD
// is drawn on top at full size afterwards)
bool Device::UpscaleFX(Surface *src, Surface *dst, float sharpness)
{
    (void)sharpness;
    if (@available(macOS 13.0, *))
    {
        static id<MTLFXSpatialScaler> s_fx;
        static NSUInteger s_inW, s_inH, s_outW, s_outH;
        static MTLPixelFormat s_inFmt, s_outFmt;
        static bool s_unsupported, s_logged;
        if (s_unsupported || !src || !dst)
            return false;
        id<MTLTexture> st = src->Resolved(), dt = dst->Tex();
        if (!st || !dt || st.sampleCount > 1)
            return false;
        if (![MTLFXSpatialScalerDescriptor supportsDevice:g_device])
        {
            s_unsupported = true;
            Log("MetalFX: not supported on this GPU; plain stretch");
            return false;
        }
        if (!s_fx || s_inW != st.width || s_inH != st.height || s_outW != dt.width || s_outH != dt.height ||
            s_inFmt != st.pixelFormat || s_outFmt != dt.pixelFormat)
        {
            MTLFXSpatialScalerDescriptor *d = [MTLFXSpatialScalerDescriptor new];
            d.inputWidth = st.width;
            d.inputHeight = st.height;
            d.outputWidth = dt.width;
            d.outputHeight = dt.height;
            d.colorTextureFormat = st.pixelFormat;
            d.outputTextureFormat = dt.pixelFormat;
            d.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;
            s_fx = [d newSpatialScalerWithDevice:g_device];
            s_inW = st.width, s_inH = st.height, s_outW = dt.width, s_outH = dt.height;
            s_inFmt = st.pixelFormat, s_outFmt = dt.pixelFormat;
            s_logged = false;
            if (!s_fx)
            {
                s_unsupported = true;
                Log("MetalFX: could not make the upscaler (%lux%lu -> %lux%lu); plain stretch", (unsigned long)st.width,
                    (unsigned long)st.height, (unsigned long)dt.width, (unsigned long)dt.height);
                return false;
            }
        }
        if ((st.usage & s_fx.colorTextureUsage) != s_fx.colorTextureUsage)
        {
            if (!s_logged)
                Log("MetalFX: the scene texture does not allow it (usage %lx); plain stretch", (unsigned long)st.usage);
            s_logged = true;
            return false;
        }
        // MetalFX writes a single-sample private texture: straight into the back buffer when it is one, else into
        // this one, drawn into the (multisampled) back buffer after
        static id<MTLTexture> s_out;
        const bool direct = dt.sampleCount == 1 && dt.storageMode == MTLStorageModePrivate &&
                            (dt.usage & s_fx.outputTextureUsage) == s_fx.outputTextureUsage;
        if (!direct && (!s_out || s_out.width != dt.width || s_out.height != dt.height || s_out.pixelFormat != dt.pixelFormat))
        {
            MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:dt.pixelFormat
                                                                                          width:dt.width
                                                                                         height:dt.height
                                                                                      mipmapped:NO];
            td.storageMode = MTLStorageModePrivate;
            td.usage = s_fx.outputTextureUsage | MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
            s_out = [g_device newTextureWithDescriptor:td];
            if (!s_out)
                return false;
        }
        EndPass(false);
        FlushPendingClears();
        dst->MarkWritten();
        s_fx.colorTexture = st;
        s_fx.outputTexture = direct ? dt : s_out;
        s_fx.inputContentWidth = st.width;
        s_fx.inputContentHeight = st.height;
        [s_fx encodeToCommandBuffer:CurrentCommands()];
        if (!direct)
        {
            const uint32_t wm = (dst->m_format == D3DFMT_X8R8G8B8 || dst->m_format == D3DFMT_X8B8G8R8) ? 0x7u : 0xFu;
            id<MTLRenderPipelineState> ps = UtilPipe("tex_fs", dt.pixelFormat, MTLPixelFormatInvalid, wm, dt.sampleCount);
            if (!ps)
                return false;
            QuadArgs qa = {};
            qa.uvRect[2] = 1.0f;
            qa.uvRect[3] = 1.0f;
            MTLRenderPassDescriptor *rp = PassFor(dst, nullptr);
            id<MTLRenderCommandEncoder> e = [CurrentCommands() renderCommandEncoderWithDescriptor:rp];
            [e setRenderPipelineState:ps];
            [e setViewport:(MTLViewport){ 0.0, 0.0, (double)dt.width, (double)dt.height, 0.0, 1.0 }];
            [e setVertexBytes:&qa length:sizeof(qa) atIndex:0];
            [e setFragmentTexture:s_out atIndex:0];
            [e setFragmentSamplerState:s_pointClamp atIndex:0];
            [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            [e endEncoding];
        }
        if (!s_logged)
            Log("MetalFX: upscaling the scene %lux%lu -> %lux%lu", (unsigned long)st.width, (unsigned long)st.height,
                (unsigned long)dt.width, (unsigned long)dt.height);
        s_logged = true;
        return true;
    }
    return false;
}

extern "C" bool BO1Metal_UpscaleFX(IDirect3DSurface9 *src, IDirect3DSurface9 *dst, float sharpness)
{
    if (!src || !dst)
        return false;
    IDirect3DDevice9 *dev = nullptr;
    if (FAILED(dst->GetDevice(&dev)) || !dev)
        return false;
    const bool ok = static_cast<Device *>(dev)->UpscaleFX(static_cast<Surface *>(src), static_cast<Surface *>(dst), sharpness);
    dev->Release();
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// present: draw the back buffer into the layer's next drawable
HRESULT STDMETHODCALLTYPE Device::Present(const RECT *, const RECT *, HWND, const RGNDATA *)
{
    static uint64_t s_last;
    const uint64_t pt0 = SDL_GetTicksNS();
    if (s_last)
        g_frameIntervalNs += pt0 - s_last;
    s_last = pt0;
    struct T
    {
        uint64_t t0;
        ~T() { g_presentNs += SDL_GetTicksNS() - t0; }
    } ptimer{ pt0 };
    @autoreleasepool
    {
        m_renderTid.store(CurrentTid(), std::memory_order_release);
        EndPass();
        const uint64_t frame = ++m_frameCounter;
        if (frame == 1 || frame == 60 || frame % 300 == 0)
        {
            Log("frame %llu: %llu draws, %llu clears", (unsigned long long)frame, (unsigned long long)m_drawsThisFrame,
                (unsigned long long)m_clearsThisFrame);
            LogDrawStats();
        }
        m_drawsThisFrame = m_clearsThisFrame = 0;
        FrameStats();
        id<CAMetalDrawable> drawable = nil;
        if (g_layer && m_backBuffer && m_backBuffer->Tex())
        {
            int w = (int)m_pp.BackBufferWidth, h = (int)m_pp.BackBufferHeight;
            if (m_window)
                SDL_GetWindowSizeInPixels(m_window, &w, &h);
            if (w > 0 && h > 0)
            {
                if ((int)g_layer.drawableSize.width != w || (int)g_layer.drawableSize.height != h)
                    g_layer.drawableSize = CGSizeMake(w, h);
                g_layer.displaySyncEnabled = m_pp.PresentationInterval != D3DPRESENT_INTERVAL_IMMEDIATE;
                const uint64_t w0 = SDL_GetTicksNS();
                drawable = [g_layer nextDrawable];
                g_waitDrawableNs += SDL_GetTicksNS() - w0;
            }
        }
        if (drawable)
        {
            // the gamma ramp (SetGammaRamp: the game's brightness) is applied here; an identity ramp skips it
            bool identity = true;
            static float ramp[768];
            for (int k = 0; k < 256 && identity; ++k)
            {
                const int want = k * 257;
                identity = abs((int)m_gamma.red[k] - want) < 300 && abs((int)m_gamma.green[k] - want) < 300 &&
                           abs((int)m_gamma.blue[k] - want) < 300;
            }
            const bool allZero = m_gamma.red[255] == 0 && m_gamma.green[255] == 0 && m_gamma.blue[255] == 0;
            const bool useRamp = !identity && !allZero;
            id<MTLTexture> bbTex = m_backBuffer->Tex();
            id<MTLTexture> dstTex = drawable.texture;
            const bool sameSizeFmt = bbTex.width == dstTex.width && bbTex.height == dstTex.height &&
                                     bbTex.pixelFormat == dstTex.pixelFormat;
            if (!useRamp && sameSizeFmt && bbTex.sampleCount > 1)
            {
                if (m_backBuffer->m_tileResolve && m_backBuffer->m_tileResolveGen == m_backBuffer->m_writeGen &&
                    m_backBuffer->m_tileResolve.pixelFormat == dstTex.pixelFormat)
                {
                    id<MTLBlitCommandEncoder> blit = [CurrentCommands() blitCommandEncoder];
                    [blit copyFromTexture:m_backBuffer->m_tileResolve
                              sourceSlice:0
                              sourceLevel:0
                             sourceOrigin:MTLOriginMake(0, 0, 0)
                               sourceSize:MTLSizeMake(bbTex.width, bbTex.height, 1)
                                toTexture:dstTex
                         destinationSlice:0
                         destinationLevel:0
                        destinationOrigin:MTLOriginMake(0, 0, 0)];
                    [blit endEncoding];
                }
                else if ((dstTex.usage & MTLTextureUsageShaderWrite) && ComputeResolve(bbTex, dstTex))
                {
                    // Direct compute resolve into drawable.texture
                }
                else
                {
                    id<MTLTexture> tr = m_backBuffer->EnsureTileResolve(false);
                    if (tr && tr.pixelFormat == dstTex.pixelFormat && ComputeResolve(bbTex, tr))
                    {
                        m_backBuffer->m_tileResolveGen = m_backBuffer->m_writeGen;
                        id<MTLBlitCommandEncoder> blit = [CurrentCommands() blitCommandEncoder];
                        [blit copyFromTexture:tr
                                  sourceSlice:0
                                  sourceLevel:0
                                 sourceOrigin:MTLOriginMake(0, 0, 0)
                                   sourceSize:MTLSizeMake(bbTex.width, bbTex.height, 1)
                                    toTexture:dstTex
                             destinationSlice:0
                             destinationLevel:0
                            destinationOrigin:MTLOriginMake(0, 0, 0)];
                        [blit endEncoding];
                    }
                    else
                    {
                        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
                        rp.colorAttachments[0].texture = bbTex;
                        rp.colorAttachments[0].loadAction = MTLLoadActionLoad;
                        rp.colorAttachments[0].storeAction = MTLStoreActionStoreAndMultisampleResolve;
                        rp.colorAttachments[0].resolveTexture = dstTex;
                        [[CurrentCommands() renderCommandEncoderWithDescriptor:rp] endEncoding];
                    }
                }
            }
            else if (!useRamp && sameSizeFmt && bbTex.sampleCount == 1)
            {
                id<MTLBlitCommandEncoder> blit = [CurrentCommands() blitCommandEncoder];
                [blit copyFromTexture:bbTex
                          sourceSlice:0
                          sourceLevel:0
                         sourceOrigin:MTLOriginMake(0, 0, 0)
                           sourceSize:MTLSizeMake(bbTex.width, bbTex.height, 1)
                            toTexture:dstTex
                     destinationSlice:0
                     destinationLevel:0
                    destinationOrigin:MTLOriginMake(0, 0, 0)];
                [blit endEncoding];
            }
            else
            {
                if (useRamp)
                    for (int k = 0; k < 256; ++k)
                    {
                        ramp[k] = m_gamma.red[k] / 65535.0f;
                        ramp[256 + k] = m_gamma.green[k] / 65535.0f;
                        ramp[512 + k] = m_gamma.blue[k] / 65535.0f;
                    }
                id<MTLRenderPipelineState> ps =
                    UtilPipe(useRamp ? "gamma_fs" : "tex_fs", g_layer.pixelFormat, MTLPixelFormatInvalid, 0xF);
                id<MTLTexture> resolved = m_backBuffer->Resolved();
                MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
                rp.colorAttachments[0].texture = dstTex;
                rp.colorAttachments[0].loadAction = MTLLoadActionClear;
                rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
                rp.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLRenderCommandEncoder> e = [CurrentCommands() renderCommandEncoderWithDescriptor:rp];
                if (ps)
                {
                    QuadArgs qa = {};
                    qa.uvRect[2] = qa.uvRect[3] = 1.0f;
                    [e setRenderPipelineState:ps];
                    [e setVertexBytes:&qa length:sizeof(qa) atIndex:0];
                    [e setFragmentTexture:resolved atIndex:0];
                    [e setFragmentSamplerState:s_linearClamp atIndex:0];
                    if (useRamp)
                        [e setFragmentBytes:ramp length:sizeof(ramp) atIndex:1];
                    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                }
                [e endEncoding];
            }
            [CurrentCommands() presentDrawable:drawable];
        }
        id<MTLCommandBuffer> cb = CurrentCommands();
        m_cmd = nil;
        m_pendingUploadBytes = 0;
        FrameEnd(cb);
        TrackGpu(cb);
        [cb commit];
        FrameAdvance();
    }
    return D3D_OK;
}

// ---------------------------------------------------------------------------------------------------------------------
// IDirect3D9
class D3D9 final : public Unknown<IDirect3D9>
{
  public:
    HRESULT STDMETHODCALLTYPE RegisterSoftwareDevice(void *) override { return D3DERR_INVALIDCALL; }
    UINT STDMETHODCALLTYPE GetAdapterCount() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetAdapterIdentifier(UINT adapter, DWORD, D3DADAPTER_IDENTIFIER9 *id) override
    {
        if (adapter != 0 || !id)
            return D3DERR_INVALIDCALL;
        memset(id, 0, sizeof(*id));
        snprintf(id->Driver, sizeof(id->Driver), "BOZportable Metal");
        snprintf(id->Description, sizeof(id->Description), "%s (Metal)", [[g_device name] UTF8String]);
        snprintf(id->DeviceName, sizeof(id->DeviceName), "\\\\.\\DISPLAY1");
        id->VendorId = 0x106B; // Apple
        id->DeviceId = 0x0001;
        id->DriverVersion.QuadPart = 0x0009000000000000ll;
        return D3D_OK;
    }
    UINT STDMETHODCALLTYPE GetAdapterModeCount(UINT adapter, D3DFORMAT) override
    {
        return adapter == 0 ? (UINT)Modes().size() : 0;
    }
    HRESULT STDMETHODCALLTYPE EnumAdapterModes(UINT adapter, D3DFORMAT fmt, UINT mode, D3DDISPLAYMODE *m) override
    {
        const auto &modes = Modes();
        if (adapter != 0 || !m || mode >= modes.size())
            return D3DERR_INVALIDCALL;
        *m = modes[mode];
        m->Format = fmt == D3DFMT_UNKNOWN ? D3DFMT_X8R8G8B8 : fmt;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAdapterDisplayMode(UINT adapter, D3DDISPLAYMODE *m) override
    {
        if (adapter != 0 || !m)
            return D3DERR_INVALIDCALL;
        m->Width = 1920;
        m->Height = 1080;
        m->RefreshRate = 60;
        m->Format = D3DFMT_X8R8G8B8;
        if (const SDL_DisplayMode *dm = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay()))
        {
            m->Width = (UINT)(dm->w * dm->pixel_density);
            m->Height = (UINT)(dm->h * dm->pixel_density);
            m->RefreshRate = dm->refresh_rate > 0 ? (UINT)(dm->refresh_rate + 0.5f) : 60;
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE CheckDeviceType(UINT adapter, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, WINBOOL_) override
    {
        return adapter == 0 ? D3D_OK : D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE CheckDeviceFormat(UINT adapter, D3DDEVTYPE, D3DFORMAT, DWORD usage, D3DRESOURCETYPE type,
                                                D3DFORMAT fmt) override
    {
        if (adapter != 0)
            return D3DERR_INVALIDCALL;
        if (fmt == (D3DFORMAT)MAKEFOURCC('R', 'E', 'S', 'Z'))
            return (type == D3DRTYPE_SURFACE && (usage & D3DUSAGE_RENDERTARGET)) ? D3D_OK : D3DERR_NOTAVAILABLE;
        if (fmt == (D3DFORMAT)MAKEFOURCC('S', 'S', 'A', 'A'))
            return (type == D3DRTYPE_SURFACE && usage == 0) ? D3D_OK : D3DERR_NOTAVAILABLE;
        if (!FormatSupported(fmt))
            return D3DERR_NOTAVAILABLE;
        const FormatInfo &fi = GetFormat(fmt);
        if ((usage & D3DUSAGE_RENDERTARGET) && (fi.depth || fi.blockDim > 1))
            return D3DERR_NOTAVAILABLE;
        if ((usage & D3DUSAGE_DEPTHSTENCIL) && !fi.depth)
            return D3DERR_NOTAVAILABLE;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE CheckDeviceMultiSampleType(UINT adapter, D3DDEVTYPE, D3DFORMAT, WINBOOL_,
                                                         D3DMULTISAMPLE_TYPE ms, DWORD *quality) override
    {
        if (adapter != 0)
            return D3DERR_INVALIDCALL;
        if (quality)
            *quality = 1;
        if (ms <= D3DMULTISAMPLE_NONMASKABLE)
            return D3D_OK;
        return SampleCount(ms) == (uint32_t)ms ? D3D_OK : D3DERR_NOTAVAILABLE;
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
        memset(c, 0, sizeof(*c));
        c->DeviceType = type;
        c->AdapterOrdinal = 0;
        // capability bit fields: everything, except the texture restrictions (POW2 / SQUAREONLY must be clear)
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
        c->ExtentsAdjust = 0.0f;
        c->MaxTextureBlendStages = 8;
        c->MaxSimultaneousTextures = 8;
        c->MaxActiveLights = 8;
        c->MaxUserClipPlanes = 6;
        c->MaxVertexBlendMatrices = 4;
        c->MaxVertexBlendMatrixIndex = 0;
        c->MaxPointSize = 256.0f;
        c->MaxPrimitiveCount = 0x7FFFFF;
        c->MaxVertexIndex = 0x7FFFFF;
        c->MaxStreams = 16;
        c->MaxStreamStride = 508;
        c->VertexShaderVersion = D3DVS_VERSION(3, 0);
        c->MaxVertexShaderConst = 256;
        c->PixelShaderVersion = D3DPS_VERSION(3, 0);
        c->PixelShader1xMaxValue = 65504.0f;
        c->MasterAdapterOrdinal = 0;
        c->AdapterOrdinalInGroup = 0;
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
    HMONITOR STDMETHODCALLTYPE GetAdapterMonitor(UINT) override { return (HMONITOR)(uintptr_t)1; }
    HRESULT STDMETHODCALLTYPE CreateDevice(UINT adapter, D3DDEVTYPE, HWND focus, DWORD behavior,
                                           D3DPRESENT_PARAMETERS *pp, IDirect3DDevice9 **out) override
    {
        if (adapter != 0 || !pp || !out)
            return D3DERR_INVALIDCALL;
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
    static const std::vector<D3DDISPLAYMODE> &Modes()
    {
        static std::vector<D3DDISPLAYMODE> modes;
        if (!modes.empty())
            return modes;
        int count = 0;
        SDL_DisplayMode **list = SDL_GetFullscreenDisplayModes(SDL_GetPrimaryDisplay(), &count);
        for (int i = 0; list && i < count; ++i)
        {
            // each mode in pixels (a Retina "looks like 1024x640" mode is 2048x1280) and in points, as DXVK lists them
            for (int pass = 0; pass < 2; ++pass)
            {
                const float scale = pass == 0 ? list[i]->pixel_density : 1.0f;
                D3DDISPLAYMODE m = {};
                m.Width = (UINT)(list[i]->w * scale + 0.5f);
                m.Height = (UINT)(list[i]->h * scale + 0.5f);
                m.RefreshRate = list[i]->refresh_rate > 0 ? (UINT)(list[i]->refresh_rate + 0.5f) : 60;
                m.Format = D3DFMT_X8R8G8B8;
                bool dup = false;
                for (const auto &o : modes)
                    dup |= o.Width == m.Width && o.Height == m.Height && o.RefreshRate == m.RefreshRate;
                if (!dup)
                    modes.push_back(m);
            }
        }
        SDL_free(list);
        if (modes.empty())
            modes.push_back({ 1920, 1080, 60, D3DFMT_X8R8G8B8 });
        return modes;
    }
};

IDirect3D9 *CreateD3D9()
{
    Log("Direct3D 9 on Metal");
    return new D3D9();
}
} // namespace bo1mtl
