// BOZportable Metal renderer: draws. Translates the Direct3D 9 state at each draw into Metal objects (pipelines,
// depth-stencil states, samplers: all cached), opens a render pass on the current targets when needed, and issues
// the draw with its constants copied into a per-frame ring buffer.
#include "mtl_device.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <pthread.h>
#include <string>
#include <unordered_map>

#include <dispatch/dispatch.h>

namespace bo1mtl
{
// ---------------------------------------------------------------------------------------------------------------------
// per-frame ring buffer (constants, user-pointer vertices, rebuilt indices)
static const size_t kRingSize = 32u << 20;
static const int kRingSlots = 3;

struct Alloc
{
    id<MTLBuffer> buf;
    NSUInteger off;
    void *cpu;
};

static inline uint64_t Mix(uint64_t h, uint64_t v)
{
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h * 0xFF51AFD7ED558CCDull;
}

// a vertex layout: the declaration + vertex shader + stream strides it was built for
struct LayoutEntry
{
    MTLVertexDescriptor *vd = nil;
    VertexVariant vv;
    uint32_t streamsUsed = 0;
    uint64_t hash = 0;
    id<MTLFunction> vf = nil;
    bool perInstance[16] = {};
};

struct DrawCaches
{
    static const int kVisSlots = 4096;
    id<MTLBuffer> ring[kRingSlots];
    id<MTLBuffer> visBuf[kRingSlots];
    NSUInteger visUsed = 0;
    std::vector<std::weak_ptr<OcclusionState>> visSlotQueries[kRingSlots];
    int slot = 0;
    size_t used = 0;
    uint64_t frame = 0;
    dispatch_semaphore_t inFlight;

    std::unordered_map<uint64_t, LayoutEntry> layouts;
    std::unordered_map<uint64_t, id<MTLFunction>> pixelFns;
    std::unordered_map<uint64_t, id<MTLRenderPipelineState>> pipelines;
    std::unordered_map<uint64_t, id<MTLDepthStencilState>> dss;
    std::unordered_map<uint64_t, id<MTLSamplerState>> samplers;
    id<MTLTexture> dummy2D, dummyCube, dummy3D, dummyDepth;

    // dirty-cached per-draw objects (only refreshed when corresponding Device::m_dirty* flags are set)
    LayoutEntry *cachedLayout = nullptr;
    id<MTLFunction> cachedPf = nil;
    id<MTLTexture> cachedPsTex[16] = {};
    bool cachedPsCompare[16] = {};
    uint32_t cachedDepthMask = 0, cachedCompareMask = 0;
    id<MTLRenderPipelineState> cachedPipe = nil;
    int cachedTopo = -1;
    id<MTLDepthStencilState> cachedDss = nil;
    id<MTLSamplerState> cachedSamplers[20] = {};

    struct ConstCache
    {
        uint64_t gen = 0, frame = ~0ull;
        int count = 0;
        Alloc a = {};
    } vsC, psC;

    // what the open pass draws into
    MTLPixelFormat passColor[4] = {};
    D3DFORMAT passD3DColor[4] = {};
    MTLPixelFormat passDepth = MTLPixelFormatInvalid;
    bool passStencil = false;
    bool passSrgb = false;
    NSUInteger passW = 0, passH = 0, passSamples = 1;

    // state already set on the open encoder (reset when a pass begins)
    struct Bound
    {
        id<MTLRenderPipelineState> pipe;
        id<MTLDepthStencilState> dss;
        __unsafe_unretained id<MTLTexture> ftex[16];
        __unsafe_unretained id<MTLSamplerState> fsmp[16];
        __unsafe_unretained id<MTLTexture> vtex[4];
        __unsafe_unretained id<MTLSamplerState> vsmp[4];
        __unsafe_unretained id<MTLBuffer> vb[16];
        NSUInteger vbOff[16];
        int cull, fill;
        float bias, slope;
        uint32_t stencilRef;
        DWORD blendColor;
        MTLViewport vp;
        MTLScissorRect sc;
        DriverUniforms du;
        bool duSet;
        uint64_t vsConstGen, psConstGen, vsIbGen, psIbGen;
        int vsConstCount, psConstCount;
        bool visActive;
        uint64_t visSeq;
    } b;
    void ResetBound()
    {
        b.pipe = nil;
        b.dss = nil;
        for (auto &t : b.ftex)
            t = nil;
        for (auto &t : b.fsmp)
            t = nil;
        for (auto &t : b.vtex)
            t = nil;
        for (auto &t : b.vsmp)
            t = nil;
        for (auto &t : b.vb)
            t = nil;
        memset(b.vbOff, 0xFF, sizeof(b.vbOff));
        b.cull = b.fill = -1;
        b.bias = b.slope = -12345.0f;
        b.stencilRef = 0xFFFFFFFF;
        b.blendColor = 0x12345678;
        b.vp = MTLViewport{ -1, -1, -1, -1, -1, -1 };
        b.sc = MTLScissorRect{ 0, 0, 0, 0 };
        b.duSet = false;
        b.vsConstGen = b.psConstGen = b.vsIbGen = b.psIbGen = 0;
        b.vsConstCount = b.psConstCount = 0;
        b.visActive = false;
        b.visSeq = 0;
    }

    // statistics
    uint64_t skippedNoShader = 0, skippedFailed = 0;
    uint64_t drawNs = 0, passes = 0;
    uint64_t passDraws = 0;
    uint32_t msaaPassIdx = 0;
    uint32_t curMsaaIdx = ~0u;
    uint32_t lastEndedMsaaIdx = ~0u;
    bool passFullQuad = false;
    struct MsaaPassInfo
    {
        bool dense = false;
        id<MTLTexture> predColorTex = nil;
        UINT predColorLevel = 0, predColorSlice = 0;
        int colorObservedFrames = 0;
        bool colorHazard = false;
        id<MTLTexture> predDepthTex = nil;
        int depthObservedFrames = 0;
        bool depthHazard = false;
    };
    std::vector<MsaaPassInfo> msaaPassInfo;
    id<MTLTexture> curPredColorTex = nil;
    id<MTLTexture> curPredDepthTex = nil;
    id<MTLTexture> curPassResolvedDepth = nil;
    bool curPassColorHazard = false;
    bool curPassDepthHazard = false;
    std::atomic<uint64_t> gpuNs{ 0 };
    uint64_t statFrames = 0, statStartNs = 0;
    FILE *errLog = nullptr;

    Alloc Get(size_t size, size_t align = 256)
    {
        size_t off = (used + align - 1) & ~(align - 1);
        if (off + size > kRingSize)
        {
            // ring full this frame: a one-off buffer (kept alive by the command buffer that uses it)
            id<MTLBuffer> buf = [g_device newBufferWithLength:std::max<size_t>(size, 16) options:MTLResourceStorageModeShared];
            return { buf, 0, [buf contents] };
        }
        used = off + size;
        return { ring[slot], off, (uint8_t *)[ring[slot] contents] + off };
    }
};

static DrawCaches *Caches(DrawCaches *&dc)
{
    if (dc)
        return dc;
    dc = new DrawCaches();
    for (int k = 0; k < kRingSlots; ++k)
    {
        dc->ring[k] = [g_device newBufferWithLength:kRingSize options:MTLResourceStorageModeShared];
        dc->visBuf[k] = [g_device newBufferWithLength:DrawCaches::kVisSlots * sizeof(uint64_t)
                                              options:MTLResourceStorageModeShared];
        memset([dc->visBuf[k] contents], 0, DrawCaches::kVisSlots * sizeof(uint64_t));
    }
    dc->inFlight = dispatch_semaphore_create(kRingSlots - 1);
    auto dummy = [](MTLTextureType type, MTLPixelFormat fmt) {
        MTLTextureDescriptor *td = [MTLTextureDescriptor new];
        td.textureType = type;
        td.pixelFormat = fmt;
        td.width = td.height = 1;
        td.depth = 1;
        td.usage = MTLTextureUsageShaderRead;
        td.storageMode = fmt == MTLPixelFormatDepth32Float ? MTLStorageModePrivate : MTLStorageModeShared;
        id<MTLTexture> t = [g_device newTextureWithDescriptor:td];
        if (fmt != MTLPixelFormatDepth32Float)
        {
            const uint8_t px[4] = { 0, 0, 0, 255 }; // BGRA (0,0,0,1)
            const int slices = type == MTLTextureTypeCube ? 6 : 1;
            for (int sl = 0; sl < slices; ++sl)
                [t replaceRegion:MTLRegionMake3D(0, 0, 0, 1, 1, 1) mipmapLevel:0 slice:sl withBytes:px bytesPerRow:4 bytesPerImage:4];
        }
        return t;
    };
    dc->dummy2D = dummy(MTLTextureType2D, MTLPixelFormatBGRA8Unorm);
    dc->dummyCube = dummy(MTLTextureTypeCube, MTLPixelFormatBGRA8Unorm);
    dc->dummy3D = dummy(MTLTextureType3D, MTLPixelFormatBGRA8Unorm);
    dc->dummyDepth = dummy(MTLTextureType2D, MTLPixelFormatDepth32Float);
    return dc;
}

void RecordMsaaPassEnd(DrawCaches *dc, Surface *depth)
{
    if (!dc || dc->curMsaaIdx == ~0u)
        return;
    const uint32_t idx = dc->curMsaaIdx;
    if (idx >= dc->msaaPassInfo.size())
        dc->msaaPassInfo.resize(idx + 1);
    auto &mi = dc->msaaPassInfo[idx];
    mi.dense = (dc->passDraws >= 200 || (dc->passDraws <= 2 && dc->passFullQuad));
    if (dc->curPassColorHazard)
        mi.colorHazard = true;
    if (dc->curPassDepthHazard)
        mi.depthHazard = true;
    if (dc->curPassResolvedDepth && depth)
    {
        depth->m_lastResolveDstTex = dc->curPassResolvedDepth;
        depth->m_lastResolveSrcGen = depth->m_depthWriteGen;
        depth->m_lastResolveDstGen = Surface::TexWriteGen(dc->curPassResolvedDepth);
    }
    dc->curPassResolvedDepth = nil;
    dc->curPredColorTex = nil;
    dc->curPredDepthTex = nil;
    dc->curPassColorHazard = dc->curPassDepthHazard = false;
    dc->lastEndedMsaaIdx = idx;
    dc->curMsaaIdx = ~0u;
}

void RecordMsaaPredColor(DrawCaches *dc, id<MTLTexture> tex, UINT level, UINT slice)
{
    if (!dc || dc->lastEndedMsaaIdx == ~0u || dc->lastEndedMsaaIdx >= dc->msaaPassInfo.size())
        return;
    auto &mi = dc->msaaPassInfo[dc->lastEndedMsaaIdx];
    if (mi.predColorTex == tex && mi.predColorLevel == level && mi.predColorSlice == slice)
        ++mi.colorObservedFrames;
    else if (!mi.predColorTex || mi.colorObservedFrames == 0)
    {
        mi.predColorTex = tex;
        mi.predColorLevel = level;
        mi.predColorSlice = slice;
        mi.colorObservedFrames = 1;
    }
}

void RecordMsaaPredDepth(DrawCaches *dc, id<MTLTexture> tex)
{
    if (!dc || dc->lastEndedMsaaIdx == ~0u || dc->lastEndedMsaaIdx >= dc->msaaPassInfo.size())
        return;
    auto &mi = dc->msaaPassInfo[dc->lastEndedMsaaIdx];
    if (mi.predDepthTex == tex)
        ++mi.depthObservedFrames;
    else if (!mi.predDepthTex || mi.depthObservedFrames == 0)
    {
        mi.predDepthTex = tex;
        mi.depthObservedFrames = 1;
    }
}

void Device::DestroyDrawCaches()
{
    delete m_dc;
    m_dc = nullptr;
}

void Device::ResetDirty()
{
    m_dirtyLayout = m_dirtyPf = m_dirtyPipe = m_dirtyDss = true;
    m_dirtySamplers = 0xFFFFFu;
    m_dirtyTexMask = 0xFFFFu;
}

// called with the frame's last command buffer: frees the ring slot it used when the GPU is done, and moves to the
// next slot once that one is free
void Device::FrameEnd(id<MTLCommandBuffer> cb)
{
    DrawCaches *dc = Caches(m_dc);
    dispatch_semaphore_t sem = dc->inFlight;
    const uint64_t frame = g_frameIndex.load();
    [cb addCompletedHandler:^(id<MTLCommandBuffer>) {
        uint64_t prev = g_completedFrame.load();
        while (prev < frame && !g_completedFrame.compare_exchange_weak(prev, frame))
        {
        }
        dispatch_semaphore_signal(sem);
    }];
    ++g_frameIndex;
}

void Device::FrameAdvance()
{
    DrawCaches *dc = Caches(m_dc);
    dc->msaaPassIdx = 0;
    dc->curMsaaIdx = ~0u;
    dc->lastEndedMsaaIdx = ~0u;
    const uint64_t w0 = SDL_GetTicksNS();
    struct Acc
    {
        uint64_t w0;
        ~Acc() { g_waitFrameNs += SDL_GetTicksNS() - w0; }
    } acc{ w0 };
    if (dispatch_semaphore_wait(dc->inFlight, dispatch_time(DISPATCH_TIME_NOW, 2000000000ll)))
    {
        Log("waiting for the GPU (a frame is not finishing)");
        dispatch_semaphore_wait(dc->inFlight, DISPATCH_TIME_FOREVER);
        Log("GPU caught up");
    }
    dc->slot = (dc->slot + 1) % kRingSlots;
    dc->used = 0;
    dc->visUsed = 0;
    for (auto &wp : dc->visSlotQueries[dc->slot])
    {
        if (auto st = wp.lock())
        {
            uint64_t add = 0;
            auto &sp = st->spans;
            for (size_t i = 0; i < sp.size();)
            {
                if (sp[i].slot == dc->slot)
                {
                    if ([sp[i].cb status] == MTLCommandBufferStatusCompleted)
                        add += *(const uint64_t *)((const uint8_t *)[sp[i].buf contents] + sp[i].off);
                    sp[i] = sp.back();
                    sp.pop_back();
                }
                else
                {
                    ++i;
                }
            }
            st->resolved += add;
        }
    }
    dc->visSlotQueries[dc->slot].clear();
    memset([dc->visBuf[dc->slot] contents], 0, DrawCaches::kVisSlots * sizeof(uint64_t));
    ++dc->frame;
}

// ---------------------------------------------------------------------------------------------------------------------
// state translation
static MTLVertexFormat VertexFormat(int t)
{
    switch (t)
    {
    case D3DDECLTYPE_FLOAT1: return MTLVertexFormatFloat;
    case D3DDECLTYPE_FLOAT2: return MTLVertexFormatFloat2;
    case D3DDECLTYPE_FLOAT3: return MTLVertexFormatFloat3;
    case D3DDECLTYPE_FLOAT4: return MTLVertexFormatFloat4;
    case D3DDECLTYPE_D3DCOLOR: return MTLVertexFormatUChar4Normalized_BGRA;
    case D3DDECLTYPE_UBYTE4: return MTLVertexFormatUChar4;
    case D3DDECLTYPE_SHORT2: return MTLVertexFormatShort2;
    case D3DDECLTYPE_SHORT4: return MTLVertexFormatShort4;
    case D3DDECLTYPE_UBYTE4N: return MTLVertexFormatUChar4Normalized;
    case D3DDECLTYPE_SHORT2N: return MTLVertexFormatShort2Normalized;
    case D3DDECLTYPE_SHORT4N: return MTLVertexFormatShort4Normalized;
    case D3DDECLTYPE_USHORT2N: return MTLVertexFormatUShort2Normalized;
    case D3DDECLTYPE_USHORT4N: return MTLVertexFormatUShort4Normalized;
    case D3DDECLTYPE_UDEC3: return MTLVertexFormatUInt;
    case D3DDECLTYPE_DEC3N: return MTLVertexFormatInt1010102Normalized;
    case D3DDECLTYPE_FLOAT16_2: return MTLVertexFormatHalf2;
    case D3DDECLTYPE_FLOAT16_4: return MTLVertexFormatHalf4;
    default: return MTLVertexFormatInvalid;
    }
}

static MTLBlendFactor BlendFactor(DWORD b, bool alpha)
{
    switch (b)
    {
    case D3DBLEND_ZERO: return MTLBlendFactorZero;
    case D3DBLEND_ONE: return MTLBlendFactorOne;
    case D3DBLEND_SRCCOLOR: return alpha ? MTLBlendFactorSourceAlpha : MTLBlendFactorSourceColor;
    case D3DBLEND_INVSRCCOLOR: return alpha ? MTLBlendFactorOneMinusSourceAlpha : MTLBlendFactorOneMinusSourceColor;
    case D3DBLEND_SRCALPHA: return MTLBlendFactorSourceAlpha;
    case D3DBLEND_INVSRCALPHA: return MTLBlendFactorOneMinusSourceAlpha;
    case D3DBLEND_DESTALPHA: return MTLBlendFactorDestinationAlpha;
    case D3DBLEND_INVDESTALPHA: return MTLBlendFactorOneMinusDestinationAlpha;
    case D3DBLEND_DESTCOLOR: return alpha ? MTLBlendFactorDestinationAlpha : MTLBlendFactorDestinationColor;
    case D3DBLEND_INVDESTCOLOR: return alpha ? MTLBlendFactorOneMinusDestinationAlpha : MTLBlendFactorOneMinusDestinationColor;
    case D3DBLEND_SRCALPHASAT: return MTLBlendFactorSourceAlphaSaturated;
    case D3DBLEND_BLENDFACTOR: return alpha ? MTLBlendFactorBlendAlpha : MTLBlendFactorBlendColor;
    case D3DBLEND_INVBLENDFACTOR: return alpha ? MTLBlendFactorOneMinusBlendAlpha : MTLBlendFactorOneMinusBlendColor;
    default: return MTLBlendFactorOne;
    }
}

static MTLBlendOperation BlendOp(DWORD op)
{
    switch (op)
    {
    case D3DBLENDOP_SUBTRACT: return MTLBlendOperationSubtract;
    case D3DBLENDOP_REVSUBTRACT: return MTLBlendOperationReverseSubtract;
    case D3DBLENDOP_MIN: return MTLBlendOperationMin;
    case D3DBLENDOP_MAX: return MTLBlendOperationMax;
    default: return MTLBlendOperationAdd;
    }
}

static MTLCompareFunction CompareFn(DWORD f)
{
    switch (f)
    {
    case D3DCMP_NEVER: return MTLCompareFunctionNever;
    case D3DCMP_LESS: return MTLCompareFunctionLess;
    case D3DCMP_EQUAL: return MTLCompareFunctionEqual;
    case D3DCMP_LESSEQUAL: return MTLCompareFunctionLessEqual;
    case D3DCMP_GREATER: return MTLCompareFunctionGreater;
    case D3DCMP_NOTEQUAL: return MTLCompareFunctionNotEqual;
    case D3DCMP_GREATEREQUAL: return MTLCompareFunctionGreaterEqual;
    default: return MTLCompareFunctionAlways;
    }
}

static MTLStencilOperation StencilOp(DWORD op)
{
    switch (op)
    {
    case D3DSTENCILOP_ZERO: return MTLStencilOperationZero;
    case D3DSTENCILOP_REPLACE: return MTLStencilOperationReplace;
    case D3DSTENCILOP_INCRSAT: return MTLStencilOperationIncrementClamp;
    case D3DSTENCILOP_DECRSAT: return MTLStencilOperationDecrementClamp;
    case D3DSTENCILOP_INVERT: return MTLStencilOperationInvert;
    case D3DSTENCILOP_INCR: return MTLStencilOperationIncrementWrap;
    case D3DSTENCILOP_DECR: return MTLStencilOperationDecrementWrap;
    default: return MTLStencilOperationKeep;
    }
}

static MTLSamplerAddressMode AddressMode(DWORD a)
{
    switch (a)
    {
    case D3DTADDRESS_MIRROR: return MTLSamplerAddressModeMirrorRepeat;
    case D3DTADDRESS_CLAMP: return MTLSamplerAddressModeClampToEdge;
    case D3DTADDRESS_BORDER: return MTLSamplerAddressModeClampToBorderColor;
    case D3DTADDRESS_MIRRORONCE: return MTLSamplerAddressModeMirrorClampToEdge;
    default: return MTLSamplerAddressModeRepeat;
    }
}

static bool IsShadowFormat(D3DFORMAT f)
{
    // NVIDIA-style hardware shadow maps: sampling these depth formats compares (INTZ / DF24 read raw depth)
    return f == D3DFMT_D24S8 || f == D3DFMT_D24X8 || f == D3DFMT_D16 || f == D3DFMT_D32 || f == D3DFMT_D24FS8;
}

// the Metal texture and D3D format behind a bound D3D9 texture
static id<MTLTexture> TextureOf(IDirect3DBaseTexture9 *t, bool srgb, D3DFORMAT *fmt)
{
    *fmt = D3DFMT_UNKNOWN;
    if (!t)
        return nil;
    switch (t->GetType())
    {
    case D3DRTYPE_TEXTURE:
    {
        Texture *x = static_cast<Texture *>(static_cast<IDirect3DTexture9 *>(t));
        *fmt = x->m_format;
        return srgb ? x->SrgbTex() : x->Tex();
    }
    case D3DRTYPE_CUBETEXTURE:
    {
        CubeTexture *x = static_cast<CubeTexture *>(static_cast<IDirect3DCubeTexture9 *>(t));
        *fmt = x->m_format;
        return srgb ? x->SrgbTex() : x->Tex();
    }
    case D3DRTYPE_VOLUMETEXTURE:
    {
        VolumeTexture *x = static_cast<VolumeTexture *>(static_cast<IDirect3DVolumeTexture9 *>(t));
        *fmt = x->m_format;
        return srgb ? x->SrgbTex() : x->Tex();
    }
    default: return nil;
    }
}

id<MTLSamplerState> Device::SamplerFor(int slot, bool compare)
{
    DrawCaches *dc = m_dc;
    const auto &st = m_ss[slot];
    const DWORD minF = st[D3DSAMP_MINFILTER], magF = st[D3DSAMP_MAGFILTER], mipF = st[D3DSAMP_MIPFILTER];
    const DWORD aniso = (minF == D3DTEXF_ANISOTROPIC || magF == D3DTEXF_ANISOTROPIC)
                            ? std::max<DWORD>(1, std::min<DWORD>(16, st[D3DSAMP_MAXANISOTROPY]))
                            : 1;
    const DWORD border = st[D3DSAMP_BORDERCOLOR];
    const int borderKind = border == 0xFFFFFFFF ? 2 : (border >> 24) == 0xFF ? 1 : 0;
    uint64_t key = (uint64_t)(st[D3DSAMP_ADDRESSU] & 7) | (uint64_t)(st[D3DSAMP_ADDRESSV] & 7) << 3 |
                   (uint64_t)(st[D3DSAMP_ADDRESSW] & 7) << 6 | (uint64_t)(minF & 7) << 9 | (uint64_t)(magF & 7) << 12 |
                   (uint64_t)(mipF & 7) << 15 | (uint64_t)aniso << 18 | (uint64_t)borderKind << 23 |
                   (uint64_t)(st[D3DSAMP_MAXMIPLEVEL] & 0xF) << 25 | (uint64_t)compare << 30;
    auto it = dc->samplers.find(key);
    if (it != dc->samplers.end())
        return it->second;
    MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
    sd.sAddressMode = AddressMode(st[D3DSAMP_ADDRESSU]);
    sd.tAddressMode = AddressMode(st[D3DSAMP_ADDRESSV]);
    sd.rAddressMode = AddressMode(st[D3DSAMP_ADDRESSW]);
    sd.minFilter = minF >= D3DTEXF_LINEAR ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    sd.magFilter = magF >= D3DTEXF_LINEAR ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    sd.mipFilter = mipF == D3DTEXF_NONE ? MTLSamplerMipFilterNotMipmapped
                   : mipF == D3DTEXF_POINT ? MTLSamplerMipFilterNearest
                                           : MTLSamplerMipFilterLinear;
    sd.maxAnisotropy = aniso;
    sd.borderColor = borderKind == 2 ? MTLSamplerBorderColorOpaqueWhite
                     : borderKind == 1 ? MTLSamplerBorderColorOpaqueBlack
                                       : MTLSamplerBorderColorTransparentBlack;
    sd.lodMinClamp = (float)st[D3DSAMP_MAXMIPLEVEL];
    if (compare)
    {
        sd.compareFunction = MTLCompareFunctionLessEqual;
        sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear; // hardware PCF
        sd.mipFilter = MTLSamplerMipFilterNotMipmapped;
        sd.maxAnisotropy = 1;
    }
    id<MTLSamplerState> s = [g_device newSamplerStateWithDescriptor:sd];
    dc->samplers[key] = s;
    return s;
}

id<MTLDepthStencilState> Device::DepthStencilState()
{
    DrawCaches *dc = m_dc;
    const bool zOn = m_rs[D3DRS_ZENABLE] != D3DZB_FALSE && dc->passDepth != MTLPixelFormatInvalid;
    const bool sOn = m_rs[D3DRS_STENCILENABLE] && dc->passStencil;
    const bool twoSided = sOn && m_rs[D3DRS_TWOSIDEDSTENCILMODE];
    uint64_t key = (uint64_t)zOn | (uint64_t)(zOn && m_rs[D3DRS_ZWRITEENABLE]) << 1 | (uint64_t)(m_rs[D3DRS_ZFUNC] & 15) << 2;
    if (sOn)
    {
        key |= 1ull << 6 | (uint64_t)twoSided << 7 | (uint64_t)(m_rs[D3DRS_STENCILFUNC] & 15) << 8 |
               (uint64_t)(m_rs[D3DRS_STENCILFAIL] & 15) << 12 | (uint64_t)(m_rs[D3DRS_STENCILZFAIL] & 15) << 16 |
               (uint64_t)(m_rs[D3DRS_STENCILPASS] & 15) << 20 | (uint64_t)(m_rs[D3DRS_STENCILMASK] & 0xFF) << 24 |
               (uint64_t)(m_rs[D3DRS_STENCILWRITEMASK] & 0xFF) << 32;
        if (twoSided)
            key |= (uint64_t)(m_rs[D3DRS_CCW_STENCILFUNC] & 15) << 40 | (uint64_t)(m_rs[D3DRS_CCW_STENCILFAIL] & 15) << 44 |
                   (uint64_t)(m_rs[D3DRS_CCW_STENCILZFAIL] & 15) << 48 | (uint64_t)(m_rs[D3DRS_CCW_STENCILPASS] & 15) << 52;
    }
    auto it = dc->dss.find(key);
    if (it != dc->dss.end())
        return it->second;
    MTLDepthStencilDescriptor *dd = [MTLDepthStencilDescriptor new];
    dd.depthCompareFunction = zOn ? CompareFn(m_rs[D3DRS_ZFUNC]) : MTLCompareFunctionAlways;
    dd.depthWriteEnabled = zOn && m_rs[D3DRS_ZWRITEENABLE];
    if (sOn)
    {
        auto make = [&](DWORD fn, DWORD fail, DWORD zfail, DWORD pass) {
            MTLStencilDescriptor *sd = [MTLStencilDescriptor new];
            sd.stencilCompareFunction = CompareFn(fn);
            sd.stencilFailureOperation = StencilOp(fail);
            sd.depthFailureOperation = StencilOp(zfail);
            sd.depthStencilPassOperation = StencilOp(pass);
            sd.readMask = m_rs[D3DRS_STENCILMASK] & 0xFF;
            sd.writeMask = m_rs[D3DRS_STENCILWRITEMASK] & 0xFF;
            return sd;
        };
        // D3D9's front faces are clockwise ones (the encoder is told the same)
        dd.frontFaceStencil = make(m_rs[D3DRS_STENCILFUNC], m_rs[D3DRS_STENCILFAIL], m_rs[D3DRS_STENCILZFAIL], m_rs[D3DRS_STENCILPASS]);
        dd.backFaceStencil = twoSided ? make(m_rs[D3DRS_CCW_STENCILFUNC], m_rs[D3DRS_CCW_STENCILFAIL],
                                             m_rs[D3DRS_CCW_STENCILZFAIL], m_rs[D3DRS_CCW_STENCILPASS])
                                      : dd.frontFaceStencil;
    }
    id<MTLDepthStencilState> s = [g_device newDepthStencilStateWithDescriptor:dd];
    dc->dss[key] = s;
    return s;
}

// ---------------------------------------------------------------------------------------------------------------------
// render pass on the current targets
bool Device::BeginPass(bool srgbWrite, bool wantDepth)
{
    @autoreleasepool
    {
        return BeginPassInner(srgbWrite, wantDepth);
    }
}

bool Device::BeginPassInner(bool srgbWrite, bool wantDepth)
{
    uint64_t tid = 0;
    pthread_threadid_np(nullptr, &tid);
    m_renderTid.store(tid, std::memory_order_release);
    DrawCaches *dc = Caches(m_dc);
    if (m_enc && dc->passSrgb == srgbWrite && (!wantDepth || dc->passDepth != MTLPixelFormatInvalid))
        return true;
    if (m_enc)
    {
        RecordMsaaPassEnd(dc, m_depth);
        [m_enc endEncoding];
        m_enc = nil;
    }
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    NSUInteger w = 0, h = 0;
    dc->curMsaaIdx = ~0u;
    dc->lastEndedMsaaIdx = ~0u;
    dc->passFullQuad = false;
    dc->curPredColorTex = nil;
    dc->curPredDepthTex = nil;
    dc->curPassResolvedDepth = nil;
    dc->curPassColorHazard = dc->curPassDepthHazard = false;
    for (int a = 0; a < 4; ++a)
    {
        dc->passColor[a] = MTLPixelFormatInvalid;
        dc->passD3DColor[a] = D3DFMT_UNKNOWN;
        Surface *s = m_rt[a];
        id<MTLTexture> t = s ? s->Tex() : nil;
        if (!t)
            continue;
        s->MarkWritten();
        const MTLPixelFormat baseFmt = t.pixelFormat;
        if (srgbWrite && SrgbFormat(t.pixelFormat) != t.pixelFormat)
        {
            if (!s->m_srgbView || s->m_srgbView.parentTexture != t)
                s->m_srgbView = [t newTextureViewWithPixelFormat:SrgbFormat(t.pixelFormat)];
            if (s->m_srgbView)
                t = s->m_srgbView;
        }
        rp.colorAttachments[a].texture = t;
        rp.colorAttachments[a].level = s->m_level;
        rp.colorAttachments[a].slice = s->m_slice;
        rp.colorAttachments[a].loadAction = MTLLoadActionLoad;
        if (m_pend.color[a] && m_pend.colorSurf[a] == s)
        {
            rp.colorAttachments[a].loadAction = MTLLoadActionClear;
            rp.colorAttachments[a].clearColor =
                MTLClearColorMake(m_pend.rgba[a][0], m_pend.rgba[a][1], m_pend.rgba[a][2], m_pend.rgba[a][3]);
        }
        rp.colorAttachments[a].storeAction = MTLStoreActionStore;
        if (a == 0 && t.sampleCount > 1 && s->m_pool == D3DPOOL_DEFAULT && !GetFormat(s->m_format).depth &&
            s->m_level == 0 && s->m_slice == 0)
        {
            dc->curMsaaIdx = dc->msaaPassIdx++;
            if (dc->curMsaaIdx < dc->msaaPassInfo.size())
            {
                const auto &mi = dc->msaaPassInfo[dc->curMsaaIdx];
                dc->curPredColorTex = mi.predColorTex;
                dc->curPredDepthTex = mi.predDepthTex;
                if (mi.dense)
                {
                    // Use direct predColorTex if observed hazard-free for >= 2 frames; else safe scratch m_tileResolve
                    id<MTLTexture> direct = nil;
                    if (!mi.colorHazard && mi.colorObservedFrames >= 2 && mi.predColorTex &&
                        mi.predColorTex.width == t.width && mi.predColorTex.height == t.height &&
                        mi.predColorTex.pixelFormat == baseFmt && mi.predColorTex.sampleCount == 1)
                    {
                        direct = mi.predColorTex;
                    }
                    if (direct)
                    {
                        id<MTLTexture> resolveView = direct;
                        if (srgbWrite && SrgbFormat(direct.pixelFormat) != direct.pixelFormat)
                            resolveView = [direct newTextureViewWithPixelFormat:SrgbFormat(direct.pixelFormat)];
                        rp.colorAttachments[0].storeAction = MTLStoreActionStoreAndMultisampleResolve;
                        rp.colorAttachments[0].resolveTexture = resolveView;
                        rp.colorAttachments[0].resolveLevel = mi.predColorLevel;
                        rp.colorAttachments[0].resolveSlice = mi.predColorSlice;
                        Surface::BumpTexWriteGen(direct);
                        s->m_lastResolveDstTex = direct;
                        s->m_lastResolveSrcGen = s->m_writeGen;
                        s->m_lastResolveDstGen = Surface::TexWriteGen(direct);
                        s->m_lastResolveDstLevel = mi.predColorLevel;
                        s->m_lastResolveDstSlice = mi.predColorSlice;
                    }
                    else if (id<MTLTexture> rtex = s->EnsureTileResolve(srgbWrite))
                    {
                        rp.colorAttachments[0].storeAction = MTLStoreActionStoreAndMultisampleResolve;
                        rp.colorAttachments[0].resolveTexture = rtex;
                        rp.colorAttachments[0].resolveLevel = 0;
                        rp.colorAttachments[0].resolveSlice = 0;
                        s->m_tileResolveGen = s->m_writeGen;
                    }
                }
            }
        }
        dc->passColor[a] = t.pixelFormat;
        dc->passD3DColor[a] = s->m_format;
        const NSUInteger lw = std::max<NSUInteger>(1, t.width >> s->m_level), lh = std::max<NSUInteger>(1, t.height >> s->m_level);
        w = w ? std::min(w, lw) : lw;
        h = h ? std::min(h, lh) : lh;
    }
    dc->passDepth = MTLPixelFormatInvalid;
    dc->passStencil = false;
    if (wantDepth && m_depth && m_depth->Tex())
    {
        m_depth->MarkWritten();
        id<MTLTexture> t = m_depth->Tex();
        const bool matchDepth = m_pend.depthSurf == m_depth;
        if (m_pend.depth && matchDepth)
            ++m_depth->m_depthWriteGen;
        rp.depthAttachment.texture = t;
        rp.depthAttachment.loadAction = (m_pend.depth && matchDepth) ? MTLLoadActionClear : MTLLoadActionLoad;
        rp.depthAttachment.clearDepth = m_pend.z;
        rp.depthAttachment.storeAction = MTLStoreActionStore;
        if (t.sampleCount > 1 && dc->curMsaaIdx < dc->msaaPassInfo.size())
        {
            const auto &mi = dc->msaaPassInfo[dc->curMsaaIdx];
            if (mi.dense && !mi.depthHazard && mi.depthObservedFrames >= 2 && mi.predDepthTex &&
                mi.predDepthTex.width == t.width && mi.predDepthTex.height == t.height &&
                mi.predDepthTex.pixelFormat == t.pixelFormat && mi.predDepthTex.sampleCount == 1)
            {
                rp.depthAttachment.storeAction = MTLStoreActionStoreAndMultisampleResolve;
                rp.depthAttachment.resolveTexture = mi.predDepthTex;
                rp.depthAttachment.depthResolveFilter = MTLMultisampleDepthResolveFilterSample0;
                Surface::BumpTexWriteGen(mi.predDepthTex);
                dc->curPassResolvedDepth = mi.predDepthTex;
            }
        }
        dc->passDepth = t.pixelFormat;
        if (t.pixelFormat == MTLPixelFormatDepth32Float_Stencil8)
        {
            rp.stencilAttachment.texture = t;
            rp.stencilAttachment.loadAction = (m_pend.stencil && matchDepth) ? MTLLoadActionClear : MTLLoadActionLoad;
            rp.stencilAttachment.clearStencil = m_pend.s;
            rp.stencilAttachment.storeAction = MTLStoreActionStore;
            dc->passStencil = true;
        }
        w = w ? std::min<NSUInteger>(w, t.width) : t.width;
        h = h ? std::min<NSUInteger>(h, t.height) : t.height;
    }
    if (!w || !h)
        return false;
    if (dc->passColor[0] == MTLPixelFormatInvalid && dc->passDepth == MTLPixelFormatInvalid)
        return false;
    // consume only the pending clears whose attachments were actually opened in this pass
    for (int a = 0; a < 4; ++a)
        if (rp.colorAttachments[a].texture && m_pend.color[a] && m_pend.colorSurf[a] == m_rt[a])
        {
            m_pend.color[a] = false;
            if (m_pend.colorSurf[a])
                m_pend.colorSurf[a]->Release();
            m_pend.colorSurf[a] = nullptr;
        }
    if (rp.depthAttachment.texture && m_pend.depthSurf == m_depth)
    {
        m_pend.depth = m_pend.stencil = false;
        if (m_pend.depthSurf)
            m_pend.depthSurf->Release();
        m_pend.depthSurf = nullptr;
    }
    m_pend.RecomputeAny();
    rp.renderTargetWidth = w;
    rp.renderTargetHeight = h;
    dc->passW = w;
    dc->passH = h;
    dc->passSrgb = srgbWrite;
    dc->passSamples = 1;
    for (int a = 0; a < 4; ++a)
        if (rp.colorAttachments[a].texture)
            dc->passSamples = rp.colorAttachments[a].texture.sampleCount;
    if (rp.depthAttachment.texture && !rp.colorAttachments[0].texture)
        dc->passSamples = rp.depthAttachment.texture.sampleCount;
    rp.visibilityResultBuffer = dc->visBuf[dc->slot];
    m_enc = [CurrentCommands() renderCommandEncoderWithDescriptor:rp];
    [m_enc setFrontFacingWinding:MTLWindingClockwise];
    ++dc->passes;
    dc->passDraws = 0;
    dc->ResetBound();
    m_dirtyPipe = m_dirtyDss = true;
    return m_enc != nil;
}

// ---------------------------------------------------------------------------------------------------------------------
// shaders
static void LogShaderFailure(DrawCaches *dc, Shader &sh, const char *what, const std::string &msl, const char *err)
{
    Log("%s shader %016llx: %s", what, (unsigned long long)sh.m_hash, err);
    if (!dc->errLog)
        dc->errLog = fopen("metal_shader_errors.txt", "w");
    if (dc->errLog)
    {
        fprintf(dc->errLog, "==== %s shader %016llx: %s\n%s\n", what, (unsigned long long)sh.m_hash, err, msl.c_str());
        fflush(dc->errLog);
    }
}

static id<MTLFunction> CompileVariant(DrawCaches *dc, Shader &sh, const std::string &key, bool pixel,
                                      const VertexVariant *vv, const PixelVariant *pv)
{
    auto it = sh.m_variants.find(key);
    if (it != sh.m_variants.end())
        return it->second;
    std::string msl;
    ShaderInfo info;
    const bool ok = pixel ? TranslatePixelShader((const uint32_t *)sh.m_code.data(), sh.m_code.size(), *pv, msl, info)
                          : TranslateVertexShader((const uint32_t *)sh.m_code.data(), sh.m_code.size(), *vv, msl, info);
    id<MTLFunction> fn = nil;
    if (!ok)
        LogShaderFailure(dc, sh, pixel ? "pixel" : "vertex", msl, info.error.c_str());
    else
    {
        static int s_compiles;
        const uint64_t t0 = SDL_GetTicks();
        MTLCompileOptions *opt = [MTLCompileOptions new];
        opt.fastMathEnabled = YES;
        NSError *err = nil;
        id<MTLLibrary> lib = [g_device newLibraryWithSource:[NSString stringWithUTF8String:msl.c_str()] options:opt error:&err];
        if (lib)
            fn = [lib newFunctionWithName:@"main0"];
        if (!fn)
            LogShaderFailure(dc, sh, pixel ? "pixel" : "vertex", msl, err ? [[err localizedDescription] UTF8String] : "no main0");
        ++s_compiles;
        const uint64_t ms = SDL_GetTicks() - t0;
        if (ms > 200 || s_compiles % 100 == 1)
            Log("compiled %d shader variants (last: %s %016llx, %llu ms)", s_compiles, pixel ? "ps" : "vs",
                (unsigned long long)sh.m_hash, (unsigned long long)ms);
    }
    sh.m_variants[key] = fn;
    return fn;
}

// FVF -> vertex elements (draws without a declaration)
static void ElementsFromFVF(DWORD fvf, std::vector<D3DVERTEXELEMENT9> &out)
{
    WORD off = 0;
    auto add = [&](BYTE type, BYTE usage, BYTE index, WORD size) {
        out.push_back({ 0, off, type, D3DDECLMETHOD_DEFAULT, usage, index });
        off += size;
    };
    switch (fvf & D3DFVF_POSITION_MASK)
    {
    case D3DFVF_XYZ: add(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION, 0, 12); break;
    case D3DFVF_XYZRHW: add(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITIONT, 0, 16); break;
    case D3DFVF_XYZW: add(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITION, 0, 16); break;
    default: break;
    }
    if (fvf & D3DFVF_NORMAL)
        add(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_NORMAL, 0, 12);
    if (fvf & D3DFVF_PSIZE)
        add(D3DDECLTYPE_FLOAT1, D3DDECLUSAGE_PSIZE, 0, 4);
    if (fvf & D3DFVF_DIFFUSE)
        add(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 0, 4);
    if (fvf & D3DFVF_SPECULAR)
        add(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 1, 4);
    const int texCount = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    for (int t = 0; t < texCount; ++t)
    {
        const int f = (fvf >> (16 + t * 2)) & 3;
        if (f == 0)
            add(D3DDECLTYPE_FLOAT2, D3DDECLUSAGE_TEXCOORD, t, 8);
        else if (f == 1)
            add(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_TEXCOORD, t, 12);
        else if (f == 2)
            add(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_TEXCOORD, t, 16);
        else
            add(D3DDECLTYPE_FLOAT1, D3DDECLUSAGE_TEXCOORD, t, 4);
    }
}

static UINT VertexCount(D3DPRIMITIVETYPE t, UINT prims)
{
    switch (t)
    {
    case D3DPT_POINTLIST: return prims;
    case D3DPT_LINELIST: return prims * 2;
    case D3DPT_LINESTRIP: return prims + 1;
    case D3DPT_TRIANGLELIST: return prims * 3;
    case D3DPT_TRIANGLESTRIP:
    case D3DPT_TRIANGLEFAN: return prims + 2;
    default: return 0;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// the vertex layout for the current declaration / shader / strides (cached: built once per combination)
LayoutEntry *Device::Layout(Shader &vs, const ShaderInfo &vi, bool up, UINT upStride)
{
    DrawCaches *dc = m_dc;
    const bool instanced = (m_streams[0].freq & D3DSTREAMSOURCE_INDEXEDDATA) != 0;
    // by content, not address: a freed shader / declaration's address can come back as a different one
    uint64_t key = Mix(Mix(Mix(0, vs.m_hash), m_decl ? static_cast<VertexDecl *>(m_decl)->m_hash : 0), m_decl ? 0 : m_fvf);
    key = Mix(key, up ? 0x10000ull | upStride : 0);
    if (!up)
        for (int st = 0; st < 16; ++st)
            if (m_streams[st].vb || m_streams[st].stride)
                key = Mix(key, (uint64_t)st << 32 | m_streams[st].stride | (instanced ? (uint64_t)(m_streams[st].freq >> 30) << 20 : 0));
    auto it = dc->layouts.find(key);
    if (it != dc->layouts.end())
        return &it->second;

    @autoreleasepool
    {
        LayoutEntry le;
        std::vector<D3DVERTEXELEMENT9> fvfElems;
        const std::vector<D3DVERTEXELEMENT9> *elems = nullptr;
        if (m_decl)
            elems = &static_cast<VertexDecl *>(m_decl)->m_elems;
        else if (m_fvf)
        {
            ElementsFromFVF(m_fvf, fvfElems);
            elems = &fvfElems;
        }
        le.vv.inputTypes.resize(vi.inputs.size(), -1);
        MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];
        uint64_t lh = 0;
        for (size_t k = 0; k < vi.inputs.size(); ++k)
        {
            const auto &in = vi.inputs[k];
            const D3DVERTEXELEMENT9 *e = nullptr;
            if (elems)
                for (const auto &x : *elems)
                    if (x.Usage == in.sem.usage && x.UsageIndex == in.sem.index)
                    {
                        e = &x;
                        break;
                    }
            if (!e || e->Stream >= 16)
                continue;
            const MTLVertexFormat f = VertexFormat(e->Type);
            if (f == MTLVertexFormatInvalid)
                continue;
            le.vv.inputTypes[k] = e->Type;
            vd.attributes[in.reg].format = f;
            vd.attributes[in.reg].offset = e->Offset;
            vd.attributes[in.reg].bufferIndex = kBufVertex0 + e->Stream;
            le.streamsUsed |= 1u << e->Stream;
            lh = Mix(lh, (uint64_t)in.reg << 40 | (uint64_t)e->Type << 32 | (uint64_t)e->Offset << 8 | e->Stream);
        }
        for (int st = 0; st < 16; ++st)
        {
            if (!(le.streamsUsed & (1u << st)))
                continue;
            const UINT stride = up ? upStride : m_streams[st].stride;
            MTLVertexBufferLayoutDescriptor *ld = vd.layouts[kBufVertex0 + st];
            le.perInstance[st] = instanced && (m_streams[st].freq & D3DSTREAMSOURCE_INSTANCEDATA);
            if (stride == 0)
            {
                ld.stride = 0;
                ld.stepFunction = MTLVertexStepFunctionConstant;
                ld.stepRate = 0;
            }
            else
            {
                ld.stride = stride;
                ld.stepFunction = le.perInstance[st] ? MTLVertexStepFunctionPerInstance : MTLVertexStepFunctionPerVertex;
                ld.stepRate = 1;
            }
            lh = Mix(lh, (uint64_t)st << 33 | (uint64_t)le.perInstance[st] << 32 | stride);
        }
        le.vd = vd;
        le.hash = lh;
        std::string vsKey;
        for (int t : le.vv.inputTypes)
            vsKey += std::to_string(t) + ",";
        le.vf = CompileVariant(dc, vs, vsKey, false, &le.vv, nullptr);
        return &(dc->layouts[key] = le);
    }
}

HRESULT Device::Draw(D3DPRIMITIVETYPE type, UINT startVertex, UINT primCount, bool indexed, INT baseVertex, UINT startIndex,
                     UINT upStride, const void *upVerts, UINT upVertCount, const void *upIndices, D3DFORMAT upIndexFormat)
{
    if (!primCount)
        return D3D_OK;
    // AMD RESZ depth resolve trigger (R_ResolveIntZ_PC in rb_backend.cpp): resolve m_depth into bound INTZ texture
    if (upVerts && type == D3DPT_POINTLIST && primCount == 1)
    {
        if (m_rs[D3DRS_POINTSIZE] == 0x7FA05000u || m_rs[D3DRS_POINTSIZE] == 0x7FA00000u)
        {
            IDirect3DBaseTexture9 *tex0 = m_tex[0];
            if (tex0 && tex0->GetType() == D3DRTYPE_TEXTURE)
            {
                Texture *t = static_cast<Texture *>(static_cast<IDirect3DTexture9 *>(tex0));
                ResolveDepth(m_depth, t->Tex());
            }
            return D3D_OK;
        }
        if (m_rs[D3DRS_POINTSIZE] == 0u)
            return D3D_OK; // arming dummy draw right before RESZ
    }
    DrawCaches *dc = Caches(m_dc);
    const uint64_t t0 = SDL_GetTicksNS();
    struct Timer
    {
        DrawCaches *dc;
        uint64_t t0;
        ~Timer() { dc->drawNs += SDL_GetTicksNS() - t0; }
    } timer{ dc, t0 };

    if (indexed && m_ib && !upIndices)
        ((IndexBuffer *)m_ib)->m_b.m_usedSinceDiscard = true;
    ++m_drawsThisFrame;

    if (!m_vs || !m_ps)
    {
        ++dc->skippedNoShader; // fixed function: the engine draws everything with shaders
        return D3D_OK;
    }
    Shader &vs = static_cast<VertexShader *>(m_vs)->m_s;
    Shader &ps = static_cast<PixelShader *>(m_ps)->m_s;
    const ShaderInfo &vi = vs.Info();
    const ShaderInfo &pi = ps.Info();
    if (!vi.ok || !pi.ok)
    {
        ++dc->skippedFailed;
        return D3D_OK;
    }
    LayoutEntry *le;
    if (upVerts)
        le = Layout(vs, vi, true, upStride);
    else
    {
        if (m_dirtyLayout || !dc->cachedLayout)
        {
            dc->cachedLayout = Layout(vs, vi, false, 0);
            m_dirtyLayout = false;
            m_dirtyPipe = true;
        }
        le = dc->cachedLayout;
    }
    if (!le->vf)
    {
        ++dc->skippedFailed;
        return D3D_OK;
    }
    if (!upVerts)
        for (uint32_t sm = le->streamsUsed; sm; sm &= sm - 1)
        {
            const int st = __builtin_ctz(sm);
            if (m_streams[st].vb)
                ((VertexBuffer *)m_streams[st].vb)->m_b.m_usedSinceDiscard = true;
        }
    const bool instanced = (m_streams[0].freq & D3DSTREAMSOURCE_INDEXEDDATA) != 0;
    const UINT instances = instanced ? std::max<UINT>(1, m_streams[0].freq & 0x3FFFFF) : 1;

    // pixel shader variant & textures: only resolve dirty sampler slots used by ps
    const uint32_t texToUpdate = (m_dirtyPf || !dc->cachedPf) ? pi.samplersUsed : (m_dirtyTexMask & pi.samplersUsed);
    if (texToUpdate)
    {
        const uint32_t oldCmp = dc->cachedCompareMask;
        const uint32_t oldDepth = dc->cachedDepthMask;
        uint32_t depthMask = m_dirtyPf ? 0u : (oldDepth & ~texToUpdate);
        uint32_t compareMask = m_dirtyPf ? 0u : (oldCmp & ~texToUpdate);
        for (uint32_t m = texToUpdate; m; m &= m - 1)
        {
            const int k = __builtin_ctz(m);
            D3DFORMAT fmt;
            id<MTLTexture> t = TextureOf(m_tex[k], m_ss[k][D3DSAMP_SRGBTEXTURE] != 0, &fmt);
            const int want = pi.samplerType[k];
            if (t)
            {
                const MTLTextureType tt = t.textureType;
                if (((want == 3) != (tt == MTLTextureTypeCube)) || ((want == 4) != (tt == MTLTextureType3D)))
                    t = nil;
            }
            bool isCmp = false;
            if (t && want == 2 && GetFormat(fmt).depth)
            {
                depthMask |= 1u << k;
                if (IsShadowFormat(fmt))
                {
                    compareMask |= 1u << k;
                    isCmp = true;
                }
            }
            dc->cachedPsCompare[k] = isCmp;
            dc->cachedPsTex[k] = t;
        }
        m_dirtyTexMask &= ~pi.samplersUsed;
        dc->cachedDepthMask = depthMask;
        dc->cachedCompareMask = compareMask;
        if (oldCmp != compareMask)
            m_dirtySamplers |= oldCmp ^ compareMask;
        if (depthMask != oldDepth || compareMask != oldCmp)
            m_dirtyPf = true;
    }
    if (m_dirtyPf || !dc->cachedPf)
    {
        const uint32_t depthMask = dc->cachedDepthMask & pi.samplersUsed;
        const uint32_t compareMask = dc->cachedCompareMask & pi.samplersUsed;
        const bool alphaTest = m_rs[D3DRS_ALPHATESTENABLE] != 0 && m_rs[D3DRS_ALPHAFUNC] != D3DCMP_ALWAYS;
        const uint64_t pfKey = Mix(Mix(Mix(Mix(ps.m_hash, vs.m_hash), depthMask), compareMask), alphaTest);
        auto it = dc->pixelFns.find(pfKey);
        if (it != dc->pixelFns.end())
            dc->cachedPf = it->second;
        else
        {
            @autoreleasepool
            {
                PixelVariant pv;
                pv.provided = vi.varyings;
                pv.depthSamplers = depthMask;
                pv.compareSamplers = compareMask;
                pv.srgbWrite = false;
                pv.alphaTest = alphaTest;
                std::string psKey;
                for (const Semantic &sm : pv.provided)
                    psKey += std::to_string(sm.usage) + "_" + std::to_string(sm.index) + ",";
                psKey += "|" + std::to_string(depthMask) + "|" + std::to_string(compareMask) + (alphaTest ? "|at" : "");
                dc->cachedPf = CompileVariant(dc, ps, psKey, true, nullptr, &pv);
            }
            dc->pixelFns[pfKey] = dc->cachedPf;
        }
        m_dirtyPf = false;
        m_dirtyPipe = true;
    }
    id<MTLFunction> pf = dc->cachedPf;
    if (!pf)
    {
        ++dc->skippedFailed;
        return D3D_OK;
    }

    // the pass (hardware _sRGB texture view handles sRGB writes after linear-space blending)
    bool srgbPass = m_rs[D3DRS_SRGBWRITEENABLE] != 0;
    if (srgbPass && m_rt[0] && m_rt[0]->Tex())
        srgbPass = SrgbFormat(m_rt[0]->Tex().pixelFormat) != m_rt[0]->Tex().pixelFormat;
    else
        srgbPass = false;
    const bool wantDepth =
        m_depth && m_depth->Tex() &&
        (m_rs[D3DRS_ZENABLE] != D3DZB_FALSE || m_rs[D3DRS_STENCILENABLE] != 0 ||
         ((m_pend.depth || m_pend.stencil) && m_pend.depthSurf == m_depth) || !m_rt[0] || !m_rt[0]->Tex());
    if (!BeginPass(srgbPass, wantDepth))
        return D3D_OK;

    const bool blend = m_rs[D3DRS_ALPHABLENDENABLE] != 0;
    const int topo = type == D3DPT_POINTLIST ? 0 : (type == D3DPT_LINELIST || type == D3DPT_LINESTRIP) ? 1 : 2;
    id<MTLRenderPipelineState> pipe;
    if (!m_dirtyPipe && !upVerts && dc->cachedPipe && dc->cachedTopo == topo)
        pipe = dc->cachedPipe;
    else
    {
        DWORD srcB = m_rs[D3DRS_SRCBLEND], dstB = m_rs[D3DRS_DESTBLEND];
        if (srcB == D3DBLEND_BOTHSRCALPHA)
            srcB = D3DBLEND_SRCALPHA, dstB = D3DBLEND_INVSRCALPHA;
        else if (srcB == D3DBLEND_BOTHINVSRCALPHA)
            srcB = D3DBLEND_INVSRCALPHA, dstB = D3DBLEND_SRCALPHA;
        const bool sepAlpha = m_rs[D3DRS_SEPARATEALPHABLENDENABLE] != 0;
        const DWORD srcA = sepAlpha ? m_rs[D3DRS_SRCBLENDALPHA] : srcB, dstA = sepAlpha ? m_rs[D3DRS_DESTBLENDALPHA] : dstB;
        const DWORD opC = m_rs[D3DRS_BLENDOP], opA = sepAlpha ? m_rs[D3DRS_BLENDOPALPHA] : opC;
        DWORD wm[4];
        for (int a = 0; a < 4; ++a)
        {
            wm[a] = m_rs[a == 0 ? D3DRS_COLORWRITEENABLE : D3DRS_COLORWRITEENABLE1 + a - 1] & 0xF;
            if (dc->passD3DColor[a] == D3DFMT_X8R8G8B8 || dc->passD3DColor[a] == D3DFMT_X8B8G8R8)
                wm[a] &= 7; // no alpha in the format: D3D9 keeps it at 1 (the clear writes 1)
        }
        const bool atoc = dc->passSamples > 1 && m_rs[D3DRS_ADAPTIVETESS_Y] != 0;
        uint64_t pk = Mix(Mix((uint64_t)(uintptr_t)(__bridge void *)le->vf, (uint64_t)(uintptr_t)(__bridge void *)pf), le->hash);
        pk = Mix(pk, (uint64_t)dc->passColor[0] | (uint64_t)dc->passColor[1] << 16 | (uint64_t)dc->passColor[2] << 32 |
                         (uint64_t)dc->passColor[3] << 48);
        pk = Mix(pk, (uint64_t)dc->passDepth | (uint64_t)dc->passSamples << 16 | (uint64_t)topo << 24 |
                         (uint64_t)blend << 28 | (uint64_t)atoc << 29);
        if (blend)
            pk = Mix(pk, (uint64_t)srcB | (uint64_t)dstB << 5 | (uint64_t)srcA << 10 | (uint64_t)dstA << 15 |
                             (uint64_t)opC << 20 | (uint64_t)opA << 24);
        pk = Mix(pk, wm[0] | wm[1] << 4 | wm[2] << 8 | wm[3] << 12);
        auto pit = dc->pipelines.find(pk);
        if (pit != dc->pipelines.end())
            pipe = pit->second;
        else
        {
            @autoreleasepool
            {
                MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
                pd.vertexFunction = le->vf;
                pd.fragmentFunction = pf;
                pd.vertexDescriptor = le->vd;
                pd.rasterSampleCount = dc->passSamples;
                pd.alphaToCoverageEnabled = atoc ? YES : NO;
                for (int a = 0; a < 4; ++a)
                {
                    if (dc->passColor[a] == MTLPixelFormatInvalid)
                        continue;
                    MTLRenderPipelineColorAttachmentDescriptor *ca = pd.colorAttachments[a];
                    ca.pixelFormat = dc->passColor[a];
                    ca.writeMask = (wm[a] & 1 ? MTLColorWriteMaskRed : 0) | (wm[a] & 2 ? MTLColorWriteMaskGreen : 0) |
                                   (wm[a] & 4 ? MTLColorWriteMaskBlue : 0) | (wm[a] & 8 ? MTLColorWriteMaskAlpha : 0);
                    if (blend)
                    {
                        ca.blendingEnabled = YES;
                        ca.sourceRGBBlendFactor = BlendFactor(srcB, false);
                        ca.destinationRGBBlendFactor = BlendFactor(dstB, false);
                        ca.rgbBlendOperation = BlendOp(opC);
                        ca.sourceAlphaBlendFactor = BlendFactor(srcA, true);
                        ca.destinationAlphaBlendFactor = BlendFactor(dstA, true);
                        ca.alphaBlendOperation = BlendOp(opA);
                    }
                }
                if (dc->passDepth != MTLPixelFormatInvalid)
                {
                    pd.depthAttachmentPixelFormat = dc->passDepth;
                    if (dc->passStencil)
                        pd.stencilAttachmentPixelFormat = dc->passDepth;
                }
                pd.inputPrimitiveTopology = topo == 0   ? MTLPrimitiveTopologyClassPoint
                                            : topo == 1 ? MTLPrimitiveTopologyClassLine
                                                        : MTLPrimitiveTopologyClassTriangle;
                NSError *err = nil;
                pipe = [g_device newRenderPipelineStateWithDescriptor:pd error:&err];
                if (!pipe)
                {
                    const char *msg = err ? [[err localizedDescription] UTF8String] : "?";
                    Log("pipeline (vs %016llx, ps %016llx) failed: %s", (unsigned long long)vs.m_hash,
                        (unsigned long long)ps.m_hash, msg);
                    if (!dc->errLog)
                        dc->errLog = fopen("metal_shader_errors.txt", "w");
                    if (dc->errLog)
                    {
                        fprintf(dc->errLog, "==== pipeline vs %016llx ps %016llx: %s\n", (unsigned long long)vs.m_hash,
                                (unsigned long long)ps.m_hash, msg);
                        fflush(dc->errLog);
                    }
                }
                dc->pipelines[pk] = pipe;
            }
        }
        if (!upVerts)
        {
            dc->cachedPipe = pipe;
            dc->cachedTopo = topo;
            m_dirtyPipe = false;
        }
    }
    if (!pipe)
    {
        ++dc->skippedFailed;
        return D3D_OK;
    }

    // encoder state (only what changed since the last draw in this pass)
    const uint64_t encodeStart = SDL_GetTicksNS();
    struct EncT
    {
        uint64_t t0;
        ~EncT() { g_encodeNs += SDL_GetTicksNS() - t0; }
    } encTimer{ encodeStart };
    id<MTLRenderCommandEncoder> e = m_enc;
    DrawCaches::Bound &b = dc->b;
    if (b.pipe != pipe)
    {
        [e setRenderPipelineState:pipe];
        b.pipe = pipe;
    }
    if (m_dirtyDss || !dc->cachedDss)
    {
        dc->cachedDss = DepthStencilState();
        m_dirtyDss = false;
    }
    id<MTLDepthStencilState> dss = dc->cachedDss;
    if (b.dss != dss)
    {
        [e setDepthStencilState:dss];
        b.dss = dss;
    }
    if (b.stencilRef != (m_rs[D3DRS_STENCILREF] & 0xFF))
    {
        b.stencilRef = m_rs[D3DRS_STENCILREF] & 0xFF;
        [e setStencilReferenceValue:b.stencilRef];
    }
    if (blend && b.blendColor != m_rs[D3DRS_BLENDFACTOR])
    {
        const D3DCOLOR bf = b.blendColor = m_rs[D3DRS_BLENDFACTOR];
        [e setBlendColorRed:((bf >> 16) & 0xFF) / 255.0f
                      green:((bf >> 8) & 0xFF) / 255.0f
                       blue:(bf & 0xFF) / 255.0f
                      alpha:((bf >> 24) & 0xFF) / 255.0f];
    }
    {
        const DWORD cullRs = m_rs[D3DRS_CULLMODE];
        const int cull = cullRs == D3DCULL_CW ? 1 : cullRs == D3DCULL_CCW ? 2 : 0;
        if (b.cull != cull)
        {
            b.cull = cull;
            [e setCullMode:cull == 1 ? MTLCullModeFront : cull == 2 ? MTLCullModeBack : MTLCullModeNone];
        }
        const int fill = m_rs[D3DRS_FILLMODE] == D3DFILL_WIREFRAME ? 1 : 0;
        if (b.fill != fill)
        {
            b.fill = fill;
            [e setTriangleFillMode:fill ? MTLTriangleFillModeLines : MTLTriangleFillModeFill];
        }
        float bias, slope;
        memcpy(&bias, &m_rs[D3DRS_DEPTHBIAS], 4);
        memcpy(&slope, &m_rs[D3DRS_SLOPESCALEDEPTHBIAS], 4);
        if (b.bias != bias || b.slope != slope)
        {
            b.bias = bias;
            b.slope = slope;
            [e setDepthBias:bias * 16777216.0f slopeScale:slope clamp:0.0f];
        }
    }
    {
        // viewport and scissor (Metal wants both inside the pass)
        const double vx = std::min<double>(m_vp.X, dc->passW), vy = std::min<double>(m_vp.Y, dc->passH);
        const double vw = std::min<double>(m_vp.Width, dc->passW - vx), vh = std::min<double>(m_vp.Height, dc->passH - vy);
        const MTLViewport vp = { vx, vy, std::max(1.0, vw), std::max(1.0, vh), m_vp.MinZ, m_vp.MaxZ };
        if (memcmp(&vp, &b.vp, sizeof(vp)))
        {
            b.vp = vp;
            [e setViewport:vp];
        }
        NSUInteger sx = 0, sy = 0, sw = dc->passW, sh = dc->passH;
        if (m_rs[D3DRS_SCISSORTESTENABLE])
        {
            sx = (NSUInteger)std::clamp<LONG>(m_scissor.left, 0, (LONG)dc->passW);
            sy = (NSUInteger)std::clamp<LONG>(m_scissor.top, 0, (LONG)dc->passH);
            sw = (NSUInteger)std::clamp<LONG>(m_scissor.right, (LONG)sx, (LONG)dc->passW) - sx;
            sh = (NSUInteger)std::clamp<LONG>(m_scissor.bottom, (LONG)sy, (LONG)dc->passH) - sy;
        }
        if (!sw || !sh)
            return D3D_OK;
        const MTLScissorRect sc = { sx, sy, sw, sh };
        if (memcmp(&sc, &b.sc, sizeof(sc)))
        {
            b.sc = sc;
            [e setScissorRect:sc];
        }
        if (dc->curMsaaIdx != ~0u && primCount == 2 && m_rs[D3DRS_ZENABLE] == D3DZB_FALSE && sw >= dc->passW &&
            sh >= dc->passH)
            dc->passFullQuad = true;
    }

    if (m_depth && dc->passDepth != MTLPixelFormatInvalid && m_rs[D3DRS_ZENABLE] != D3DZB_FALSE &&
        m_rs[D3DRS_ZWRITEENABLE] != 0)
        ++m_depth->m_depthWriteGen;

    // constants: uploaded when they changed since the last upload this frame (generation counters)
    {
        DriverUniforms du = {};
        du.halfPixel[0] = m_vp.Width ? 1.0f / (float)m_vp.Width : 0.0f; // D3D9 pixel centres (see mtl_shader.h)
        du.halfPixel[1] = m_vp.Height ? -1.0f / (float)m_vp.Height : 0.0f;
        du.alphaFunc = m_rs[D3DRS_ALPHATESTENABLE] ? (int)m_rs[D3DRS_ALPHAFUNC] : 8;
        du.alphaRef = (m_rs[D3DRS_ALPHAREF] & 0xFF) / 255.0f;
        if (!b.duSet || memcmp(&du, &b.du, sizeof(du)))
        {
            b.du = du;
            b.duSet = true;
            [e setVertexBytes:&du length:sizeof(du) atIndex:kBufDriver];
            [e setFragmentBytes:&du length:sizeof(du) atIndex:kBufDriver];
        }
    }
    auto bindConsts = [&](const ShaderInfo &si, const float (*f)[4], const int (*iv)[4], const WINBOOL_ *bv, bool vertex,
                          uint64_t gen, uint64_t ibGen, DrawCaches::ConstCache &cc, uint64_t &boundGen, int &boundCount,
                          uint64_t &boundIb) {
        if (si.maxConstF >= 0)
        {
            const int count = si.maxConstF + 1;
            if (cc.gen != gen || cc.frame != dc->frame || cc.count < count)
            {
                const int n = std::max(count, cc.gen == gen && cc.frame == dc->frame ? cc.count : 0);
                cc.a = dc->Get((size_t)n * 16);
                memcpy(cc.a.cpu, f, (size_t)n * 16);
                cc.gen = gen;
                cc.frame = dc->frame;
                cc.count = n;
                boundGen = 0;
            }
            if (boundGen != gen || boundCount < count)
            {
                if (vertex)
                    [e setVertexBuffer:cc.a.buf offset:cc.a.off atIndex:kBufConstF];
                else
                    [e setFragmentBuffer:cc.a.buf offset:cc.a.off atIndex:kBufConstF];
                boundGen = gen;
                boundCount = cc.count;
            }
        }
        if (si.usesIntOrBool && boundIb != ibGen)
        {
            int ib[32][4] = {};
            memcpy(ib, iv, sizeof(int) * 4 * 16);
            for (int k = 0; k < 16; ++k)
                ib[16 + k][0] = bv[k] ? 1 : 0;
            if (vertex)
                [e setVertexBytes:ib length:sizeof(ib) atIndex:kBufConstIB];
            else
                [e setFragmentBytes:ib length:sizeof(ib) atIndex:kBufConstIB];
            boundIb = ibGen;
        }
    };
    bindConsts(vi, m_vsF, m_vsI, m_vsB, true, m_vsFGen, m_vsIBGen, dc->vsC, b.vsConstGen, b.vsConstCount, b.vsIbGen);
    bindConsts(pi, m_psF, m_psI, m_psB, false, m_psFGen, m_psIBGen, dc->psC, b.psConstGen, b.psConstCount, b.psIbGen);

    // textures and samplers
    for (uint32_t m = pi.samplersUsed; m; m &= m - 1)
    {
        const int k = __builtin_ctz(m);
        id<MTLTexture> t = dc->cachedPsTex[k];
        if (!t)
            t = (dc->cachedDepthMask & (1u << k)) ? dc->dummyDepth
                : pi.samplerType[k] == 3          ? dc->dummyCube
                : pi.samplerType[k] == 4          ? dc->dummy3D
                                                  : dc->dummy2D;
        if (b.ftex[k] != t)
        {
            [e setFragmentTexture:t atIndex:k];
            b.ftex[k] = t;
            if (dc->curPredColorTex &&
                (t == dc->curPredColorTex ||
                 (t.pixelFormat != dc->curPredColorTex.pixelFormat && t.parentTexture == dc->curPredColorTex)))
                dc->curPassColorHazard = true;
            if (dc->curPredDepthTex && t == dc->curPredDepthTex)
                dc->curPassDepthHazard = true;
        }
        if ((m_dirtySamplers & (1u << k)) || !dc->cachedSamplers[k])
        {
            dc->cachedSamplers[k] = SamplerFor(k, dc->cachedPsCompare[k]);
            m_dirtySamplers &= ~(1u << k);
        }
        id<MTLSamplerState> sm = dc->cachedSamplers[k];
        if (b.fsmp[k] != sm)
        {
            [e setFragmentSamplerState:sm atIndex:k];
            b.fsmp[k] = sm;
        }
    }
    for (int k = 0; k < 4; ++k)
    {
        if (!(vi.samplersUsed & (1u << k)))
            continue;
        D3DFORMAT fmt;
        id<MTLTexture> t = TextureOf(m_tex[16 + k], false, &fmt);
        const int want = vi.samplerType[k];
        if (t && (((want == 3) != (t.textureType == MTLTextureTypeCube)) || ((want == 4) != (t.textureType == MTLTextureType3D)) ||
                  GetFormat(fmt).depth))
            t = nil;
        if (!t)
            t = want == 3 ? dc->dummyCube : want == 4 ? dc->dummy3D : dc->dummy2D;
        if (b.vtex[k] != t)
        {
            [e setVertexTexture:t atIndex:k];
            b.vtex[k] = t;
            if (dc->curPredColorTex &&
                (t == dc->curPredColorTex ||
                 (t.pixelFormat != dc->curPredColorTex.pixelFormat && t.parentTexture == dc->curPredColorTex)))
                dc->curPassColorHazard = true;
            if (dc->curPredDepthTex && t == dc->curPredDepthTex)
                dc->curPassDepthHazard = true;
        }
        if ((m_dirtySamplers & (1u << (16 + k))) || !dc->cachedSamplers[16 + k])
        {
            dc->cachedSamplers[16 + k] = SamplerFor(16 + k, false);
            m_dirtySamplers &= ~(1u << (16 + k));
        }
        id<MTLSamplerState> sm = dc->cachedSamplers[16 + k];
        if (b.vsmp[k] != sm)
        {
            [e setVertexSamplerState:sm atIndex:k];
            b.vsmp[k] = sm;
        }
    }

    // vertex streams
    const UINT vertCount = VertexCount(type, primCount);
    if (upVerts)
    {
        const UINT n = indexed ? upVertCount : vertCount;
        const size_t bytes = (size_t)n * upStride;
        Alloc a = dc->Get(bytes, 16);
        memcpy(a.cpu, upVerts, bytes);
        [e setVertexBuffer:a.buf offset:a.off atIndex:kBufVertex0];
        b.vb[0] = nil;
    }
    else
        for (uint32_t m = le->streamsUsed; m; m &= m - 1)
        {
            const int st = __builtin_ctz(m);
            if (m_streams[st].vb)
            {
                id<MTLBuffer> vbuf = static_cast<VertexBuffer *>(m_streams[st].vb)->m_b.m_buf;
                const NSUInteger off = m_streams[st].offset;
                if (b.vb[st] != vbuf)
                {
                    [e setVertexBuffer:vbuf offset:off atIndex:kBufVertex0 + st];
                    b.vb[st] = vbuf;
                    b.vbOff[st] = off;
                }
                else if (b.vbOff[st] != off)
                {
                    [e setVertexBufferOffset:off atIndex:kBufVertex0 + st];
                    b.vbOff[st] = off;
                }
            }
            else
            {
                Alloc a = dc->Get(64, 16); // a missing stream reads zeros
                memset(a.cpu, 0, 64);
                [e setVertexBuffer:a.buf offset:a.off atIndex:kBufVertex0 + st];
                b.vb[st] = nil;
            }
        }

    // primitive
    MTLPrimitiveType mpt;
    switch (type)
    {
    case D3DPT_POINTLIST: mpt = MTLPrimitiveTypePoint; break;
    case D3DPT_LINELIST: mpt = MTLPrimitiveTypeLine; break;
    case D3DPT_LINESTRIP: mpt = MTLPrimitiveTypeLineStrip; break;
    case D3DPT_TRIANGLESTRIP: mpt = MTLPrimitiveTypeTriangleStrip; break;
    default: mpt = MTLPrimitiveTypeTriangle; break;
    }

    if (m_activeOcc)
    {
        if (!b.visActive || b.visSeq != m_activeOccSeq)
        {
            const NSUInteger slotIdx = dc->visUsed;
            if (slotIdx < DrawCaches::kVisSlots)
            {
                dc->visUsed = slotIdx + 1;
                const NSUInteger visOff = slotIdx * sizeof(uint64_t);
                id<MTLBuffer> vbuf = dc->visBuf[dc->slot];
                m_activeOcc->spans.push_back({ vbuf, visOff, CurrentCommands(), dc->slot });
                dc->visSlotQueries[dc->slot].push_back(m_activeOcc);
                [e setVisibilityResultMode:MTLVisibilityResultModeCounting offset:visOff];
            }
            else
            {
                [e setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
            }
            b.visActive = true;
            b.visSeq = m_activeOccSeq;
        }
    }
    else if (b.visActive)
    {
        [e setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
        b.visActive = false;
        b.visSeq = 0;
    }

    if (!indexed)
    {
        if (type == D3DPT_TRIANGLEFAN)
        {
            // fans become lists
            Alloc a = dc->Get((size_t)primCount * 3 * 4, 16);
            uint32_t *ix = (uint32_t *)a.cpu;
            const UINT base = upVerts ? 0 : startVertex;
            for (UINT p = 0; p < primCount; ++p)
            {
                ix[p * 3] = base;
                ix[p * 3 + 1] = base + p + 1;
                ix[p * 3 + 2] = base + p + 2;
            }
            [e drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                          indexCount:primCount * 3
                           indexType:MTLIndexTypeUInt32
                         indexBuffer:a.buf
                   indexBufferOffset:a.off];
        }
        else
            [e drawPrimitives:mpt vertexStart:upVerts ? 0 : startVertex vertexCount:vertCount instanceCount:instances];
        ++dc->passDraws;
        return D3D_OK;
    }

    // indexed
    const bool idx32 = upIndices ? upIndexFormat == D3DFMT_INDEX32
                                 : (m_ib && static_cast<IndexBuffer *>(m_ib)->m_format == D3DFMT_INDEX32);
    const size_t isz = idx32 ? 4 : 2;
    const uint8_t *srcIdx = nullptr;
    id<MTLBuffer> ibuf = nil;
    NSUInteger ioff = 0;
    if (upIndices)
        srcIdx = (const uint8_t *)upIndices;
    else
    {
        if (!m_ib)
            return D3D_OK;
        ibuf = static_cast<IndexBuffer *>(m_ib)->m_b.m_buf;
        ioff = (NSUInteger)startIndex * isz;
        if (ioff + (size_t)vertCount * isz > ibuf.length)
            return D3D_OK;
        if ((ioff & 3) || type == D3DPT_TRIANGLEFAN)
            srcIdx = (const uint8_t *)[ibuf contents] + ioff; // misaligned / fan: copy (and rebuild)
    }
    if (type == D3DPT_TRIANGLEFAN)
    {
        Alloc a = dc->Get((size_t)primCount * 3 * 4, 16);
        uint32_t *ix = (uint32_t *)a.cpu;
        auto at = [&](UINT n) -> uint32_t { return idx32 ? ((const uint32_t *)srcIdx)[n] : ((const uint16_t *)srcIdx)[n]; };
        for (UINT p = 0; p < primCount; ++p)
        {
            ix[p * 3] = at(0);
            ix[p * 3 + 1] = at(p + 1);
            ix[p * 3 + 2] = at(p + 2);
        }
        [e drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                      indexCount:primCount * 3
                       indexType:MTLIndexTypeUInt32
                     indexBuffer:a.buf
               indexBufferOffset:a.off
                   instanceCount:instances
                      baseVertex:baseVertex
                    baseInstance:0];
        ++dc->passDraws;
        return D3D_OK;
    }
    ++dc->passDraws;

    if (srcIdx)
    {
        Alloc a = dc->Get((size_t)vertCount * isz, 16);
        memcpy(a.cpu, srcIdx, (size_t)vertCount * isz);
        ibuf = a.buf;
        ioff = a.off;
    }
    if (instances == 1 && baseVertex == 0)
        [e drawIndexedPrimitives:mpt
                      indexCount:vertCount
                       indexType:idx32 ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                     indexBuffer:ibuf
               indexBufferOffset:ioff];
    else
        [e drawIndexedPrimitives:mpt
                      indexCount:vertCount
                       indexType:idx32 ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                     indexBuffer:ibuf
               indexBufferOffset:ioff
                   instanceCount:instances
                      baseVertex:baseVertex
                    baseInstance:0];
    return D3D_OK;
}

// frame statistics (every 300 frames): frame rate, CPU time in draws, GPU time
void Device::FrameStats()
{
    DrawCaches *dc = Caches(m_dc);
    const uint64_t now = SDL_GetTicksNS();
    if (!dc->statStartNs)
    {
        dc->statStartNs = now;
        dc->drawNs = 0;
        dc->gpuNs = 0;
        return;
    }
    if (++dc->statFrames < 300)
        return;
    const double secs = (now - dc->statStartNs) / 1e9;
    const double nf = (double)dc->statFrames;
    Log("%.1f fps; per frame: %.2f ms CPU in draws, %.2f ms GPU, %.1f passes, %.1f read-backs (%.2f ms), waits: %.2f ms GPU frames, "
        "%.2f ms drawable; %.1f uploads, %.1f buffer allocations; %zu pipelines; frame %.2f ms: encode %.2f, end pass %.2f, "
        "present %.2f",
        nf / secs, dc->drawNs / 1e6 / nf, dc->gpuNs.load() / 1e6 / nf, dc->passes / nf, g_readbacks.load() / nf,
        g_waitReadbackNs.load() / 1e6 / nf, g_waitFrameNs.load() / 1e6 / nf, g_waitDrawableNs.load() / 1e6 / nf,
        g_uploads.load() / nf, g_bufferAllocs.load() / nf, dc->pipelines.size(), g_frameIntervalNs.load() / 1e6 / nf,
        g_encodeNs.load() / 1e6 / nf, g_endPassNs.load() / 1e6 / nf, g_presentNs.load() / 1e6 / nf);
    g_frameIntervalNs = g_encodeNs = g_endPassNs = g_presentNs = 0;
    g_uploads = 0;
    g_bufferAllocs = 0;
    g_readbacks = 0;
    g_waitReadbackNs = 0;
    g_waitFrameNs = 0;
    g_waitDrawableNs = 0;
    dc->passes = 0;
    dc->statFrames = 0;
    dc->statStartNs = now;
    dc->drawNs = 0;
    dc->gpuNs = 0;
}

// adds a committed command buffer's GPU time to the statistics
void Device::TrackGpu(id<MTLCommandBuffer> cb)
{
    DrawCaches *dc = Caches(m_dc);
    std::atomic<uint64_t> *acc = &dc->gpuNs;
    [cb addCompletedHandler:^(id<MTLCommandBuffer> c) {
        const double t = c.GPUEndTime - c.GPUStartTime;
        if (t > 0 && t < 1.0)
            acc->fetch_add((uint64_t)(t * 1e9));
    }];
}
void Device::LogDrawStats()
{
    if (m_dc && (m_dc->skippedNoShader || m_dc->skippedFailed))
        Log("draws skipped so far: %llu without shaders, %llu with shaders that failed; %zu pipelines",
            (unsigned long long)m_dc->skippedNoShader, (unsigned long long)m_dc->skippedFailed, m_dc->pipelines.size());
}

void DeviceSetOcclusion(IDirect3DDevice9 *dev, const std::shared_ptr<OcclusionState> &occ, uint64_t seq)
{
    if (dev)
        static_cast<Device *>(dev)->SetOcclusion(occ, seq);
}

void DeviceClearOcclusion(IDirect3DDevice9 *dev, uint64_t seq)
{
    if (dev)
        static_cast<Device *>(dev)->ClearOcclusion(seq);
}

bool DeviceHasOpenCmd(IDirect3DDevice9 *dev, id<MTLCommandBuffer> cb)
{
    return dev && cb && static_cast<Device *>(dev)->HasOpenCmd(cb);
}
} // namespace bo1mtl
