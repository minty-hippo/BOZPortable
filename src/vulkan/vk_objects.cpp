// BOZportable native Vulkan renderer: the Direct3D 9 resource objects (images, surfaces, textures, buffers, vertex
// declarations, shaders, queries).
#include "vk_device.h"

#include <algorithm>
#include <cstring>

namespace bo1vk
{
Device *g_device = nullptr;

static HRESULT DeviceOut(IDirect3DDevice9 **pp)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = g_device;
    if (g_device)
        g_device->AddRef();
    return D3D_OK;
}

template <class I, D3DRESOURCETYPE T> HRESULT STDMETHODCALLTYPE Resource<I, T>::GetDevice(IDirect3DDevice9 **pp)
{
    return DeviceOut(pp);
}
template class Resource<IDirect3DSurface9, D3DRTYPE_SURFACE>;
template class Resource<IDirect3DTexture9, D3DRTYPE_TEXTURE>;
template class Resource<IDirect3DCubeTexture9, D3DRTYPE_CUBETEXTURE>;
template class Resource<IDirect3DVolumeTexture9, D3DRTYPE_VOLUMETEXTURE>;
template class Resource<IDirect3DVertexBuffer9, D3DRTYPE_VERTEXBUFFER>;
template class Resource<IDirect3DIndexBuffer9, D3DRTYPE_INDEXBUFFER>;

// ---------------------------------------------------------------------------------------------------------------------
// images
Image::~Image()
{
    // the GPU may still use it: destroyed once the last submission that did is finished
    VkImage im = external ? VK_NULL_HANDLE : image;
    Allocation m = mem;
    std::vector<VkImageView> views;
    if (view)
        views.push_back(view);
    if (viewSrgb)
        views.push_back(viewSrgb);
    for (auto &kv : attach)
        views.push_back(kv.second);
    DeferDestroy(
        [im, m, views]() mutable {
            for (VkImageView v : views)
                vkDestroyImageView(g_vk.dev, v, nullptr);
            if (im)
                vkDestroyImage(g_vk.dev, im, nullptr);
            MemFree(m);
        },
        std::max<uint64_t>(lastUse, 1));
}

VkImageView Image::SampleView(bool srgb)
{
    VkImageView &v = srgb && srgbFormat ? viewSrgb : view;
    if (v)
        return v;
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = image;
    vi.viewType = samples > 1 ? VK_IMAGE_VIEW_TYPE_2D : viewType;
    vi.format = srgb && srgbFormat ? srgbFormat : format;
    vi.components = depth ? VkComponentMapping{} : swizzle;
    vi.subresourceRange.aspectMask = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = levels;
    vi.subresourceRange.layerCount = layers;
    vkCreateImageView(g_vk.dev, &vi, nullptr, &v);
    return v;
}

VkImageView Image::AttachView(uint32_t level, uint32_t layer, bool srgb)
{
    srgb = srgb && srgbFormat;
    const uint32_t key = level | layer << 8 | (srgb ? 1u << 16 : 0);
    auto it = attach.find(key);
    if (it != attach.end())
        return it->second;
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = srgb ? srgbFormat : format;
    vi.subresourceRange.aspectMask = aspect;
    vi.subresourceRange.baseMipLevel = level;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.baseArrayLayer = layer;
    vi.subresourceRange.layerCount = 1;
    VkImageView v = VK_NULL_HANDLE;
    vkCreateImageView(g_vk.dev, &vi, nullptr, &v);
    attach[key] = v;
    return v;
}

std::shared_ptr<Image> CreateImage(D3DFORMAT fmt, VkImageViewType type, uint32_t w, uint32_t h, uint32_t d,
                                   uint32_t levels, uint32_t samples, bool renderTarget, bool depthStencil,
                                   VkImageUsageFlags extraUsage)
{
    ++g_statImages;
    const FormatInfo &fi = GetFormat(fmt);
    if (fi.vk == VK_FORMAT_UNDEFINED)
        return nullptr;
    auto img = std::make_shared<Image>();
    img->d3dFormat = fmt;
    img->format = fi.vk;
    img->viewType = type;
    img->w = std::max(1u, w);
    img->h = std::max(1u, h);
    img->d = type == VK_IMAGE_VIEW_TYPE_3D ? std::max(1u, d) : 1;
    img->samples = std::max(1u, samples);
    img->levels = img->samples > 1 ? 1 : std::max(1u, levels);
    img->layers = type == VK_IMAGE_VIEW_TYPE_CUBE ? 6 : 1;
    img->depth = fi.depth;
    img->stencil = fi.stencil;
    img->renderTarget = renderTarget || depthStencil;
    img->aspect = fi.depth ? (VK_IMAGE_ASPECT_DEPTH_BIT | (fi.stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0)) : VK_IMAGE_ASPECT_COLOR_BIT;
    img->swizzle = fi.swizzle;
    img->srgbFormat = fi.srgb;

    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ci.imageType = type == VK_IMAGE_VIEW_TYPE_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ci.format = fi.vk;
    ci.extent = { img->w, img->h, img->d };
    ci.mipLevels = img->levels;
    ci.arrayLayers = img->layers;
    ci.samples = (VkSampleCountFlagBits)img->samples;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (fi.depth)
        ci.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    else if (renderTarget)
        ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.usage |= extraUsage;
    img->usage = ci.usage;
    if (type == VK_IMAGE_VIEW_TYPE_CUBE)
        ci.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    if (fi.srgb)
        ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(g_vk.dev, &ci, nullptr, &img->image) != VK_SUCCESS)
    {
        Log("could not create a %ux%u image (D3D format %u)", w, h, (unsigned)fmt);
        img->image = VK_NULL_HANDLE;
        return nullptr;
    }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(g_vk.dev, img->image, &req);
    if (!MemAlloc(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false, img->mem) ||
        vkBindImageMemory(g_vk.dev, img->image, img->mem.mem, img->mem.offset) != VK_SUCCESS)
    {
        Log("out of video memory for a %ux%u image", w, h);
        return nullptr;
    }
    if (g_device)
        g_device->InitImageLayout(img->image, img->aspect, img->levels, img->layers);
    return img;
}

// ---------------------------------------------------------------------------------------------------------------------
// surfaces
Surface::Surface(IUnknown *container, std::shared_ptr<Image> img, uint32_t level, uint32_t layer, D3DFORMAT fmt,
                 D3DPOOL pool, DWORD usage, UINT w, UINT h, D3DMULTISAMPLE_TYPE ms)
    : m_container(container), m_img(std::move(img)), m_level(level), m_layer(layer), m_format(fmt), m_pool(pool),
      m_usage(usage), m_w(std::max(1u, w)), m_h(std::max(1u, h)), m_ms(ms)
{
}

ULONG STDMETHODCALLTYPE Surface::AddRef()
{
    return m_container ? m_container->AddRef() : Unknown::AddRef();
}

ULONG STDMETHODCALLTYPE Surface::Release()
{
    return m_container ? m_container->Release() : Unknown::Release();
}

HRESULT STDMETHODCALLTYPE Surface::GetContainer(REFIID riid, void **pp)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    if (m_container)
        return m_container->QueryInterface(riid, pp);
    return g_device ? g_device->QueryInterface(riid, pp) : E_NOINTERFACE;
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

uint8_t *Surface::Cpu()
{
    if (m_cpu.empty())
        m_cpu.resize((size_t)Pitch() * RowCount(m_format, m_h));
    return m_cpu.data();
}

HRESULT STDMETHODCALLTYPE Surface::LockRect(D3DLOCKED_RECT *lr, const RECT *rect, DWORD flags)
{
    DEVLOCK;
    if (!lr || m_locked)
        return D3DERR_INVALIDCALL;
    const FormatInfo &fi = GetFormat(m_format);
    RECT r = rect ? *rect : RECT{ 0, 0, (LONG)m_w, (LONG)m_h };
    if (!m_img)
    {
        // system memory: the pixels themselves
        uint8_t *base = Cpu();
        lr->Pitch = (INT)Pitch();
        lr->pBits = base + (size_t)(r.top / fi.blockDim) * Pitch() + (size_t)(r.left / fi.blockDim) * fi.bytesPerBlock;
        m_locked = true;
        m_lockFlags = flags;
        return D3D_OK;
    }
    // a GPU surface: a buffer the pixels go up through on unlock (read back first for render targets / read-only)
    const uint32_t rw = (uint32_t)(r.right - r.left), rh = (uint32_t)(r.bottom - r.top);
    const uint32_t pitch = RowPitch(m_format, rw);
    m_lockBuf.assign((size_t)pitch * RowCount(m_format, rh), 0);
    // what is there already comes back first where the lock keeps it: read-only locks, render targets, and a part of a
    // texture locked without DISCARD (Direct3D 9 keeps the pixels around the written ones; the whole rectangle goes up
    // on unlock, so without this a partial update - ImGui's font atlas growing - wiped its neighbours)
    const bool partial = rect && (rw < m_w || rh < m_h);
    if ((flags & D3DLOCK_READONLY) ||
        (!(flags & D3DLOCK_DISCARD) && ((m_usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) || partial)))
    {
        static int s_partialReads;
        if (partial && !(flags & D3DLOCK_READONLY) && s_partialReads++ < 5)
            Log("partial lock %ux%u of %ux%u: keeping its pixels", rw, rh, m_w, m_h);
        g_device->ReadbackImage(*m_img, m_level, m_layer, r, m_lockBuf.data(), pitch);
    }
    lr->Pitch = (INT)pitch;
    lr->pBits = m_lockBuf.data();
    m_lockRect = r;
    m_lockFlags = flags;
    m_locked = true;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Surface::UnlockRect()
{
    DEVLOCK;
    if (!m_locked)
        return D3DERR_INVALIDCALL;
    m_locked = false;
    if (m_img && !(m_lockFlags & D3DLOCK_READONLY) && !m_img->depth)
        g_device->UploadImage(*m_img, m_level, m_layer, m_lockRect, 0, 1, m_lockBuf.data(),
                              RowPitch(m_format, (uint32_t)(m_lockRect.right - m_lockRect.left)), 0);
    std::vector<uint8_t>().swap(m_lockBuf);
    return D3D_OK;
}

// ---------------------------------------------------------------------------------------------------------------------
// textures
static UINT LevelCount(UINT levels, UINT w, UINT h, UINT d = 1)
{
    UINT full = 1;
    for (UINT m = std::max({ w, h, d }); m > 1; m >>= 1)
        ++full;
    return levels == 0 ? full : std::min(levels, full);
}

static bool OnGpuPool(D3DPOOL pool)
{
    return pool != D3DPOOL_SYSTEMMEM && pool != D3DPOOL_SCRATCH;
}

Texture::Texture(UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, VkImageUsageFlags extraUsage)
{
    m_format = fmt;
    m_usage = usage;
    m_pool = pool;
    m_levels = (usage & D3DUSAGE_AUTOGENMIPMAP) ? 1 : LevelCount(levels, w, h);
    if (OnGpuPool(pool))
        m_img = CreateImage(fmt, VK_IMAGE_VIEW_TYPE_2D, w, h, 1, m_levels, 1, (usage & D3DUSAGE_RENDERTARGET) != 0,
                            (usage & D3DUSAGE_DEPTHSTENCIL) != 0, extraUsage);
    for (UINT l = 0; l < m_levels; ++l)
        m_surfaces.push_back(new Surface(this, m_img, l, 0, fmt, pool, usage, std::max(1u, w >> l), std::max(1u, h >> l),
                                         D3DMULTISAMPLE_NONE));
}

Texture::~Texture()
{
    for (Surface *s : m_surfaces)
        delete s;
}

HRESULT STDMETHODCALLTYPE Texture::GetLevelDesc(UINT level, D3DSURFACE_DESC *d)
{
    return level < m_levels ? m_surfaces[level]->GetDesc(d) : D3DERR_INVALIDCALL;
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
    return level < m_levels ? m_surfaces[level]->LockRect(lr, rect, flags) : D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE Texture::UnlockRect(UINT level)
{
    return level < m_levels ? m_surfaces[level]->UnlockRect() : D3DERR_INVALIDCALL;
}

CubeTexture::CubeTexture(UINT edge, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool)
{
    m_format = fmt;
    m_usage = usage;
    m_pool = pool;
    m_levels = (usage & D3DUSAGE_AUTOGENMIPMAP) ? 1 : LevelCount(levels, edge, edge);
    if (OnGpuPool(pool))
        m_img = CreateImage(fmt, VK_IMAGE_VIEW_TYPE_CUBE, edge, edge, 1, m_levels, 1, (usage & D3DUSAGE_RENDERTARGET) != 0,
                            (usage & D3DUSAGE_DEPTHSTENCIL) != 0);
    for (UINT f = 0; f < 6; ++f)
        for (UINT l = 0; l < m_levels; ++l)
            m_surfaces.push_back(new Surface(this, m_img, l, f, fmt, pool, usage, std::max(1u, edge >> l),
                                             std::max(1u, edge >> l), D3DMULTISAMPLE_NONE));
}

CubeTexture::~CubeTexture()
{
    for (Surface *s : m_surfaces)
        delete s;
}

HRESULT STDMETHODCALLTYPE CubeTexture::GetLevelDesc(UINT level, D3DSURFACE_DESC *d)
{
    return level < m_levels ? Face(0, level)->GetDesc(d) : D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE CubeTexture::GetCubeMapSurface(D3DCUBEMAP_FACES face, UINT level, IDirect3DSurface9 **pp)
{
    if (!pp || level >= m_levels || (UINT)face >= 6)
        return D3DERR_INVALIDCALL;
    *pp = Face(face, level);
    AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE CubeTexture::LockRect(D3DCUBEMAP_FACES face, UINT level, D3DLOCKED_RECT *lr, const RECT *rect, DWORD flags)
{
    return level < m_levels && (UINT)face < 6 ? Face(face, level)->LockRect(lr, rect, flags) : D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE CubeTexture::UnlockRect(D3DCUBEMAP_FACES face, UINT level)
{
    return level < m_levels && (UINT)face < 6 ? Face(face, level)->UnlockRect() : D3DERR_INVALIDCALL;
}

// volumes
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
    return DeviceOut(pp);
}
HRESULT STDMETHODCALLTYPE Volume::GetContainer(REFIID riid, void **pp)
{
    return m_parent->QueryInterface(riid, pp);
}
HRESULT STDMETHODCALLTYPE Volume::GetDesc(D3DVOLUME_DESC *d)
{
    if (!d)
        return D3DERR_INVALIDCALL;
    d->Format = m_parent->m_format;
    d->Type = D3DRTYPE_VOLUME;
    d->Usage = m_parent->m_usage;
    d->Pool = m_parent->m_pool;
    d->Width = m_w;
    d->Height = m_h;
    d->Depth = m_d;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Volume::LockBox(D3DLOCKED_BOX *lb, const D3DBOX *box, DWORD flags)
{
    DEVLOCK;
    if (!lb || m_locked)
        return D3DERR_INVALIDCALL;
    const D3DFORMAT f = m_parent->m_format;
    const uint32_t pitch = RowPitch(f, m_w), slice = pitch * RowCount(f, m_h);
    if (m_lockBuf.size() != (size_t)slice * m_d)
        m_lockBuf.assign((size_t)slice * m_d, 0);
    const FormatInfo &fi = GetFormat(f);
    m_lockBox = box ? *box : D3DBOX{ 0, 0, m_w, m_h, 0, m_d };
    m_lockBox.Right = std::min(m_lockBox.Right, m_w);
    m_lockBox.Bottom = std::min(m_lockBox.Bottom, m_h);
    m_lockBox.Back = std::min(m_lockBox.Back, m_d);
    const size_t off = (size_t)m_lockBox.Front * slice + (size_t)(m_lockBox.Top / fi.blockDim) * pitch +
                       (size_t)(m_lockBox.Left / fi.blockDim) * fi.bytesPerBlock;
    lb->RowPitch = (INT)pitch;
    lb->SlicePitch = (INT)slice;
    lb->pBits = m_lockBuf.data() + off;
    m_locked = true;
    m_lockReadOnly = (flags & D3DLOCK_READONLY) != 0;
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Volume::UnlockBox()
{
    DEVLOCK;
    if (!m_locked)
        return D3DERR_INVALIDCALL;
    m_locked = false;
    if (m_parent->m_img && !m_lockReadOnly && m_lockBox.Back > m_lockBox.Front)
    {
        // only the box that was locked goes up
        const D3DFORMAT f = m_parent->m_format;
        const FormatInfo &fi = GetFormat(f);
        const uint32_t pitch = RowPitch(f, m_w), slice = pitch * RowCount(f, m_h);
        const size_t off = (size_t)m_lockBox.Front * slice + (size_t)(m_lockBox.Top / fi.blockDim) * pitch +
                           (size_t)(m_lockBox.Left / fi.blockDim) * fi.bytesPerBlock;
        const RECT r = { (LONG)m_lockBox.Left, (LONG)m_lockBox.Top, (LONG)m_lockBox.Right, (LONG)m_lockBox.Bottom };
        g_device->UploadImage(*m_parent->m_img, m_level, 0, r, m_lockBox.Front, m_lockBox.Back - m_lockBox.Front,
                              m_lockBuf.data() + off, pitch, slice);
    }
    return D3D_OK;
}

VolumeTexture::VolumeTexture(UINT w, UINT h, UINT d, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool)
{
    m_format = fmt;
    m_usage = usage;
    m_pool = pool;
    m_levels = LevelCount(levels, w, h, d);
    if (OnGpuPool(pool))
        m_img = CreateImage(fmt, VK_IMAGE_VIEW_TYPE_3D, w, h, d, m_levels, 1, false, false);
    for (UINT l = 0; l < m_levels; ++l)
        m_volumes.push_back(new Volume(this, l, std::max(1u, w >> l), std::max(1u, h >> l), std::max(1u, d >> l)));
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
// vertex / index buffers
Buffer::Buffer(UINT size, DWORD usage, VkBufferUsageFlags vkUsage) : m_size(size), m_usage(usage), m_vkUsage(vkUsage)
{
    CreateBuffer(std::max<UINT>(size, 16), vkUsage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                 true, m_cur);
}

Buffer::~Buffer()
{
    std::vector<BufferAlloc> all = std::move(m_spare);
    all.push_back(m_cur);
    DeferDestroy(
        [all]() mutable {
            for (auto &b : all)
                DestroyBuffer(b);
        },
        std::max<uint64_t>(m_lastUse, 1));
}

void *Buffer::Lock(UINT offset, UINT size, DWORD flags)
{
    DEVLOCK;
    if (!m_cur.ptr)
        return nullptr;
    // (the last answer first: asking reads the clock, slow on some ARM systems, and most locks are of buffers long done)
    const bool busy = m_lastUse && m_lastUse > g_completed.load(std::memory_order_relaxed) && m_lastUse > PollCompleted();
    if (busy && !(flags & D3DLOCK_NOOVERWRITE) && !(flags & D3DLOCK_READONLY))
    {
        // the GPU may still read the current memory: continue in other memory (a spare the GPU has finished with,
        // else a new one); keep the old contents unless the whole buffer is being replaced
        BufferAlloc next;
        const uint64_t done = PollCompleted();
        for (size_t i = 0; i < m_spare.size(); ++i)
            if (m_spareUse[i] <= done)
            {
                next = m_spare[i];
                m_spare.erase(m_spare.begin() + i);
                m_spareUse.erase(m_spareUse.begin() + i);
                break;
            }
        if (!next.buf && !CreateBuffer(std::max<UINT>(m_size, 16),
                                       m_vkUsage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, next))
            return m_cur.ptr + offset;
        if (!(flags & D3DLOCK_DISCARD))
            memcpy(next.ptr, m_cur.ptr, m_size);
        m_spare.push_back(m_cur);
        m_spareUse.push_back(m_lastUse);
        m_cur = next;
        m_lastUse = 0;
        // a buffer renamed every frame keeps at most a few copies
        while (m_spare.size() > 4)
        {
            BufferAlloc old = m_spare.front();
            const uint64_t use = m_spareUse.front();
            m_spare.erase(m_spare.begin());
            m_spareUse.erase(m_spareUse.begin());
            DeferDestroy([old]() mutable { DestroyBuffer(old); }, std::max<uint64_t>(use, 1));
        }
    }
    else if (busy && (flags & D3DLOCK_READONLY))
        WaitCompleted(m_lastUse);
    return m_cur.ptr + offset;
}

HRESULT STDMETHODCALLTYPE VertexBuffer::Lock(UINT offset, UINT size, void **pp, DWORD flags)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = m_b.Lock(offset, size, flags);
    return *pp ? D3D_OK : D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE VertexBuffer::GetDesc(D3DVERTEXBUFFER_DESC *d)
{
    if (!d)
        return D3DERR_INVALIDCALL;
    d->Format = D3DFMT_VERTEXDATA;
    d->Type = D3DRTYPE_VERTEXBUFFER;
    d->Usage = m_b.m_usage;
    d->Pool = m_pool;
    d->Size = m_b.m_size;
    d->FVF = m_fvf;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE IndexBuffer::Lock(UINT offset, UINT size, void **pp, DWORD flags)
{
    if (!pp)
        return D3DERR_INVALIDCALL;
    *pp = m_b.Lock(offset, size, flags);
    return *pp ? D3D_OK : D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE IndexBuffer::GetDesc(D3DINDEXBUFFER_DESC *d)
{
    if (!d)
        return D3DERR_INVALIDCALL;
    d->Format = m_format;
    d->Type = D3DRTYPE_INDEXBUFFER;
    d->Usage = m_b.m_usage;
    d->Pool = m_pool;
    d->Size = m_b.m_size;
    return D3D_OK;
}

// ---------------------------------------------------------------------------------------------------------------------
// vertex declarations
VertexDecl::VertexDecl(const D3DVERTEXELEMENT9 *e)
{
    for (; e && e->Stream != 0xFF; ++e)
        m_elems.push_back(*e);
    m_hash = HashBytes(m_elems.data(), m_elems.size() * sizeof(D3DVERTEXELEMENT9));
}

HRESULT STDMETHODCALLTYPE VertexDecl::GetDevice(IDirect3DDevice9 **pp)
{
    return DeviceOut(pp);
}

HRESULT STDMETHODCALLTYPE VertexDecl::GetDeclaration(D3DVERTEXELEMENT9 *e, UINT *n)
{
    if (!n)
        return D3DERR_INVALIDCALL;
    const UINT count = (UINT)m_elems.size() + 1;
    if (e)
    {
        std::copy(m_elems.begin(), m_elems.end(), e);
        e[m_elems.size()] = D3DVERTEXELEMENT9{ 0xFF, 0, D3DDECLTYPE_UNUSED, 0, 0, 0 };
    }
    *n = count;
    return D3D_OK;
}

// ---------------------------------------------------------------------------------------------------------------------
// shaders
static size_t ShaderWords(const DWORD *fn)
{
    size_t i = 1;
    for (; i < 65536; )
    {
        const DWORD tok = fn[i];
        if (tok == 0x0000FFFF)
            return i + 1;
        if ((tok & 0xFFFF) == 0xFFFE)
            i += 1 + ((tok >> 16) & 0x7FFF);
        else
            i += 1 + ((tok >> 24) & 0xF);
    }
    return i;
}

Shader::Shader(const DWORD *fn)
{
    const size_t n = fn ? ShaderWords(fn) : 0;
    m_code.assign((const uint32_t *)fn, (const uint32_t *)fn + n);
    m_hash = HashBytes(m_code.data(), m_code.size() * 4);
    m_info = AnalyzeShader(m_code.data(), m_code.size());
}

Shader::~Shader()
{
    std::vector<VkShaderModule> mods;
    for (auto &kv : m_variants)
        if (kv.second->module)
            mods.push_back(kv.second->module);
    // workers may still hold a variant (they keep the shared_ptr); the modules go when the GPU is done
    DeferDestroy([mods]() {
        for (VkShaderModule m : mods)
            vkDestroyShaderModule(g_vk.dev, m, nullptr);
    });
}

static HRESULT GetFn(const Shader &s, void *data, UINT *size)
{
    if (!size)
        return D3DERR_INVALIDCALL;
    const UINT bytes = (UINT)(s.m_code.size() * 4);
    if (data)
        memcpy(data, s.m_code.data(), std::min(bytes, *size));
    *size = bytes;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE VertexShader::GetDevice(IDirect3DDevice9 **pp)
{
    return DeviceOut(pp);
}
HRESULT STDMETHODCALLTYPE VertexShader::GetFunction(void *data, UINT *size)
{
    return GetFn(m_s, data, size);
}
HRESULT STDMETHODCALLTYPE PixelShader::GetDevice(IDirect3DDevice9 **pp)
{
    return DeviceOut(pp);
}
HRESULT STDMETHODCALLTYPE PixelShader::GetFunction(void *data, UINT *size)
{
    return GetFn(m_s, data, size);
}

// ---------------------------------------------------------------------------------------------------------------------
// queries: event queries follow the submissions; occlusion queries count samples in the device's query pool
Query::Query(D3DQUERYTYPE t) : m_type(t) {}
Query::~Query()
{
    if (m_type == D3DQUERYTYPE_OCCLUSION && g_device)
    {
        DEVLOCK;
        g_device->QueryForget(this);
    }
}

HRESULT STDMETHODCALLTYPE Query::GetDevice(IDirect3DDevice9 **pp)
{
    return DeviceOut(pp);
}

DWORD STDMETHODCALLTYPE Query::GetDataSize()
{
    switch (m_type)
    {
    case D3DQUERYTYPE_EVENT:
    case D3DQUERYTYPE_TIMESTAMPDISJOINT: return sizeof(BOOL);
    case D3DQUERYTYPE_TIMESTAMP:
    case D3DQUERYTYPE_TIMESTAMPFREQ: return sizeof(UINT64);
    default: return sizeof(DWORD);
    }
}

HRESULT STDMETHODCALLTYPE Query::Issue(DWORD flags)
{
    DEVLOCK;
    if (m_type == D3DQUERYTYPE_OCCLUSION && (flags & D3DISSUE_BEGIN))
        g_device->QueryBegin(this);
    if (flags & D3DISSUE_END)
    {
        if (m_type == D3DQUERYTYPE_OCCLUSION)
            g_device->QueryEnd(this);
        if (m_type == D3DQUERYTYPE_TIMESTAMP)
            m_slot = g_device->WriteTimestamp();
        m_submission = g_device->RecordingSubmission();
        m_issued = true;
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Query::GetData(void *data, DWORD size, DWORD flags)
{
    DEVLOCK;
    if (!m_issued)
        return S_OK;
    if (g_deviceLost)
        return D3DERR_DEVICELOST; // never comes: the engine's spin on it must end
    // occlusion: while this issue is still on the GPU, the one before it when that has finished
    auto readPrev = [&]() -> bool {
        if (m_type != D3DQUERYTYPE_OCCLUSION || !m_prevValid || PollCompleted() < m_prevSubmission)
            return false;
        uint64_t samples = 0;
        if (!g_device->QueryResult(m_prevSlots, samples))
            return false;
        ++g_device->m_qPrevReads;
        if (data && size >= sizeof(DWORD))
            *(DWORD *)data = (DWORD)std::min<uint64_t>(samples, 0xFFFFFFFFu);
        return true;
    };
    {
        if (PollCompleted() < m_submission)
        {
            if (readPrev())
                return S_OK;
            // the engine spins on this (GPU sync): submit what is recorded so it can finish. Without
            // D3DGETDATA_FLUSH too: a driver submits sooner or later, and a spin on unsubmitted work never ends
            if (g_recording.load() == m_submission && ((flags & D3DGETDATA_FLUSH) || ++m_unflushedPolls > 16))
            {
                m_unflushedPolls = 0;
                if (m_type == D3DQUERYTYPE_OCCLUSION)
                    ++g_device->m_qFlushes;
                g_device->Flush(false);
            }
            if (m_type == D3DQUERYTYPE_OCCLUSION)
                ++g_device->m_qNotReady;
            return S_FALSE;
        }
    }
    if (m_type == D3DQUERYTYPE_EVENT)
    {
        if (data && size >= sizeof(BOOL))
            *(BOOL *)data = TRUE;
        return S_OK;
    }
    if (m_type == D3DQUERYTYPE_TIMESTAMPDISJOINT)
    {
        if (data && size >= sizeof(BOOL))
            *(BOOL *)data = FALSE;
        return S_OK;
    }
    if (m_type == D3DQUERYTYPE_TIMESTAMPFREQ)
    {
        if (data && size >= sizeof(UINT64))
            *(UINT64 *)data = g_device->TimestampFrequency();
        return S_OK;
    }
    if (m_type == D3DQUERYTYPE_TIMESTAMP)
    {
        uint64_t ticks = 0;
        if (!g_device->TimestampResult(m_slot, ticks))
            return S_FALSE;
        if (data && size >= sizeof(UINT64))
            *(UINT64 *)data = ticks;
        return S_OK;
    }
    uint64_t samples = 0;
    if (!g_device->QueryResult(m_slots, samples))
    {
        if (readPrev())
            return S_OK;
        ++g_device->m_qNotReady;
        return S_FALSE;
    }
    m_prevValid = false;
    ++g_device->m_qReads;
    if (data && size >= sizeof(DWORD))
        *(DWORD *)data = (DWORD)std::min<uint64_t>(samples, 0xFFFFFFFFu);
    return S_OK;
}
} // namespace bo1vk
