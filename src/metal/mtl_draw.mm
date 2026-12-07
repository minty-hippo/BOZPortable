// BOZportable Metal renderer: draws. Translates the Direct3D 9 state at each draw into Metal objects (pipelines,
// depth-stencil states, samplers: all cached), opens a render pass on the current targets when needed, and issues
// the draw with its constants copied into a per-frame ring buffer.
#include "mtl_device.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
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

struct DrawCaches
{
    id<MTLBuffer> ring[kRingSlots];
    int slot = 0;
    size_t used = 0;
    dispatch_semaphore_t inFlight;

    std::unordered_map<std::string, id<MTLRenderPipelineState>> pipelines;
    std::unordered_map<uint64_t, id<MTLDepthStencilState>> dss;
    std::unordered_map<uint64_t, id<MTLSamplerState>> samplers;
    id<MTLTexture> dummy2D, dummyCube, dummy3D, dummyDepth;

    // what the open pass draws into
    MTLPixelFormat passColor[4] = {};
    D3DFORMAT passD3DColor[4] = {};
    MTLPixelFormat passDepth = MTLPixelFormatInvalid;
    bool passStencil = false;
    bool passSrgb = false;
    NSUInteger passW = 0, passH = 0;

    // last state set on the open encoder
    id<MTLRenderPipelineState> curPipe = nil;
    id<MTLDepthStencilState> curDss = nil;

    uint64_t skippedNoShader = 0, skippedFailed = 0;
    FILE *errLog = nullptr;

    Alloc Get(size_t size, size_t align = 256)
    {
        size_t off = (used + align - 1) & ~(align - 1);
        if (off + size > kRingSize)
        {
            // ring full this frame: a one-off buffer (kept alive by the command buffer that uses it)
            id<MTLBuffer> b = [g_device newBufferWithLength:std::max<size_t>(size, 16) options:MTLResourceStorageModeShared];
            return { b, 0, [b contents] };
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
        dc->ring[k] = [g_device newBufferWithLength:kRingSize options:MTLResourceStorageModeShared];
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

void Device::DestroyDrawCaches()
{
    delete m_dc;
    m_dc = nullptr;
}

// called with the frame's last command buffer: frees the ring slot it used when the GPU is done, and moves to the
// next slot once that one is free
void Device::FrameEnd(id<MTLCommandBuffer> cb)
{
    DrawCaches *dc = Caches(m_dc);
    dispatch_semaphore_t sem = dc->inFlight;
    [cb addCompletedHandler:^(id<MTLCommandBuffer>) { dispatch_semaphore_signal(sem); }];
}

void Device::FrameAdvance()
{
    DrawCaches *dc = Caches(m_dc);
    if (dispatch_semaphore_wait(dc->inFlight, dispatch_time(DISPATCH_TIME_NOW, 2000000000ll)))
    {
        Log("waiting for the GPU (a frame is not finishing)");
        dispatch_semaphore_wait(dc->inFlight, DISPATCH_TIME_FOREVER);
        Log("GPU caught up");
    }
    dc->slot = (dc->slot + 1) % kRingSlots;
    dc->used = 0;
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
    const DWORD aniso = minF == D3DTEXF_ANISOTROPIC ? std::max<DWORD>(1, std::min<DWORD>(16, st[D3DSAMP_MAXANISOTROPY])) : 1;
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
bool Device::BeginPass(bool srgbWrite)
{
    DrawCaches *dc = Caches(m_dc);
    if (m_enc && dc->passSrgb == srgbWrite)
        return true;
    if (m_enc)
    {
        [m_enc endEncoding];
        m_enc = nil;
    }
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    NSUInteger w = 0, h = 0;
    for (int a = 0; a < 4; ++a)
    {
        dc->passColor[a] = MTLPixelFormatInvalid;
        dc->passD3DColor[a] = D3DFMT_UNKNOWN;
        Surface *s = m_rt[a];
        id<MTLTexture> t = s ? s->Tex() : nil;
        if (!t)
            continue;
        if (srgbWrite && SrgbFormat(t.pixelFormat) != t.pixelFormat)
            t = [t newTextureViewWithPixelFormat:SrgbFormat(t.pixelFormat)];
        rp.colorAttachments[a].texture = t;
        rp.colorAttachments[a].level = s->m_level;
        rp.colorAttachments[a].slice = s->m_slice;
        rp.colorAttachments[a].loadAction = MTLLoadActionLoad;
        rp.colorAttachments[a].storeAction = MTLStoreActionStore;
        dc->passColor[a] = t.pixelFormat;
        dc->passD3DColor[a] = s->m_format;
        const NSUInteger lw = std::max<NSUInteger>(1, t.width >> s->m_level), lh = std::max<NSUInteger>(1, t.height >> s->m_level);
        w = w ? std::min(w, lw) : lw;
        h = h ? std::min(h, lh) : lh;
    }
    dc->passDepth = MTLPixelFormatInvalid;
    dc->passStencil = false;
    if (m_depth && m_depth->Tex())
    {
        id<MTLTexture> t = m_depth->Tex();
        rp.depthAttachment.texture = t;
        rp.depthAttachment.loadAction = MTLLoadActionLoad;
        rp.depthAttachment.storeAction = MTLStoreActionStore;
        dc->passDepth = t.pixelFormat;
        if (t.pixelFormat == MTLPixelFormatDepth32Float_Stencil8)
        {
            rp.stencilAttachment.texture = t;
            rp.stencilAttachment.loadAction = MTLLoadActionLoad;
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
    rp.renderTargetWidth = w;
    rp.renderTargetHeight = h;
    dc->passW = w;
    dc->passH = h;
    dc->passSrgb = srgbWrite;
    m_enc = [CurrentCommands() renderCommandEncoderWithDescriptor:rp];
    [m_enc setFrontFacingWinding:MTLWindingClockwise];
    dc->curPipe = nil;
    dc->curDss = nil;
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
HRESULT Device::Draw(D3DPRIMITIVETYPE type, UINT startVertex, UINT primCount, bool indexed, INT baseVertex, UINT startIndex,
                     UINT upStride, const void *upVerts, UINT upVertCount, const void *upIndices, D3DFORMAT upIndexFormat)
{
    if (!primCount)
        return D3D_OK;
    @autoreleasepool
    {
        DrawCaches *dc = Caches(m_dc);
        for (auto &s : m_streams)
            if (s.vb)
                ((VertexBuffer *)s.vb)->m_b.m_usedSinceDiscard = true;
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

        // vertex layout: each shader input finds the declaration element with its semantic
        std::vector<D3DVERTEXELEMENT9> fvfElems;
        const std::vector<D3DVERTEXELEMENT9> *elems = nullptr;
        if (m_decl)
            elems = &static_cast<VertexDecl *>(m_decl)->m_elems;
        else if (m_fvf)
        {
            ElementsFromFVF(m_fvf, fvfElems);
            elems = &fvfElems;
        }
        VertexVariant vv;
        vv.inputTypes.resize(vi.inputs.size(), -1);
        MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];
        std::string layoutKey;
        uint32_t streamsUsed = 0;
        const bool instanced = (m_streams[0].freq & D3DSTREAMSOURCE_INDEXEDDATA) != 0;
        const UINT instances = instanced ? std::max<UINT>(1, m_streams[0].freq & 0x3FFFFF) : 1;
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
            vv.inputTypes[k] = e->Type;
            vd.attributes[in.reg].format = f;
            vd.attributes[in.reg].offset = e->Offset;
            vd.attributes[in.reg].bufferIndex = kBufVertex0 + e->Stream;
            streamsUsed |= 1u << e->Stream;
            char buf[64];
            snprintf(buf, sizeof(buf), "%d:%d/%d/%d,", in.reg, (int)e->Type, (int)e->Offset, (int)e->Stream);
            layoutKey += buf;
        }
        for (int st = 0; st < 16; ++st)
        {
            if (!(streamsUsed & (1u << st)))
                continue;
            const UINT stride = upVerts ? upStride : m_streams[st].stride;
            MTLVertexBufferLayoutDescriptor *ld = vd.layouts[kBufVertex0 + st];
            const bool perInstance = instanced && (m_streams[st].freq & D3DSTREAMSOURCE_INSTANCEDATA);
            if (stride == 0)
            {
                ld.stride = 0;
                ld.stepFunction = MTLVertexStepFunctionConstant;
                ld.stepRate = 0;
            }
            else
            {
                ld.stride = stride;
                ld.stepFunction = perInstance ? MTLVertexStepFunctionPerInstance : MTLVertexStepFunctionPerVertex;
                ld.stepRate = 1;
            }
            char buf[48];
            snprintf(buf, sizeof(buf), "s%d:%u%s,", st, stride, perInstance ? "i" : "");
            layoutKey += buf;
        }
        std::string vsKey;
        for (int t : vv.inputTypes)
            vsKey += std::to_string(t) + ",";
        id<MTLFunction> vf = CompileVariant(dc, vs, vsKey, false, &vv, nullptr);

        // pixel variant: varyings the vertex shader provides; depth textures bound to its samplers
        PixelVariant pv;
        pv.provided = vi.varyings;
        const bool srgbWrite = m_rs[D3DRS_SRGBWRITEENABLE] != 0;
        id<MTLTexture> psTex[16] = {};
        bool psCompare[16] = {};
        for (int k = 0; k < 16; ++k)
        {
            if (!(pi.samplersUsed & (1u << k)))
                continue;
            D3DFORMAT fmt;
            id<MTLTexture> t = TextureOf(m_tex[k], m_ss[k][D3DSAMP_SRGBTEXTURE] != 0, &fmt);
            const int want = pi.samplerType[k];
            const MTLTextureType tt = t ? t.textureType : MTLTextureType2D;
            const bool typeOk = t && ((want == 3) == (tt == MTLTextureTypeCube)) && ((want == 4) == (tt == MTLTextureType3D));
            if (!typeOk)
                t = nil;
            if (t && GetFormat(fmt).depth && want == 2)
            {
                pv.depthSamplers |= 1u << k;
                if (IsShadowFormat(fmt))
                {
                    pv.compareSamplers |= 1u << k;
                    psCompare[k] = true;
                }
            }
            psTex[k] = t;
        }
        std::string psKey;
        for (const Semantic &s : pv.provided)
            psKey += std::to_string(s.usage) + "_" + std::to_string(s.index) + ",";
        psKey += "|" + std::to_string(pv.depthSamplers) + "|" + std::to_string(pv.compareSamplers);
        id<MTLFunction> pf = CompileVariant(dc, ps, psKey, true, nullptr, &pv);
        if (!vf || !pf)
        {
            ++dc->skippedFailed;
            return D3D_OK;
        }

        // the pass, then the pipeline for its formats
        if (!BeginPass(srgbWrite))
            return D3D_OK;
        const bool blend = m_rs[D3DRS_ALPHABLENDENABLE] != 0;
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
        char pk[320];
        snprintf(pk, sizeof(pk), "%p|%p|%d,%d,%d,%d|%d|%d|%u,%u,%u,%u,%u,%u|%u%u%u%u", (__bridge void *)vf, (__bridge void *)pf,
                 (int)dc->passColor[0], (int)dc->passColor[1], (int)dc->passColor[2], (int)dc->passColor[3], (int)dc->passDepth,
                 (int)blend, (unsigned)srcB, (unsigned)dstB, (unsigned)srcA, (unsigned)dstA, (unsigned)opC, (unsigned)opA,
                 (unsigned)wm[0], (unsigned)wm[1], (unsigned)wm[2], (unsigned)wm[3]);
        const std::string pipeKey = std::string(pk) + "|" + layoutKey;
        id<MTLRenderPipelineState> pipe;
        auto pit = dc->pipelines.find(pipeKey);
        if (pit != dc->pipelines.end())
            pipe = pit->second;
        else
        {
            MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
            pd.vertexFunction = vf;
            pd.fragmentFunction = pf;
            pd.vertexDescriptor = vd;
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
            pd.inputPrimitiveTopology = type == D3DPT_POINTLIST ? MTLPrimitiveTopologyClassPoint
                                        : (type == D3DPT_LINELIST || type == D3DPT_LINESTRIP) ? MTLPrimitiveTopologyClassLine
                                                                                                : MTLPrimitiveTopologyClassTriangle;
            NSError *err = nil;
            pipe = [g_device newRenderPipelineStateWithDescriptor:pd error:&err];
            if (!pipe)
            {
                Log("pipeline (vs %016llx, ps %016llx) failed: %s", (unsigned long long)vs.m_hash,
                    (unsigned long long)ps.m_hash, err ? [[err localizedDescription] UTF8String] : "?");
                if (!dc->errLog)
                    dc->errLog = fopen("metal_shader_errors.txt", "w");
                if (dc->errLog)
                {
                    fprintf(dc->errLog, "==== pipeline vs %016llx ps %016llx: %s\n", (unsigned long long)vs.m_hash,
                            (unsigned long long)ps.m_hash, err ? [[err localizedDescription] UTF8String] : "?");
                    fflush(dc->errLog);
                }
            }
            dc->pipelines[pipeKey] = pipe;
        }
        if (!pipe)
        {
            ++dc->skippedFailed;
            return D3D_OK;
        }

        id<MTLRenderCommandEncoder> e = m_enc;
        if (dc->curPipe != pipe)
        {
            [e setRenderPipelineState:pipe];
            dc->curPipe = pipe;
        }
        id<MTLDepthStencilState> dss = DepthStencilState();
        if (dc->curDss != dss)
        {
            [e setDepthStencilState:dss];
            dc->curDss = dss;
        }
        [e setStencilReferenceValue:m_rs[D3DRS_STENCILREF] & 0xFF];
        {
            const D3DCOLOR bf = m_rs[D3DRS_BLENDFACTOR];
            [e setBlendColorRed:((bf >> 16) & 0xFF) / 255.0f
                          green:((bf >> 8) & 0xFF) / 255.0f
                           blue:(bf & 0xFF) / 255.0f
                          alpha:((bf >> 24) & 0xFF) / 255.0f];
        }
        const DWORD cull = m_rs[D3DRS_CULLMODE];
        [e setCullMode:cull == D3DCULL_CW ? MTLCullModeFront : cull == D3DCULL_CCW ? MTLCullModeBack : MTLCullModeNone];
        [e setTriangleFillMode:m_rs[D3DRS_FILLMODE] == D3DFILL_WIREFRAME ? MTLTriangleFillModeLines : MTLTriangleFillModeFill];
        {
            float bias, slope;
            memcpy(&bias, &m_rs[D3DRS_DEPTHBIAS], 4);
            memcpy(&slope, &m_rs[D3DRS_SLOPESCALEDEPTHBIAS], 4);
            [e setDepthBias:bias * 16777216.0f slopeScale:slope clamp:0.0f];
        }
        // viewport and scissor (Metal wants both inside the pass)
        {
            const double vx = std::min<double>(m_vp.X, dc->passW), vy = std::min<double>(m_vp.Y, dc->passH);
            const double vw = std::min<double>(m_vp.Width, dc->passW - vx), vh = std::min<double>(m_vp.Height, dc->passH - vy);
            [e setViewport:(MTLViewport){ vx, vy, std::max(1.0, vw), std::max(1.0, vh), m_vp.MinZ, m_vp.MaxZ }];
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
            [e setScissorRect:(MTLScissorRect){ sx, sy, sw, sh }];
        }

        // constants
        DriverUniforms du = {};
        // D3D9 puts pixel centres on integer coordinates, Metal on half-integers: geometry moves half a pixel right
        // and down so each pixel samples what it did under D3D9 (else every downsample of the bloom chain drifts)
        du.halfPixel[0] = m_vp.Width ? 1.0f / (float)m_vp.Width : 0.0f;
        du.halfPixel[1] = m_vp.Height ? -1.0f / (float)m_vp.Height : 0.0f;
        du.alphaFunc = m_rs[D3DRS_ALPHATESTENABLE] ? (int)m_rs[D3DRS_ALPHAFUNC] : 8;
        du.alphaRef = (m_rs[D3DRS_ALPHAREF] & 0xFF) / 255.0f;
        [e setVertexBytes:&du length:sizeof(du) atIndex:kBufDriver];
        [e setFragmentBytes:&du length:sizeof(du) atIndex:kBufDriver];
        auto bindConsts = [&](const ShaderInfo &si, const float (*f)[4], const int (*iv)[4], const WINBOOL_ *bv, bool vertex) {
            if (si.maxConstF >= 0)
            {
                const size_t bytes = (size_t)(si.maxConstF + 1) * 16;
                Alloc a = dc->Get(bytes);
                memcpy(a.cpu, f, bytes);
                if (vertex)
                    [e setVertexBuffer:a.buf offset:a.off atIndex:kBufConstF];
                else
                    [e setFragmentBuffer:a.buf offset:a.off atIndex:kBufConstF];
            }
            if (si.usesIntOrBool)
            {
                int ib[32][4] = {};
                memcpy(ib, iv, sizeof(int) * 4 * 16);
                for (int k = 0; k < 16; ++k)
                    ib[16 + k][0] = bv[k] ? 1 : 0;
                if (vertex)
                    [e setVertexBytes:ib length:sizeof(ib) atIndex:kBufConstIB];
                else
                    [e setFragmentBytes:ib length:sizeof(ib) atIndex:kBufConstIB];
            }
        };
        bindConsts(vi, m_vsF, m_vsI, m_vsB, true);
        bindConsts(pi, m_psF, m_psI, m_psB, false);

        // textures and samplers
        for (int k = 0; k < 16; ++k)
        {
            if (!(pi.samplersUsed & (1u << k)))
                continue;
            id<MTLTexture> t = psTex[k];
            if (!t)
                t = (pv.depthSamplers & (1u << k)) ? dc->dummyDepth
                    : pi.samplerType[k] == 3       ? dc->dummyCube
                    : pi.samplerType[k] == 4       ? dc->dummy3D
                                                   : dc->dummy2D;
            [e setFragmentTexture:t atIndex:k];
            [e setFragmentSamplerState:SamplerFor(k, psCompare[k]) atIndex:k];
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
            [e setVertexTexture:t atIndex:k];
            [e setVertexSamplerState:SamplerFor(16 + k, false) atIndex:k];
        }

        // vertex streams
        UINT vertCount = VertexCount(type, primCount);
        if (upVerts)
        {
            const UINT n = indexed ? upVertCount : vertCount;
            const size_t bytes = (size_t)n * upStride;
            Alloc a = dc->Get(bytes, 16);
            memcpy(a.cpu, upVerts, bytes);
            [e setVertexBuffer:a.buf offset:a.off atIndex:kBufVertex0];
        }
        else
            for (int st = 0; st < 16; ++st)
                if ((streamsUsed & (1u << st)) && m_streams[st].vb)
                    [e setVertexBuffer:static_cast<VertexBuffer *>(m_streams[st].vb)->m_b.m_buf
                                offset:m_streams[st].offset
                               atIndex:kBufVertex0 + st];
                else if (streamsUsed & (1u << st))
                {
                    Alloc a = dc->Get(64, 16); // a missing stream reads zeros
                    memset(a.cpu, 0, 64);
                    [e setVertexBuffer:a.buf offset:a.off atIndex:kBufVertex0 + st];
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

        if (!indexed)
        {
            if (type == D3DPT_TRIANGLEFAN)
            {
                // fans become lists
                Alloc a = dc->Get((size_t)primCount * 3 * 4, 16);
                uint32_t *ix = (uint32_t *)a.cpu;
                for (UINT p = 0; p < primCount; ++p)
                {
                    ix[p * 3] = startVertex;
                    ix[p * 3 + 1] = startVertex + p + 1;
                    ix[p * 3 + 2] = startVertex + p + 2;
                }
                [e drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                              indexCount:primCount * 3
                               indexType:MTLIndexTypeUInt32
                             indexBuffer:a.buf
                       indexBufferOffset:a.off];
            }
            else
                [e drawPrimitives:mpt vertexStart:upVerts ? 0 : startVertex vertexCount:vertCount instanceCount:instances];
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
            return D3D_OK;
        }
        if (srcIdx)
        {
            Alloc a = dc->Get((size_t)vertCount * isz, 16);
            memcpy(a.cpu, srcIdx, (size_t)vertCount * isz);
            ibuf = a.buf;
            ioff = a.off;
        }
        [e drawIndexedPrimitives:mpt
                      indexCount:vertCount
                       indexType:idx32 ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                     indexBuffer:ibuf
               indexBufferOffset:ioff
                   instanceCount:instances
                      baseVertex:baseVertex
                    baseInstance:0];
    }
    return D3D_OK;
}

void Device::LogDrawStats()
{
    if (m_dc && (m_dc->skippedNoShader || m_dc->skippedFailed))
        Log("draws skipped so far: %llu without shaders, %llu with shaders that failed; %zu pipelines",
            (unsigned long long)m_dc->skippedNoShader, (unsigned long long)m_dc->skippedFailed, m_dc->pipelines.size());
}
} // namespace bo1mtl
