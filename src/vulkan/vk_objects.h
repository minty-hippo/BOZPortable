// BOZportable native Vulkan renderer: the Direct3D 9 resource objects.
#pragma once
#include <atomic>

#include "vk_internal.h"
#include "../gfx_d3d/d3d9_vk_interop.h"

namespace bo1vk
{
class Device;
extern Device *g_device; // the one device (the engine makes one)

// the GPU image behind a texture or a standalone surface. Always in VK_IMAGE_LAYOUT_GENERAL.
// a number no other image ever had (the texture descriptor set cache's keys: a destroyed image's view handle can be
// reused by a new image, its number cannot)
inline uint64_t NextImageUid()
{
    static std::atomic<uint64_t> s_next{ 1 };
    return s_next.fetch_add(1);
}

struct Image
{
    ~Image();
    uint64_t uid = NextImageUid();
    VkImage image = VK_NULL_HANDLE;
    Allocation mem;
    D3DFORMAT d3dFormat = D3DFMT_UNKNOWN;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageViewType viewType = VK_IMAGE_VIEW_TYPE_2D;
    uint32_t w = 1, h = 1, d = 1, levels = 1, layers = 1, samples = 1;
    bool depth = false, stencil = false, renderTarget = false;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    uint64_t lastUse = 0; // the last submission that read or wrote it
    uint32_t uploads = 0, renders = 0; // debug: how often it was filled from the CPU / drawn into
    bool external = false; // a swap chain image: its views are ours, the image is not
    VkImageUsageFlags usage = 0;
    // sampling (the D3D9 swizzle), its sRGB twin, and attachment views by level / layer / sRGB
    VkImageView SampleView(bool srgb);
    VkImageView AttachView(uint32_t level, uint32_t layer, bool srgb);
    bool HasSrgb() const { return srgbFormat != VK_FORMAT_UNDEFINED; }
    VkFormat AttachFormat(bool srgb) const { return srgb && srgbFormat ? srgbFormat : format; }

    VkFormat srgbFormat = VK_FORMAT_UNDEFINED;
    VkComponentMapping swizzle = {};
    VkImageView view = VK_NULL_HANDLE, viewSrgb = VK_NULL_HANDLE;
    std::unordered_map<uint32_t, VkImageView> attach;
};
// a 2D / cube / 3D image (samples > 1: a multisampled render target); the first-use layout transition is recorded
std::shared_ptr<Image> CreateImage(D3DFORMAT fmt, VkImageViewType type, uint32_t w, uint32_t h, uint32_t d,
                                   uint32_t levels, uint32_t samples, bool renderTarget, bool depthStencil,
                                   VkImageUsageFlags extraUsage = 0);

template <class Iface, D3DRESOURCETYPE kType> class Resource : public Unknown<Iface>
{
  public:
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **pp) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, const void *, DWORD, DWORD) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, void *, DWORD *) override { return D3DERR_NOTFOUND; }
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID) override { return D3D_OK; }
    DWORD STDMETHODCALLTYPE SetPriority(DWORD p) override
    {
        const DWORD o = m_priority;
        m_priority = p;
        return o;
    }
    DWORD STDMETHODCALLTYPE GetPriority() override { return m_priority; }
    void STDMETHODCALLTYPE PreLoad() override {}
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return kType; }

  protected:
    DWORD m_priority = 0;
};

class Surface : public Resource<IDirect3DSurface9, D3DRTYPE_SURFACE>
{
  public:
    // container: the texture this is a level / face of (reference counting goes there), else standalone
    Surface(IUnknown *container, std::shared_ptr<Image> img, uint32_t level, uint32_t layer, D3DFORMAT fmt, D3DPOOL pool,
            DWORD usage, UINT w, UINT h, D3DMULTISAMPLE_TYPE ms);
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;
    HRESULT STDMETHODCALLTYPE GetContainer(REFIID riid, void **pp) override;
    HRESULT STDMETHODCALLTYPE GetDesc(D3DSURFACE_DESC *d) override;
    HRESULT STDMETHODCALLTYPE LockRect(D3DLOCKED_RECT *lr, const RECT *rect, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect() override;
    HRESULT STDMETHODCALLTYPE GetDC(HDC *) override { return D3DERR_INVALIDCALL; }
    HRESULT STDMETHODCALLTYPE ReleaseDC(HDC) override { return D3DERR_INVALIDCALL; }

    bool OnGpu() const { return (bool)m_img; }
    uint8_t *Cpu(); // system-memory surfaces: their pixels
    uint32_t Pitch() const { return RowPitch(m_format, m_w); }

    IUnknown *m_container;
    std::shared_ptr<Image> m_img; // null: system memory (or a NULL render target)
    uint32_t m_level, m_layer;
    D3DFORMAT m_format;
    D3DPOOL m_pool;
    DWORD m_usage;
    UINT m_w, m_h;
    D3DMULTISAMPLE_TYPE m_ms;
    std::vector<uint8_t> m_cpu;
    // an open lock on a GPU surface: the pixels go up (or came down) through this
    std::vector<uint8_t> m_lockBuf;
    RECT m_lockRect = {};
    DWORD m_lockFlags = 0;
    bool m_locked = false;
};

template <class Iface, D3DRESOURCETYPE kType> class BaseTexture : public Resource<Iface, kType>
{
  public:
    // DXVK's ID3D9VkInteropTexture (the upscalers use it): the texture's Vulkan image
    struct InteropTexture final : public ID3D9VkInteropTexture
    {
        BaseTexture *t = nullptr;
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **pp) override { return t->QueryInterface(riid, pp); }
        ULONG STDMETHODCALLTYPE AddRef() override { return t->AddRef(); }
        ULONG STDMETHODCALLTYPE Release() override { return t->Release(); }
        HRESULT STDMETHODCALLTYPE GetVulkanImageInfo(VkImage *handle, VkImageLayout *layout, VkImageCreateInfo *info) override
        {
            const Image *img = t->m_img.get();
            if (!img)
                return D3DERR_INVALIDCALL;
            if (handle)
                *handle = img->image;
            if (layout)
                *layout = VK_IMAGE_LAYOUT_GENERAL; // every image of this renderer stays in GENERAL
            if (info)
            {
                info->imageType = img->viewType == VK_IMAGE_VIEW_TYPE_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
                info->format = img->format;
                info->extent = { img->w, img->h, img->d };
                info->mipLevels = img->levels;
                info->arrayLayers = img->layers;
                info->samples = (VkSampleCountFlagBits)img->samples;
                info->tiling = VK_IMAGE_TILING_OPTIMAL;
                info->usage = img->usage;
                info->initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            }
            return D3D_OK;
        }
    } m_interop;
    BaseTexture() { m_interop.t = this; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **pp) override
    {
        if (pp && riid == __uuidof(ID3D9VkInteropTexture))
        {
            *pp = static_cast<ID3D9VkInteropTexture *>(&m_interop);
            this->AddRef();
            return S_OK;
        }
        return Resource<Iface, kType>::QueryInterface(riid, pp);
    }
    DWORD STDMETHODCALLTYPE SetLOD(DWORD lod) override
    {
        const DWORD o = m_lod;
        m_lod = lod;
        return o;
    }
    DWORD STDMETHODCALLTYPE GetLOD() override { return m_lod; }
    DWORD STDMETHODCALLTYPE GetLevelCount() override { return m_levels; }
    HRESULT STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE) override { return D3D_OK; }
    D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() override { return D3DTEXF_LINEAR; }
    void STDMETHODCALLTYPE GenerateMipSubLevels() override {}

    std::shared_ptr<Image> m_img;
    D3DFORMAT m_format = D3DFMT_UNKNOWN;
    UINT m_levels = 1;
    DWORD m_lod = 0, m_usage = 0;
    D3DPOOL m_pool = D3DPOOL_MANAGED;
};

class Texture : public BaseTexture<IDirect3DTexture9, D3DRTYPE_TEXTURE>
{
  public:
    Texture(UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, VkImageUsageFlags extraUsage = 0);
    ~Texture();
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DSURFACE_DESC *d) override;
    HRESULT STDMETHODCALLTYPE GetSurfaceLevel(UINT level, IDirect3DSurface9 **pp) override;
    HRESULT STDMETHODCALLTYPE LockRect(UINT level, D3DLOCKED_RECT *lr, const RECT *rect, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect(UINT level) override;
    HRESULT STDMETHODCALLTYPE AddDirtyRect(const RECT *) override { return D3D_OK; }
    std::vector<Surface *> m_surfaces;
};

class CubeTexture : public BaseTexture<IDirect3DCubeTexture9, D3DRTYPE_CUBETEXTURE>
{
  public:
    CubeTexture(UINT edge, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool);
    ~CubeTexture();
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DSURFACE_DESC *d) override;
    HRESULT STDMETHODCALLTYPE GetCubeMapSurface(D3DCUBEMAP_FACES face, UINT level, IDirect3DSurface9 **pp) override;
    HRESULT STDMETHODCALLTYPE LockRect(D3DCUBEMAP_FACES face, UINT level, D3DLOCKED_RECT *lr, const RECT *rect, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect(D3DCUBEMAP_FACES face, UINT level) override;
    HRESULT STDMETHODCALLTYPE AddDirtyRect(D3DCUBEMAP_FACES, const RECT *) override { return D3D_OK; }
    Surface *Face(UINT face, UINT level) { return m_surfaces[face * m_levels + level]; }
    std::vector<Surface *> m_surfaces;
};

class VolumeTexture;
class Volume : public Unknown<IDirect3DVolume9>
{
  public:
    Volume(VolumeTexture *parent, UINT level, UINT w, UINT h, UINT d) : m_parent(parent), m_level(level), m_w(w), m_h(h), m_d(d) {}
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
    VolumeTexture *m_parent;
    UINT m_level, m_w, m_h, m_d;
    // the level's contents on the CPU, kept between locks: a lock of part of the volume leaves the rest as it was
    std::vector<uint8_t> m_lockBuf;
    D3DBOX m_lockBox = {};
    bool m_locked = false, m_lockReadOnly = false;
};

class VolumeTexture : public BaseTexture<IDirect3DVolumeTexture9, D3DRTYPE_VOLUMETEXTURE>
{
  public:
    VolumeTexture(UINT w, UINT h, UINT d, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool);
    ~VolumeTexture();
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DVOLUME_DESC *d) override;
    HRESULT STDMETHODCALLTYPE GetVolumeLevel(UINT level, IDirect3DVolume9 **pp) override;
    HRESULT STDMETHODCALLTYPE LockBox(UINT level, D3DLOCKED_BOX *lb, const D3DBOX *box, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockBox(UINT level) override;
    HRESULT STDMETHODCALLTYPE AddDirtyBox(const D3DBOX *) override { return D3D_OK; }
    std::vector<Volume *> m_volumes;
};

// vertex / index buffer memory: host-visible, renamed when the CPU writes while the GPU may still read it
struct Buffer
{
    Buffer(UINT size, DWORD usage, VkBufferUsageFlags vkUsage);
    ~Buffer();
    void *Lock(UINT offset, UINT size, DWORD flags);
    BufferAlloc m_cur;
    std::vector<BufferAlloc> m_spare; // renamed-away copies, reusable once m_spareUse[i] is finished
    std::vector<uint64_t> m_spareUse;
    uint64_t m_lastUse = 0;
    UINT m_size;
    DWORD m_usage;
    VkBufferUsageFlags m_vkUsage;
};

class VertexBuffer : public Resource<IDirect3DVertexBuffer9, D3DRTYPE_VERTEXBUFFER>
{
  public:
    VertexBuffer(UINT size, DWORD usage, DWORD fvf, D3DPOOL pool)
        : m_b(size, usage, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT), m_fvf(fvf), m_pool(pool) {}
    HRESULT STDMETHODCALLTYPE Lock(UINT offset, UINT size, void **pp, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE Unlock() override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetDesc(D3DVERTEXBUFFER_DESC *d) override;
    Buffer m_b;
    DWORD m_fvf;
    D3DPOOL m_pool;
};

class IndexBuffer : public Resource<IDirect3DIndexBuffer9, D3DRTYPE_INDEXBUFFER>
{
  public:
    IndexBuffer(UINT size, DWORD usage, D3DFORMAT fmt, D3DPOOL pool)
        : m_b(size, usage, VK_BUFFER_USAGE_INDEX_BUFFER_BIT), m_format(fmt), m_pool(pool) {}
    HRESULT STDMETHODCALLTYPE Lock(UINT offset, UINT size, void **pp, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE Unlock() override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetDesc(D3DINDEXBUFFER_DESC *d) override;
    Buffer m_b;
    D3DFORMAT m_format;
    D3DPOOL m_pool;
};

class VertexDecl : public Unknown<IDirect3DVertexDeclaration9>
{
  public:
    explicit VertexDecl(const D3DVERTEXELEMENT9 *e);
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **pp) override;
    HRESULT STDMETHODCALLTYPE GetDeclaration(D3DVERTEXELEMENT9 *e, UINT *n) override;
    std::vector<D3DVERTEXELEMENT9> m_elems; // without the end marker
    uint64_t m_hash = 0;
};

// a compiled shader variant (SPIR-V module); built on a worker thread
struct ShaderModule
{
    std::mutex mx;               // held while it compiles (a second pipeline that needs it waits)
    std::atomic<int> state{ 0 }; // 0 not compiled yet, 1 ready, -1 failed
    VkShaderModule module = VK_NULL_HANDLE;
    ShaderInfo info; // of this variant (vs: outputs the ps needs to know)
};

struct Shader
{
    explicit Shader(const DWORD *fn);
    ~Shader();
    std::vector<uint32_t> m_code;
    uint64_t m_hash = 0;
    ShaderInfo m_info;
    std::mutex m_mx;
    std::unordered_map<uint64_t, std::shared_ptr<ShaderModule>> m_variants;
};

class VertexShader : public Unknown<IDirect3DVertexShader9>
{
  public:
    explicit VertexShader(const DWORD *fn) : m_s(fn) {}
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **pp) override;
    HRESULT STDMETHODCALLTYPE GetFunction(void *data, UINT *size) override;
    Shader m_s;
};

class PixelShader : public Unknown<IDirect3DPixelShader9>
{
  public:
    explicit PixelShader(const DWORD *fn) : m_s(fn) {}
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **pp) override;
    HRESULT STDMETHODCALLTYPE GetFunction(void *data, UINT *size) override;
    Shader m_s;
};

class Query : public Unknown<IDirect3DQuery9>
{
  public:
    explicit Query(D3DQUERYTYPE t);
    ~Query();
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **pp) override;
    D3DQUERYTYPE STDMETHODCALLTYPE GetType() override { return m_type; }
    DWORD STDMETHODCALLTYPE GetDataSize() override;
    HRESULT STDMETHODCALLTYPE Issue(DWORD flags) override;
    HRESULT STDMETHODCALLTYPE GetData(void *data, DWORD size, DWORD flags) override;
    D3DQUERYTYPE m_type;
    uint64_t m_submission = 0; // the submission the end was recorded in
    unsigned m_unflushedPolls = 0;
    bool m_issued = false;
    // occlusion: the issue before the current one, unread when the query was issued again (read instead while the
    // current one is still on the GPU: with both eyes a frame, the engine issues again before the GPU is done)
    std::vector<uint32_t> m_prevSlots;
    uint64_t m_prevSubmission = 0;
    bool m_prevValid = false;
    // occlusion: the device pool's slots it counted in (one per rendering scope)
    std::vector<uint32_t> m_slots;
    uint32_t m_slot = UINT32_MAX; // timestamp: its slot in the device's timestamp pool
};
} // namespace bo1vk
