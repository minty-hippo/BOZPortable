// BOZportable Metal renderer: Direct3D 9 resource classes.
#pragma once

#include "mtl_internal.h"
#include "mtl_shader.h"

#include <map>
#include <string>

#include <vector>

namespace bo1mtl
{
uint32_t SampleCount(D3DMULTISAMPLE_TYPE ms); // what Metal supports for a D3D9 multisample type (1 = none)
id<MTLTexture> NewTexture(MTLTextureType type, D3DFORMAT format, uint32_t w, uint32_t h, uint32_t d, uint32_t levels,
                          bool renderTarget, bool depth, uint32_t samples = 1);
void UploadLevel(IDirect3DDevice9 *dev, id<MTLTexture> tex, D3DFORMAT format, uint32_t level, uint32_t slice, uint32_t w,
                 uint32_t h, uint32_t d, const void *data, uint32_t rowPitch, uint32_t slicePitch, const RECT *dirty);

MTLPixelFormat SrgbFormat(MTLPixelFormat f);

// IDirect3DResource9 plumbing shared by everything
template <class Iface, D3DRESOURCETYPE kType> class Resource : public Unknown<Iface>
{
  public:
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **pp) override
    {
        if (!pp)
            return D3DERR_INVALIDCALL;
        *pp = DeviceOf();
        (*pp)->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, const void *, DWORD, DWORD) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, void *, DWORD *) override { return D3DERR_NOTFOUND; }
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID) override { return D3D_OK; }
    DWORD STDMETHODCALLTYPE SetPriority(DWORD p) override
    {
        const DWORD old = m_priority;
        m_priority = p;
        return old;
    }
    DWORD STDMETHODCALLTYPE GetPriority() override { return m_priority; }
    void STDMETHODCALLTYPE PreLoad() override {}
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return kType; }

  protected:
    virtual IDirect3DDevice9 *DeviceOf() = 0;
    DWORD m_priority = 0;
};

template <class Iface, D3DRESOURCETYPE kType> class BaseTexture : public Resource<Iface, kType>
{
  public:
    DWORD STDMETHODCALLTYPE SetLOD(DWORD lod) override
    {
        const DWORD old = m_lod;
        m_lod = lod;
        return old;
    }
    DWORD STDMETHODCALLTYPE GetLOD() override { return m_lod; }
    DWORD STDMETHODCALLTYPE GetLevelCount() override { return m_levels; }
    HRESULT STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE) override { return D3D_OK; }
    D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() override { return D3DTEXF_LINEAR; }
    void STDMETHODCALLTYPE GenerateMipSubLevels() override
    {
        if (!m_tex || m_tex.mipmapLevelCount < 2)
            return;
        bool oneShot = true;
        id<MTLCommandBuffer> cb = DeviceBeginWork(this->DeviceOf(), &oneShot);
        id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
        [blit generateMipmapsForTexture:m_tex];
        [blit endEncoding];
        DeviceEndWork(this->DeviceOf(), cb, oneShot, 0);
    }
    id<MTLTexture> Tex() const { return m_tex; }
    // the texture as sRGB (D3DSAMP_SRGBTEXTURE), when the format has an sRGB twin
    id<MTLTexture> SrgbTex()
    {
        if (!m_tex)
            return nil;
        if (!m_srgb)
        {
            const MTLPixelFormat f = SrgbFormat(m_tex.pixelFormat);
            m_srgb = f == m_tex.pixelFormat ? m_tex : [m_tex newTextureViewWithPixelFormat:f];
            if (!m_srgb)
                m_srgb = m_tex;
        }
        return m_srgb;
    }

    UINT m_levels = 1;
    id<MTLTexture> m_srgb = nil;
    id<MTLTexture> m_tex = nil;
    DWORD m_lod = 0;
};

class Texture;
class CubeTexture;
class VolumeTexture;

class Surface : public Resource<IDirect3DSurface9, D3DRTYPE_SURFACE>
{
  public:
    Surface(IDirect3DDevice9 *dev, IUnknown *container, D3DFORMAT fmt, D3DPOOL pool, DWORD usage, UINT w, UINT h,
            D3DMULTISAMPLE_TYPE ms, bool lockable);
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **pp) override;
    HRESULT STDMETHODCALLTYPE GetContainer(REFIID riid, void **pp) override;
    HRESULT STDMETHODCALLTYPE GetDesc(D3DSURFACE_DESC *d) override;
    HRESULT STDMETHODCALLTYPE LockRect(D3DLOCKED_RECT *lr, const RECT *rect, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect() override;
    HRESULT STDMETHODCALLTYPE GetDC(HDC *) override { return D3DERR_INVALIDCALL; }
    HRESULT STDMETHODCALLTYPE ReleaseDC(HDC) override { return D3DERR_INVALIDCALL; }

    id<MTLTexture> Tex();     // the texture this surface lives in (its own, or its parent's)
    id<MTLTexture> CubeTex(); // a cube face's texture
    id<MTLTexture> Resolved(); // single-sample contents (resolves a multisampled surface)
    id<MTLTexture> EnsureTileResolve(bool srgb);
    void MarkWritten();
    id<MTLTexture> m_resolved = nil;
    id<MTLTexture> m_srgbView = nil;
    id<MTLTexture> m_tileResolve = nil;
    id<MTLTexture> m_tileResolveSrgb = nil;
    id<MTLTexture> m_lastResolveDstTex = nil;
    uint64_t m_writeGen = 0;
    uint64_t m_depthWriteGen = 0;
    uint64_t m_tileResolveGen = ~0ull;
    uint64_t m_lastResolveSrcGen = ~0ull;
    uint64_t m_lastResolveDstGen = ~0ull;
    UINT m_lastResolveDstLevel = 0, m_lastResolveDstSlice = 0;
    static uint64_t TexWriteGen(id<MTLTexture> t);
    static void BumpTexWriteGen(id<MTLTexture> t);
    void EnsureOwnTexture(bool renderTarget, bool depth);
    void ReadBack();
    uint32_t Pitch() const;
    uint8_t *Cpu();

    IDirect3DDevice9 *m_dev;
    IUnknown *m_container; // texture that owns this level (refcounting goes there), or null (standalone)
    Texture *m_parentTex = nullptr;
    CubeTexture *m_parentCube = nullptr;
    D3DFORMAT m_format;
    D3DPOOL m_pool;
    DWORD m_usage;
    UINT m_w, m_h;
    D3DMULTISAMPLE_TYPE m_ms;
    bool m_lockable;
    UINT m_level = 0, m_slice = 0;
    id<MTLTexture> m_tex = nil; // standalone surfaces (render targets, depth, back buffer)
    std::vector<uint8_t> m_cpu;
    bool m_locked = false, m_hasDirty = false;
    RECT m_dirty = {};

  protected:
    IDirect3DDevice9 *DeviceOf() override { return m_dev; }
};

class Texture : public BaseTexture<IDirect3DTexture9, D3DRTYPE_TEXTURE>
{
  public:
    Texture(IDirect3DDevice9 *dev, UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool);
    ~Texture() override;
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DSURFACE_DESC *d) override;
    HRESULT STDMETHODCALLTYPE GetSurfaceLevel(UINT level, IDirect3DSurface9 **pp) override;
    HRESULT STDMETHODCALLTYPE LockRect(UINT level, D3DLOCKED_RECT *lr, const RECT *rect, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect(UINT level) override;
    HRESULT STDMETHODCALLTYPE AddDirtyRect(const RECT *) override { return D3D_OK; }

    IDirect3DDevice9 *m_dev;
    UINT m_w, m_h;
    DWORD m_usage;
    D3DFORMAT m_format;
    D3DPOOL m_pool;
    std::vector<Surface *> m_surfaces;

  protected:
    IDirect3DDevice9 *DeviceOf() override { return m_dev; }
};

class CubeTexture : public BaseTexture<IDirect3DCubeTexture9, D3DRTYPE_CUBETEXTURE>
{
  public:
    CubeTexture(IDirect3DDevice9 *dev, UINT edge, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool);
    ~CubeTexture() override;
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DSURFACE_DESC *d) override;
    HRESULT STDMETHODCALLTYPE GetCubeMapSurface(D3DCUBEMAP_FACES face, UINT level, IDirect3DSurface9 **pp) override;
    HRESULT STDMETHODCALLTYPE LockRect(D3DCUBEMAP_FACES face, UINT level, D3DLOCKED_RECT *lr, const RECT *rect,
                                       DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect(D3DCUBEMAP_FACES face, UINT level) override;
    HRESULT STDMETHODCALLTYPE AddDirtyRect(D3DCUBEMAP_FACES, const RECT *) override { return D3D_OK; }
    Surface *Face(D3DCUBEMAP_FACES face, UINT level);

    IDirect3DDevice9 *m_dev;
    UINT m_edge;
    DWORD m_usage;
    D3DFORMAT m_format;
    D3DPOOL m_pool;
    std::vector<Surface *> m_surfaces; // face-major

  protected:
    IDirect3DDevice9 *DeviceOf() override { return m_dev; }
};

class Volume : public Unknown<IDirect3DVolume9>
{
  public:
    Volume(IDirect3DDevice9 *dev, VolumeTexture *parent, D3DFORMAT fmt, D3DPOOL pool, DWORD usage, UINT w, UINT h,
           UINT d, UINT level);
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **pp) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, const void *, DWORD, DWORD) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, void *, DWORD *) override { return D3DERR_NOTFOUND; }
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetContainer(REFIID riid, void **pp) override;
    HRESULT STDMETHODCALLTYPE GetDesc(D3DVOLUME_DESC *d) override;
    HRESULT STDMETHODCALLTYPE LockBox(D3DLOCKED_BOX *lb, const D3DBOX *box, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockBox() override;

    IDirect3DDevice9 *m_dev;
    VolumeTexture *m_parent;
    D3DFORMAT m_format;
    D3DPOOL m_pool;
    DWORD m_usage;
    UINT m_w, m_h, m_d, m_level;
    std::vector<uint8_t> m_cpu;
};

class VolumeTexture : public BaseTexture<IDirect3DVolumeTexture9, D3DRTYPE_VOLUMETEXTURE>
{
  public:
    VolumeTexture(IDirect3DDevice9 *dev, UINT w, UINT h, UINT d, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool);
    ~VolumeTexture() override;
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DVOLUME_DESC *d) override;
    HRESULT STDMETHODCALLTYPE GetVolumeLevel(UINT level, IDirect3DVolume9 **pp) override;
    HRESULT STDMETHODCALLTYPE LockBox(UINT level, D3DLOCKED_BOX *lb, const D3DBOX *box, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockBox(UINT level) override;
    HRESULT STDMETHODCALLTYPE AddDirtyBox(const D3DBOX *) override { return D3D_OK; }

    IDirect3DDevice9 *m_dev;
    DWORD m_usage;
    D3DFORMAT m_format;
    D3DPOOL m_pool;
    std::vector<Volume *> m_volumes;

  protected:
    IDirect3DDevice9 *DeviceOf() override { return m_dev; }
};

struct Buffer
{
    Buffer(UINT size, DWORD usage, D3DPOOL pool);
    void *Lock(UINT offset, UINT size, DWORD flags);
    id<MTLBuffer> m_buf;
    UINT m_size;
    DWORD m_usage;
    D3DPOOL m_pool;
    bool m_usedSinceDiscard = false; // a draw has used it since the last discard
    // storage retired by discard locks, reusable once the GPU has finished the frame that last read it
    struct Retired
    {
        id<MTLBuffer> buf;
        uint64_t frame;
    };
    std::vector<Retired> m_retired;
};

class VertexBuffer : public Resource<IDirect3DVertexBuffer9, D3DRTYPE_VERTEXBUFFER>
{
  public:
    VertexBuffer(IDirect3DDevice9 *dev, UINT size, DWORD usage, DWORD fvf, D3DPOOL pool)
        : m_dev(dev), m_b(size, usage, pool), m_fvf(fvf)
    {
    }
    HRESULT STDMETHODCALLTYPE Lock(UINT offset, UINT size, void **pp, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE Unlock() override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetDesc(D3DVERTEXBUFFER_DESC *d) override;
    IDirect3DDevice9 *m_dev;
    Buffer m_b;
    DWORD m_fvf;

  protected:
    IDirect3DDevice9 *DeviceOf() override { return m_dev; }
};

class IndexBuffer : public Resource<IDirect3DIndexBuffer9, D3DRTYPE_INDEXBUFFER>
{
  public:
    IndexBuffer(IDirect3DDevice9 *dev, UINT size, DWORD usage, D3DFORMAT fmt, D3DPOOL pool)
        : m_dev(dev), m_b(size, usage, pool), m_format(fmt)
    {
    }
    HRESULT STDMETHODCALLTYPE Lock(UINT offset, UINT size, void **pp, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE Unlock() override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetDesc(D3DINDEXBUFFER_DESC *d) override;
    IDirect3DDevice9 *m_dev;
    Buffer m_b;
    D3DFORMAT m_format;

  protected:
    IDirect3DDevice9 *DeviceOf() override { return m_dev; }
};

struct Shader
{
    Shader(IDirect3DDevice9 *dev, const DWORD *fn);
    HRESULT GetFunction(void *data, UINT *size);
    const ShaderInfo &Info(); // analysed on first use
    IDirect3DDevice9 *m_dev;
    std::vector<DWORD> m_code;
    uint64_t m_hash = 0;
    bool m_analyzed = false;
    ShaderInfo m_info;
    std::map<std::string, id<MTLFunction>> m_variants; // translated + compiled, by variant key (nil = failed)
};

class VertexShader : public Unknown<IDirect3DVertexShader9>
{
  public:
    VertexShader(IDirect3DDevice9 *dev, const DWORD *fn) : m_s(dev, fn) {}
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **pp) override
    {
        *pp = m_s.m_dev;
        m_s.m_dev->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFunction(void *data, UINT *size) override { return m_s.GetFunction(data, size); }
    Shader m_s;
};

class PixelShader : public Unknown<IDirect3DPixelShader9>
{
  public:
    PixelShader(IDirect3DDevice9 *dev, const DWORD *fn) : m_s(dev, fn) {}
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **pp) override
    {
        *pp = m_s.m_dev;
        m_s.m_dev->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFunction(void *data, UINT *size) override { return m_s.GetFunction(data, size); }
    Shader m_s;
};

class VertexDecl : public Unknown<IDirect3DVertexDeclaration9>
{
  public:
    VertexDecl(IDirect3DDevice9 *dev, const D3DVERTEXELEMENT9 *e);
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **pp) override
    {
        *pp = m_dev;
        m_dev->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDeclaration(D3DVERTEXELEMENT9 *e, UINT *n) override;
    IDirect3DDevice9 *m_dev;
    std::vector<D3DVERTEXELEMENT9> m_elems;
    uint64_t m_hash = 0;
};

class Query : public Unknown<IDirect3DQuery9>
{
  public:
    Query(IDirect3DDevice9 *dev, D3DQUERYTYPE type, std::atomic<uint64_t> *frameCounter)
        : m_dev(dev), m_type(type), m_frameCounter(frameCounter)
    {
    }
    ~Query() override;
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **pp) override
    {
        *pp = m_dev;
        m_dev->AddRef();
        return D3D_OK;
    }
    D3DQUERYTYPE STDMETHODCALLTYPE GetType() override { return m_type; }
    DWORD STDMETHODCALLTYPE GetDataSize() override;
    HRESULT STDMETHODCALLTYPE Issue(DWORD flags) override;
    HRESULT STDMETHODCALLTYPE GetData(void *data, DWORD size, DWORD flags) override;
    IDirect3DDevice9 *m_dev;
    D3DQUERYTYPE m_type;
    std::atomic<uint64_t> *m_frameCounter;
    uint64_t m_issuedFrame = 0;
    std::shared_ptr<OcclusionState> m_occ;
    uint64_t m_seq = 0;
};

class StateBlock : public Unknown<IDirect3DStateBlock9>
{
  public:
    explicit StateBlock(IDirect3DDevice9 *dev) : m_dev(dev) {}
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **pp) override
    {
        *pp = m_dev;
        m_dev->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE Capture() override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE Apply() override { return D3D_OK; }
    IDirect3DDevice9 *m_dev;
};
} // namespace bo1mtl
