// BOZportable Metal renderer: the Direct3D 9 resource objects (surfaces, textures, buffers, shaders, declarations,
// queries, state blocks, swap chain). Textures and surfaces own an MTLTexture; buffers are shared-storage MTLBuffers
// (Lock returns their memory).
#include "mtl_objects.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace bo1mtl
{
// ---------------------------------------------------------------------------------------------------------------------
// textures on the GPU
uint32_t SampleCount(D3DMULTISAMPLE_TYPE ms)
{
    if (ms <= D3DMULTISAMPLE_NONMASKABLE)
        return 1;
    for (uint32_t n = std::min<uint32_t>((uint32_t)ms, 8); n > 1; n >>= 1)
        if ([g_device supportsTextureSampleCount:n])
            return n;
    return 1;
}

id<MTLTexture> NewTexture(MTLTextureType type, D3DFORMAT format, uint32_t w, uint32_t h, uint32_t d, uint32_t levels,
                          bool renderTarget, bool depth, uint32_t samples)
{
    const FormatInfo &fi = GetFormat(format);
    if (fi.mtl == MTLPixelFormatInvalid)
        return nil;
    MTLTextureDescriptor *td = [MTLTextureDescriptor new];
    if (samples > 1)
    {
        // a multisampled render target / depth buffer (D3D9 surfaces with a MultiSampleType)
        td.textureType = MTLTextureType2DMultisample;
        td.sampleCount = samples;
        td.pixelFormat = fi.mtl;
        td.width = std::max(1u, w);
        td.height = std::max(1u, h);
        td.usage = MTLTextureUsageRenderTarget | MTLTextureUsagePixelFormatView | (depth ? 0 : MTLTextureUsageShaderRead);
        td.storageMode = MTLStorageModePrivate;
        return [g_device newTextureWithDescriptor:td];
    }
    td.textureType = type;
    td.pixelFormat = fi.mtl;
    td.width = std::max(1u, w);
    td.height = std::max(1u, h);
    td.depth = type == MTLTextureType3D ? std::max(1u, d) : 1;
    td.arrayLength = 1;
    td.mipmapLevelCount = std::max(1u, levels);
    const bool writableColor =
        renderTarget && !depth &&
        (fi.mtl == MTLPixelFormatBGRA8Unorm || fi.mtl == MTLPixelFormatRGBA8Unorm ||
         fi.mtl == MTLPixelFormatRGBA16Float || fi.mtl == MTLPixelFormatRGBA16Unorm);
    td.usage = MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView |
               (renderTarget || depth ? MTLTextureUsageRenderTarget : 0) |
               (writableColor ? MTLTextureUsageShaderWrite : 0);
    td.storageMode = MTLStorageModePrivate;
    // L8 / A8L8 sample as luminance in D3D9: replicate into rgb (sampled textures only: render targets can't swizzle)
    if (renderTarget || depth)
        ;
    else if (format == D3DFMT_L8 || format == D3DFMT_L16)
        td.swizzle = MTLTextureSwizzleChannelsMake(MTLTextureSwizzleRed, MTLTextureSwizzleRed, MTLTextureSwizzleRed,
                                                   MTLTextureSwizzleOne);
    else if (format == D3DFMT_A8L8)
        td.swizzle = MTLTextureSwizzleChannelsMake(MTLTextureSwizzleRed, MTLTextureSwizzleRed, MTLTextureSwizzleRed,
                                                   MTLTextureSwizzleGreen);
    else if (format == D3DFMT_X8R8G8B8 || format == D3DFMT_X8B8G8R8)
        td.swizzle = MTLTextureSwizzleChannelsMake(MTLTextureSwizzleRed, MTLTextureSwizzleGreen, MTLTextureSwizzleBlue,
                                                   MTLTextureSwizzleOne);
    id<MTLTexture> t = [g_device newTextureWithDescriptor:td];
    if (!t)
        Log("could not create a %ux%u texture (format %u)", w, h, (unsigned)format);
    return t;
}

MTLPixelFormat SrgbFormat(MTLPixelFormat f)
{
    switch (f)
    {
    case MTLPixelFormatBGRA8Unorm: return MTLPixelFormatBGRA8Unorm_sRGB;
    case MTLPixelFormatRGBA8Unorm: return MTLPixelFormatRGBA8Unorm_sRGB;
    case MTLPixelFormatBC1_RGBA: return MTLPixelFormatBC1_RGBA_sRGB;
    case MTLPixelFormatBC2_RGBA: return MTLPixelFormatBC2_RGBA_sRGB;
    case MTLPixelFormatBC3_RGBA: return MTLPixelFormatBC3_RGBA_sRGB;
    default: return f;
    }
}

// copies CPU pixels into a texture level / slice (a staging buffer and a blit: the texture is private)
void UploadLevel(IDirect3DDevice9 *dev, id<MTLTexture> tex, D3DFORMAT format, uint32_t level, uint32_t slice, uint32_t w,
                 uint32_t h, uint32_t d, const void *data, uint32_t rowPitch, uint32_t slicePitch, const RECT *dirty)
{
    if (!tex || !data)
        return;
    const FormatInfo &fi = GetFormat(format);
    if (fi.depth)
        return;
    uint32_t x0 = 0, y0 = 0, x1 = w, y1 = h;
    if (dirty)
    {
        x0 = (uint32_t)std::max<LONG>(0, dirty->left) / fi.blockDim * fi.blockDim;
        y0 = (uint32_t)std::max<LONG>(0, dirty->top) / fi.blockDim * fi.blockDim;
        x1 = std::min<uint32_t>(w, (uint32_t)dirty->right);
        y1 = std::min<uint32_t>(h, (uint32_t)dirty->bottom);
        if (x1 <= x0 || y1 <= y0)
            return;
    }
    const uint32_t rows = RowCount(format, y1 - y0);
    const uint32_t srcOffset = (y0 / fi.blockDim) * rowPitch + (x0 / fi.blockDim) * fi.bytesPerBlock;
    const uint32_t copyPitch = RowPitch(format, x1 - x0);
    const size_t size = (size_t)copyPitch * rows * std::max(1u, d);
    id<MTLBuffer> staging = [g_device newBufferWithLength:size options:MTLResourceStorageModeShared];
    ++g_uploads;
    uint8_t *dst = (uint8_t *)[staging contents];
    for (uint32_t z = 0; z < std::max(1u, d); ++z)
        for (uint32_t r = 0; r < rows; ++r)
            memcpy(dst + (size_t)z * copyPitch * rows + (size_t)r * copyPitch,
                   (const uint8_t *)data + (size_t)z * slicePitch + srcOffset + (size_t)r * rowPitch, copyPitch);
    bool oneShot = true;
    id<MTLCommandBuffer> cb = DeviceBeginWork(dev, &oneShot);
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    // block-compressed: copy whole blocks, except at the right / bottom edge of the level (Metal's rule)
    uint32_t cw = x1 - x0, ch = y1 - y0;
    if (fi.blockDim > 1)
    {
        const uint32_t lw = (uint32_t)std::max<NSUInteger>(1, tex.width >> level);
        const uint32_t lh = (uint32_t)std::max<NSUInteger>(1, tex.height >> level);
        cw = std::min((cw + 3) & ~3u, lw - std::min(lw, x0));
        ch = std::min((ch + 3) & ~3u, lh - std::min(lh, y0));
    }
    [blit copyFromBuffer:staging
               sourceOffset:0
          sourceBytesPerRow:copyPitch
        sourceBytesPerImage:(NSUInteger)copyPitch * rows
                 sourceSize:MTLSizeMake(cw, ch, std::max(1u, d))
                  toTexture:tex
           destinationSlice:slice
           destinationLevel:level
          destinationOrigin:MTLOriginMake(x0, y0, 0)];
    [blit endEncoding];
    DeviceEndWork(dev, cb, oneShot, size);
}

// ---------------------------------------------------------------------------------------------------------------------
// surface
Surface::Surface(IDirect3DDevice9 *dev, IUnknown *container, D3DFORMAT fmt, D3DPOOL pool, DWORD usage, UINT w, UINT h,
                 D3DMULTISAMPLE_TYPE ms, bool lockable)
    : m_dev(dev), m_container(container), m_format(fmt), m_pool(pool), m_usage(usage), m_w(w), m_h(h), m_ms(ms),
      m_lockable(lockable)
{
}

ULONG STDMETHODCALLTYPE Surface::AddRef()
{
    if (m_container)
        return m_container->AddRef();
    return Unknown::AddRef();
}

ULONG STDMETHODCALLTYPE Surface::Release()
{
    if (m_container)
        return m_container->Release();
    return Unknown::Release();
}

HRESULT STDMETHODCALLTYPE Surface::GetDevice(IDirect3DDevice9 **pp)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = m_dev;
    m_dev->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Surface::GetContainer(REFIID riid, void **pp)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    if (m_container)
        return m_container->QueryInterface(riid, pp);
    return m_dev->QueryInterface(riid, pp);
}

HRESULT STDMETHODCALLTYPE Surface::GetDesc(D3DSURFACE_DESC *d)
{
    if (!d)
        return D3DERR_INVALIDCALL;
    d->Format = m_format;
    d->Type = D3DRTYPE_SURFACE;
    d->Usage = m_usage;
    d->Pool = m_pool;
    d->MultiSampleType = m_ms;
    d->MultiSampleQuality = 0;
    d->Width = m_w;
    d->Height = m_h;
    return D3D_OK;
}

uint32_t Surface::Pitch() const
{
    return RowPitch(m_format, m_w);
}

uint8_t *Surface::Cpu()
{
    if (m_cpu.empty())
        m_cpu.resize((size_t)Pitch() * RowCount(m_format, m_h));
    return m_cpu.data();
}

HRESULT STDMETHODCALLTYPE Surface::LockRect(D3DLOCKED_RECT *lr, const RECT *rect, DWORD flags)
{
    if (!lr)
        return D3DERR_INVALIDCALL;
    // reading a GPU surface back (render target / back buffer): copy it down first
    if (!(flags & D3DLOCK_DISCARD) && m_pool != D3DPOOL_MANAGED && m_pool != D3DPOOL_SYSTEMMEM && Tex())
        ReadBack();
    const FormatInfo &fi = GetFormat(m_format);
    uint8_t *base = Cpu();
    size_t off = 0;
    if (rect)
        off = (size_t)(rect->top / (LONG)fi.blockDim) * Pitch() + (size_t)(rect->left / (LONG)fi.blockDim) * fi.bytesPerBlock;
    lr->Pitch = (INT)Pitch();
    lr->pBits = base + off;
    m_locked = true;
    m_hasDirty = rect != nullptr;
    if (rect)
        m_dirty = *rect;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Surface::UnlockRect()
{
    if (!m_locked)
        return D3DERR_INVALIDCALL;
    m_locked = false;
    if (id<MTLTexture> t = Tex())
    {
        MarkWritten();
        UploadLevel(m_dev, t, m_format, m_level, m_slice, m_w, m_h, 1, m_cpu.data(), Pitch(), 0,
                    m_hasDirty ? &m_dirty : nullptr);
    }
    return D3D_OK;
}

id<MTLTexture> Surface::Tex()
{
    if (m_tex)
        return m_tex;
    if (m_parentTex)
        return m_parentTex->Tex();
    if (m_parentCube)
        return m_parentCube->Tex();
    return nil;
}

void Surface::EnsureOwnTexture(bool renderTarget, bool depth)
{
    if (!m_tex && !m_parentTex && m_pool != D3DPOOL_SYSTEMMEM)
        m_tex = NewTexture(MTLTextureType2D, m_format, m_w, m_h, 1, 1, renderTarget, depth, SampleCount(m_ms));
}

static std::mutex g_texGenMx;

static std::unordered_map<const void *, uint64_t> &TexGenMap()
{
    static std::unordered_map<const void *, uint64_t> m;
    return m;
}

uint64_t Surface::TexWriteGen(id<MTLTexture> t)
{
    if (!t)
        return 0;
    std::lock_guard<std::mutex> lk(g_texGenMx);
    auto &m = TexGenMap();
    auto it = m.find((__bridge void *)t);
    return it == m.end() ? 0 : it->second;
}

void Surface::BumpTexWriteGen(id<MTLTexture> t)
{
    if (!t)
        return;
    std::lock_guard<std::mutex> lk(g_texGenMx);
    ++TexGenMap()[(__bridge void *)t];
}

void Surface::MarkWritten()
{
    ++m_writeGen;
    if (id<MTLTexture> t = Tex())
        BumpTexWriteGen(t);
}

// a multisampled surface resolved into a single-sample texture of the same size (others: the texture itself)
id<MTLTexture> Surface::EnsureTileResolve(bool srgb)
{
    id<MTLTexture> t = Tex();
    if (!t || t.sampleCount <= 1 || m_pool != D3DPOOL_DEFAULT || GetFormat(m_format).depth)
        return nil;
    if (!m_tileResolve)
        m_tileResolve = NewTexture(MTLTextureType2D, m_format, m_w, m_h, 1, 1, true, false);
    if (!m_tileResolve)
        return nil;
    if (srgb && SrgbFormat(m_tileResolve.pixelFormat) != m_tileResolve.pixelFormat)
    {
        if (!m_tileResolveSrgb)
            m_tileResolveSrgb = [m_tileResolve newTextureViewWithPixelFormat:SrgbFormat(m_tileResolve.pixelFormat)];
        return m_tileResolveSrgb ? m_tileResolveSrgb : m_tileResolve;
    }
    return m_tileResolve;
}

id<MTLTexture> Surface::Resolved()
{
    id<MTLTexture> t = Tex();
    if (!t || t.sampleCount <= 1)
        return t;
    if (GetFormat(m_format).depth)
        return nil;
    if (m_tileResolve && m_tileResolveGen == m_writeGen)
        return m_tileResolve;
    if (!m_resolved)
        m_resolved = NewTexture(MTLTextureType2D, m_format, m_w, m_h, 1, 1, true, false);
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = t;
    rp.colorAttachments[0].loadAction = MTLLoadActionLoad;
    rp.colorAttachments[0].storeAction = MTLStoreActionStoreAndMultisampleResolve;
    rp.colorAttachments[0].resolveTexture = m_resolved;
    bool oneShot = true;
    id<MTLCommandBuffer> cb = DeviceBeginWork(m_dev, &oneShot);
    [[cb renderCommandEncoderWithDescriptor:rp] endEncoding];
    DeviceEndWork(m_dev, cb, oneShot, 0);
    return m_resolved;
}

void Surface::ReadBack()
{
    id<MTLTexture> t = Resolved();
    if (!t || GetFormat(m_format).depth)
        return;
    DeviceFlushWork(m_dev, false);
    const uint32_t pitch = Pitch(), rows = RowCount(m_format, m_h);
    id<MTLBuffer> buf = [g_device newBufferWithLength:(NSUInteger)pitch * rows options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = [g_queue commandBuffer];
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    [blit copyFromTexture:t
                     sourceSlice:m_slice
                     sourceLevel:m_level
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(std::min<NSUInteger>(m_w, t.width >> m_level),
                                             std::min<NSUInteger>(m_h, t.height >> m_level), 1)
                        toBuffer:buf
               destinationOffset:0
          destinationBytesPerRow:pitch
        destinationBytesPerImage:(NSUInteger)pitch * rows];
    [blit endEncoding];
    [cb commit];
    const uint64_t w0 = SDL_GetTicksNS();
    [cb waitUntilCompleted];
    g_waitReadbackNs += SDL_GetTicksNS() - w0;
    ++g_readbacks;
    memcpy(Cpu(), [buf contents], (size_t)pitch * rows);
}

// ---------------------------------------------------------------------------------------------------------------------
// 2D texture
Texture::Texture(IDirect3DDevice9 *dev, UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool)
    : m_dev(dev), m_w(w), m_h(h), m_usage(usage), m_format(fmt), m_pool(pool)
{
    if (levels == 0)
    {
        levels = 1;
        for (UINT s = std::max(w, h); s > 1; s >>= 1)
            ++levels;
    }
    m_levels = levels;
    const bool rt = (usage & D3DUSAGE_RENDERTARGET) != 0;
    const bool ds = (usage & D3DUSAGE_DEPTHSTENCIL) != 0;
    if (pool != D3DPOOL_SYSTEMMEM && pool != D3DPOOL_SCRATCH)
        m_tex = NewTexture(MTLTextureType2D, fmt, w, h, 1, levels, rt, ds);
    for (UINT l = 0; l < levels; ++l)
    {
        Surface *s = new Surface(dev, this, fmt, pool, usage, std::max(1u, w >> l), std::max(1u, h >> l),
                                 D3DMULTISAMPLE_NONE, true);
        s->m_parentTex = this;
        s->m_level = l;
        m_surfaces.push_back(s);
    }
}

Texture::~Texture()
{
    for (Surface *s : m_surfaces)
    {
        s->m_container = nullptr;
        delete s;
    }
}

HRESULT STDMETHODCALLTYPE Texture::GetLevelDesc(UINT level, D3DSURFACE_DESC *d)
{
    if (level >= m_levels)
        return D3DERR_INVALIDCALL;
    return m_surfaces[level]->GetDesc(d);
}

HRESULT STDMETHODCALLTYPE Texture::GetSurfaceLevel(UINT level, IDirect3DSurface9 **pp)
{
    if (!pp || level >= m_levels)
        return D3DERR_INVALIDCALL;
    *pp = m_surfaces[level];
    AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Texture::LockRect(UINT level, D3DLOCKED_RECT *lr, const RECT *rect, DWORD flags)
{
    if (level >= m_levels)
        return D3DERR_INVALIDCALL;
    return m_surfaces[level]->LockRect(lr, rect, flags);
}

HRESULT STDMETHODCALLTYPE Texture::UnlockRect(UINT level)
{
    if (level >= m_levels)
        return D3DERR_INVALIDCALL;
    return m_surfaces[level]->UnlockRect();
}

// ---------------------------------------------------------------------------------------------------------------------
// cube texture
CubeTexture::CubeTexture(IDirect3DDevice9 *dev, UINT edge, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool)
    : m_dev(dev), m_edge(edge), m_usage(usage), m_format(fmt), m_pool(pool)
{
    if (levels == 0)
    {
        levels = 1;
        for (UINT s = edge; s > 1; s >>= 1)
            ++levels;
    }
    m_levels = levels;
    if (pool != D3DPOOL_SYSTEMMEM && pool != D3DPOOL_SCRATCH)
        m_tex = NewTexture(MTLTextureTypeCube, fmt, edge, edge, 1, levels, (usage & D3DUSAGE_RENDERTARGET) != 0, false);
    for (UINT f = 0; f < 6; ++f)
        for (UINT l = 0; l < levels; ++l)
        {
            Surface *s = new Surface(dev, this, fmt, pool, usage, std::max(1u, edge >> l), std::max(1u, edge >> l),
                                     D3DMULTISAMPLE_NONE, true);
            s->m_parentCube = this;
            s->m_level = l;
            s->m_slice = f;
            m_surfaces.push_back(s);
        }
}

CubeTexture::~CubeTexture()
{
    for (Surface *s : m_surfaces)
    {
        s->m_container = nullptr;
        delete s;
    }
}

Surface *CubeTexture::Face(D3DCUBEMAP_FACES face, UINT level)
{
    if ((UINT)face >= 6 || level >= m_levels)
        return nullptr;
    return m_surfaces[(size_t)face * m_levels + level];
}

HRESULT STDMETHODCALLTYPE CubeTexture::GetLevelDesc(UINT level, D3DSURFACE_DESC *d)
{
    Surface *s = Face(D3DCUBEMAP_FACE_POSITIVE_X, level);
    return s ? s->GetDesc(d) : D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE CubeTexture::GetCubeMapSurface(D3DCUBEMAP_FACES face, UINT level, IDirect3DSurface9 **pp)
{
    Surface *s = Face(face, level);
    if (!s || !pp)
        return D3DERR_INVALIDCALL;
    *pp = s;
    AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE CubeTexture::LockRect(D3DCUBEMAP_FACES face, UINT level, D3DLOCKED_RECT *lr, const RECT *rect,
                                                DWORD flags)
{
    Surface *s = Face(face, level);
    return s ? s->LockRect(lr, rect, flags) : D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE CubeTexture::UnlockRect(D3DCUBEMAP_FACES face, UINT level)
{
    Surface *s = Face(face, level);
    return s ? s->UnlockRect() : D3DERR_INVALIDCALL;
}

id<MTLTexture> Surface::CubeTex()
{
    return m_parentCube ? m_parentCube->Tex() : nil;
}

// ---------------------------------------------------------------------------------------------------------------------
// volume texture
Volume::Volume(IDirect3DDevice9 *dev, VolumeTexture *parent, D3DFORMAT fmt, D3DPOOL pool, DWORD usage, UINT w, UINT h,
               UINT d, UINT level)
    : m_dev(dev), m_parent(parent), m_format(fmt), m_pool(pool), m_usage(usage), m_w(w), m_h(h), m_d(d), m_level(level)
{
}

ULONG STDMETHODCALLTYPE Volume::AddRef()
{
    return m_parent->AddRef();
}

ULONG STDMETHODCALLTYPE Volume::Release()
{
    return m_parent->Release();
}

HRESULT STDMETHODCALLTYPE Volume::GetDevice(IDirect3DDevice9 **pp)
{
    *pp = m_dev;
    m_dev->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Volume::GetContainer(REFIID riid, void **pp)
{
    return m_parent->QueryInterface(riid, pp);
}

HRESULT STDMETHODCALLTYPE Volume::GetDesc(D3DVOLUME_DESC *d)
{
    if (!d)
        return D3DERR_INVALIDCALL;
    d->Format = m_format;
    d->Type = D3DRTYPE_VOLUME;
    d->Usage = m_usage;
    d->Pool = m_pool;
    d->Width = m_w;
    d->Height = m_h;
    d->Depth = m_d;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Volume::LockBox(D3DLOCKED_BOX *lb, const D3DBOX *box, DWORD)
{
    if (!lb)
        return D3DERR_INVALIDCALL;
    const uint32_t row = RowPitch(m_format, m_w), slice = row * RowCount(m_format, m_h);
    if (m_cpu.empty())
        m_cpu.resize((size_t)slice * m_d);
    const FormatInfo &fi = GetFormat(m_format);
    size_t off = 0;
    if (box)
        off = (size_t)box->Front * slice + (size_t)(box->Top / fi.blockDim) * row + (size_t)(box->Left / fi.blockDim) * fi.bytesPerBlock;
    lb->RowPitch = (INT)row;
    lb->SlicePitch = (INT)slice;
    lb->pBits = m_cpu.data() + off;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Volume::UnlockBox()
{
    const uint32_t row = RowPitch(m_format, m_w), slice = row * RowCount(m_format, m_h);
    if (id<MTLTexture> t = m_parent->Tex())
        UploadLevel(m_dev, t, m_format, m_level, 0, m_w, m_h, m_d, m_cpu.data(), row, slice, nullptr);
    return D3D_OK;
}

VolumeTexture::VolumeTexture(IDirect3DDevice9 *dev, UINT w, UINT h, UINT d, UINT levels, DWORD usage, D3DFORMAT fmt,
                             D3DPOOL pool)
    : m_dev(dev), m_usage(usage), m_format(fmt), m_pool(pool)
{
    if (levels == 0)
    {
        levels = 1;
        for (UINT s = std::max({ w, h, d }); s > 1; s >>= 1)
            ++levels;
    }
    m_levels = levels;
    if (pool != D3DPOOL_SYSTEMMEM && pool != D3DPOOL_SCRATCH)
        m_tex = NewTexture(MTLTextureType3D, fmt, w, h, d, levels, false, false);
    for (UINT l = 0; l < levels; ++l)
        m_volumes.push_back(new Volume(dev, this, fmt, pool, usage, std::max(1u, w >> l), std::max(1u, h >> l),
                                       std::max(1u, d >> l), l));
}

VolumeTexture::~VolumeTexture()
{
    for (Volume *v : m_volumes)
        delete v;
}

HRESULT STDMETHODCALLTYPE VolumeTexture::GetLevelDesc(UINT level, D3DVOLUME_DESC *d)
{
    return level < m_levels ? m_volumes[level]->GetDesc(d) : D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE VolumeTexture::GetVolumeLevel(UINT level, IDirect3DVolume9 **pp)
{
    if (!pp || level >= m_levels)
        return D3DERR_INVALIDCALL;
    *pp = m_volumes[level];
    AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE VolumeTexture::LockBox(UINT level, D3DLOCKED_BOX *lb, const D3DBOX *box, DWORD flags)
{
    return level < m_levels ? m_volumes[level]->LockBox(lb, box, flags) : D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE VolumeTexture::UnlockBox(UINT level)
{
    return level < m_levels ? m_volumes[level]->UnlockBox() : D3DERR_INVALIDCALL;
}

// ---------------------------------------------------------------------------------------------------------------------
// buffers: shared memory the GPU reads directly. A discard lock on a buffer the GPU may still be reading gets a
// fresh allocation (the old one lives until its command buffers finish).
Buffer::Buffer(UINT size, DWORD usage, D3DPOOL pool) : m_size(size), m_usage(usage), m_pool(pool)
{
    m_buf = [g_device newBufferWithLength:std::max(4u, size) options:MTLResourceStorageModeShared];
}

void *Buffer::Lock(UINT offset, UINT size, DWORD flags)
{
    (void)size;
    if ((flags & D3DLOCK_DISCARD) && m_usedSinceDiscard)
    {
        // the GPU may still read the current storage: switch to one it has finished with (or a new one)
        m_retired.push_back({ m_buf, g_frameIndex.load() });
        id<MTLBuffer> next = nil;
        const uint64_t done = g_completedFrame.load();
        for (size_t i = 0; i < m_retired.size(); ++i)
            if (m_retired[i].frame + 1 <= done)
            {
                next = m_retired[i].buf;
                m_retired.erase(m_retired.begin() + (long)i);
                break;
            }
        if (!next)
        {
            next = [g_device newBufferWithLength:std::max(4u, m_size) options:MTLResourceStorageModeShared];
            ++g_bufferAllocs;
        }
        if (m_retired.size() > 8)
            m_retired.erase(m_retired.begin());
        m_buf = next;
        m_usedSinceDiscard = false;
    }
    return (uint8_t *)[m_buf contents] + offset;
}

HRESULT STDMETHODCALLTYPE VertexBuffer::Lock(UINT offset, UINT size, void **pp, DWORD flags)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = m_b.Lock(offset, size, flags);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE VertexBuffer::GetDesc(D3DVERTEXBUFFER_DESC *d)
{
    if (!d)
        return D3DERR_INVALIDCALL;
    d->Format = D3DFMT_VERTEXDATA;
    d->Type = D3DRTYPE_VERTEXBUFFER;
    d->Usage = m_b.m_usage;
    d->Pool = m_b.m_pool;
    d->Size = m_b.m_size;
    d->FVF = m_fvf;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE IndexBuffer::Lock(UINT offset, UINT size, void **pp, DWORD flags)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = m_b.Lock(offset, size, flags);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE IndexBuffer::GetDesc(D3DINDEXBUFFER_DESC *d)
{
    if (!d)
        return D3DERR_INVALIDCALL;
    d->Format = m_format;
    d->Type = D3DRTYPE_INDEXBUFFER;
    d->Usage = m_b.m_usage;
    d->Pool = m_b.m_pool;
    d->Size = m_b.m_size;
    return D3D_OK;
}

// ---------------------------------------------------------------------------------------------------------------------
// shaders and declarations keep their definition
static size_t ShaderLength(const DWORD *fn)
{
    size_t n = 1; // version token
    while (fn[n] != 0x0000FFFF)
        ++n;
    return n + 1;
}

Shader::Shader(IDirect3DDevice9 *dev, const DWORD *fn) : m_dev(dev)
{
    m_code.assign(fn, fn + ShaderLength(fn));
    uint64_t h = 1469598103934665603ull; // FNV-1a
    for (DWORD w : m_code)
        for (int b = 0; b < 4; ++b)
            h = (h ^ ((w >> (b * 8)) & 0xFF)) * 1099511628211ull;
    m_hash = h;
}

const ShaderInfo &Shader::Info()
{
    if (!m_analyzed)
    {
        m_info = AnalyzeShader((const uint32_t *)m_code.data(), m_code.size());
        m_analyzed = true;
    }
    return m_info;
}

HRESULT Shader::GetFunction(void *data, UINT *size)
{
    if (!size)
        return D3DERR_INVALIDCALL;
    const UINT bytes = (UINT)(m_code.size() * sizeof(DWORD));
    if (data)
        memcpy(data, m_code.data(), std::min(*size, bytes));
    *size = bytes;
    return D3D_OK;
}

VertexDecl::VertexDecl(IDirect3DDevice9 *dev, const D3DVERTEXELEMENT9 *e) : m_dev(dev)
{
    uint64_t h = 1469598103934665603ull;
    for (; e->Stream != 0xFF; ++e)
    {
        m_elems.push_back(*e);
        const uint8_t *p = (const uint8_t *)e;
        for (size_t k = 0; k < sizeof(*e); ++k)
            h = (h ^ p[k]) * 1099511628211ull;
    }
    m_hash = h | 1;
}

HRESULT STDMETHODCALLTYPE VertexDecl::GetDeclaration(D3DVERTEXELEMENT9 *e, UINT *n)
{
    if (!n)
        return D3DERR_INVALIDCALL;
    const UINT count = (UINT)m_elems.size() + 1;
    if (e)
    {
        std::copy(m_elems.begin(), m_elems.end(), e);
        e[m_elems.size()] = D3DDECL_END();
    }
    *n = count;
    return D3D_OK;
}

// ---------------------------------------------------------------------------------------------------------------------
// queries: answered from the GPU's progress (event) or hardware visibility buffer (occlusion)
Query::~Query()
{
    if (m_type == D3DQUERYTYPE_OCCLUSION && m_seq)
        DeviceClearOcclusion(m_dev, m_seq);
}

HRESULT STDMETHODCALLTYPE Query::Issue(DWORD flags)
{
    if (m_type == D3DQUERYTYPE_OCCLUSION)
    {
        if (flags & D3DISSUE_BEGIN)
        {
            static std::atomic<uint64_t> s_occSeq{ 1 };
            m_occ = std::make_shared<OcclusionState>();
            m_seq = s_occSeq.fetch_add(1, std::memory_order_relaxed);
            DeviceSetOcclusion(m_dev, m_occ, m_seq);
        }
        if (flags & D3DISSUE_END)
        {
            m_issuedFrame = m_frameCounter ? m_frameCounter->load() : 0;
            DeviceClearOcclusion(m_dev, m_seq);
        }
        return D3D_OK;
    }
    if (flags & D3DISSUE_END)
        m_issuedFrame = m_frameCounter ? m_frameCounter->load() : 0;
    return D3D_OK;
}

DWORD STDMETHODCALLTYPE Query::GetDataSize()
{
    switch (m_type)
    {
    case D3DQUERYTYPE_EVENT: return sizeof(WINBOOL_);
    case D3DQUERYTYPE_OCCLUSION: return sizeof(DWORD);
    case D3DQUERYTYPE_TIMESTAMP: return sizeof(UINT64);
    case D3DQUERYTYPE_TIMESTAMPDISJOINT: return sizeof(WINBOOL_);
    case D3DQUERYTYPE_TIMESTAMPFREQ: return sizeof(UINT64);
    default: return 0;
    }
}

HRESULT STDMETHODCALLTYPE Query::GetData(void *data, DWORD size, DWORD flags)
{
    if (m_type == D3DQUERYTYPE_OCCLUSION)
    {
        if (!m_occ)
        {
            if (data && size >= sizeof(DWORD))
                *(DWORD *)data = 0;
            return S_OK;
        }
        for (const auto &sp : m_occ->spans)
        {
            if (DeviceHasOpenCmd(m_dev, sp.cb))
            {
                if (flags & D3DGETDATA_FLUSH)
                    DeviceFlushWork(m_dev, false);
                return S_FALSE;
            }
            if ([sp.cb status] < MTLCommandBufferStatusCompleted)
                return S_FALSE;
        }
        uint64_t sum = m_occ->resolved;
        for (const auto &sp : m_occ->spans)
        {
            if ([sp.cb status] == MTLCommandBufferStatusCompleted)
                sum += *(const uint64_t *)((const uint8_t *)[sp.buf contents] + sp.off);
        }
        if (data && size >= sizeof(DWORD))
            *(DWORD *)data = sum > 0xFFFFFFFFull ? 0xFFFFFFFFu : (DWORD)sum;
        return S_OK;
    }
    const DWORD need = GetDataSize();
    if (data && size >= need)
    {
        switch (m_type)
        {
        case D3DQUERYTYPE_EVENT: *(WINBOOL_ *)data = TRUE; break;
        case D3DQUERYTYPE_TIMESTAMP: *(UINT64 *)data = SDL_GetTicksNS(); break;
        case D3DQUERYTYPE_TIMESTAMPDISJOINT: *(WINBOOL_ *)data = FALSE; break;
        case D3DQUERYTYPE_TIMESTAMPFREQ: *(UINT64 *)data = 1000000000ull; break;
        default: break;
        }
    }
    return S_OK;
}
} // namespace bo1mtl
