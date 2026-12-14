// BOZportable: the upscaler on DXVK's own Vulkan device (r_backend dxvk).
//
// With DXVK the game's Direct3D 9 already runs on Vulkan, so there is nothing to copy to another device: the scene is
// copied into a scene-sized texture, a compute pass (the same edge-adaptive upscale + sharpening as the presenter's
// FSR) writes a display-sized texture on DXVK's VkDevice and queue, and that is copied over the back buffer before
// the HUD is drawn. DXVK's interop interface (src/d3d9/d3d9_interfaces.h in DXVK 2.6) gives the Vulkan handles of the
// device and of those two textures; the textures are made through it so the output one can be a storage image.
//
// XeSS (temporal): the scene is drawn with a different sub-pixel jitter each frame (r_scene.cpp), and XeSS gets the
// camera's motion vectors and the depth, worked out here from the scene's depth (the engine's INTZ copy) and this and the
// last frame's camera. Those two images are this file's own (DXVK's Direct3D 9 device has no extended storage formats:
// the R16G16 motion vectors are written through a 32-bit view).
#include "r_dxvk_upscale.h"

#ifdef _WIN32
#include <windows.h>
#endif

#if defined(_WIN32) && defined(BO1Z_HAS_VULKAN)

#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>
#include <d3d9.h>

#include "r_dvars.h"
#include "r_vulkan.h"
#include <qcommon/common.h>

#include <cmath>
#include <cstring>
#include <vector>
#ifdef BO1Z_HAS_XESS
#include <xess_vk.h>
#endif

// ---- DXVK's Direct3D 9 interop interfaces (DXVK 2.6, src/d3d9/d3d9_interfaces.h; zlib licence)
struct __declspec(uuid("3461a81b-ce41-485b-b6b5-fcf08ba6a6bd")) ID3D9VkInteropInterface : public IUnknown
{
    virtual void STDMETHODCALLTYPE GetInstanceHandle(VkInstance *pInstance) = 0;
    virtual void STDMETHODCALLTYPE GetPhysicalDeviceHandle(UINT Adapter, VkPhysicalDevice *pPhysicalDevice) = 0;
};
struct __declspec(uuid("d56344f5-8d35-46fd-806d-94c351b472c1")) ID3D9VkInteropTexture : public IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE GetVulkanImageInfo(VkImage *pHandle, VkImageLayout *pLayout, VkImageCreateInfo *pInfo) = 0;
};
struct D3D9VkExtImageDesc
{
    D3DRESOURCETYPE Type;
    UINT Width;
    UINT Height;
    UINT Depth;
    UINT MipLevels;
    DWORD Usage;
    D3DFORMAT Format;
    D3DPOOL Pool;
    D3DMULTISAMPLE_TYPE MultiSample;
    DWORD MultiSampleQuality;
    bool Discard;
    bool IsAttachmentOnly;
    bool IsLockable;
    VkImageUsageFlags ImageUsage;
};
struct __declspec(uuid("2eaa4b89-0107-4bdb-87f7-0f541c493ce0")) ID3D9VkInteropDevice : public IUnknown
{
    virtual void STDMETHODCALLTYPE GetVulkanHandles(VkInstance *pInstance, VkPhysicalDevice *pPhysDev, VkDevice *pDevice) = 0;
    virtual void STDMETHODCALLTYPE GetSubmissionQueue(VkQueue *pQueue, uint32_t *pQueueIndex, uint32_t *pQueueFamilyIndex) = 0;
    virtual void STDMETHODCALLTYPE TransitionTextureLayout(ID3D9VkInteropTexture *pTexture, const VkImageSubresourceRange *pSubresources,
                                                           VkImageLayout OldLayout, VkImageLayout NewLayout) = 0;
    virtual void STDMETHODCALLTYPE FlushRenderingCommands() = 0;
    virtual void STDMETHODCALLTYPE LockSubmissionQueue() = 0;
    virtual void STDMETHODCALLTYPE ReleaseSubmissionQueue() = 0;
    virtual void STDMETHODCALLTYPE LockDevice() = 0;
    virtual void STDMETHODCALLTYPE UnlockDevice() = 0;
    virtual bool STDMETHODCALLTYPE WaitForResource(IDirect3DResource9 *pResource, DWORD MapFlags) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateImage(const D3D9VkExtImageDesc *desc, IDirect3DResource9 **ppResult) = 0;
};

namespace
{
const char *kUpscaleGLSL = R"GLSL(
#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(push_constant) uniform Params { ivec2 inRes; ivec2 outRes; float sharpness; int pad; } p;
layout(set = 0, binding = 0) uniform sampler2D inColor;
layout(set = 0, binding = 1, rgba8) uniform writeonly image2D outColor;
float Luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (px.x >= p.outRes.x || px.y >= p.outRes.y) return;
    vec2 uv = (vec2(px) + 0.5) / vec2(p.outRes);
    vec2 t = 1.0 / vec2(p.inRes);
    vec3 c = texture(inColor, uv).rgb;
    vec3 n = texture(inColor, uv + vec2(0.0, -t.y)).rgb;
    vec3 s = texture(inColor, uv + vec2(0.0,  t.y)).rgb;
    vec3 w = texture(inColor, uv + vec2(-t.x, 0.0)).rgb;
    vec3 e = texture(inColor, uv + vec2( t.x, 0.0)).rgb;
    // edge-adaptive: along an edge, lean towards the neighbours that continue it
    float gx = abs(Luma(e) - Luma(w)), gy = abs(Luma(s) - Luma(n));
    float edge = clamp((gx + gy) * 2.0, 0.0, 1.0);
    vec3 dir = (gx > gy) ? 0.5 * (n + s) : 0.5 * (w + e);
    c = mix(c, mix(c, dir, 0.25), edge);
    // contrast-adaptive sharpening (RCAS-like)
    float mn = min(Luma(c), min(min(Luma(n), Luma(s)), min(Luma(w), Luma(e))));
    float mx = max(Luma(c), max(max(Luma(n), Luma(s)), max(Luma(w), Luma(e))));
    float wgt = -0.18 * p.sharpness * clamp(1.0 - (mx - mn), 0.0, 1.0);
    vec3 r = (c + (n + s + w + e) * wgt) / (1.0 + 4.0 * wgt);
    imageStore(outColor, px, vec4(clamp(r, 0.0, 1.0), 1.0));
}
)GLSL";

// camera motion vectors + depth for XeSS: each pixel's depth puts it back in the world (with this frame's jittered
// camera), the last frame's camera puts it on last frame's screen; the viewmodel (depth range [0, 1/64]) moves with the
// camera
const char *kMotionGLSL = R"GLSL(
#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(push_constant) uniform Params { mat4 toPrev; vec2 jitterNdc; ivec2 res; } p;
layout(set = 0, binding = 0) uniform sampler2D sceneDepth;
layout(set = 0, binding = 1, r32ui) uniform writeonly uimage2D outVelocity;
layout(set = 0, binding = 2, r32f) uniform writeonly image2D outDepth;
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (px.x >= p.res.x || px.y >= p.res.y) return;
    float d = texelFetch(sceneDepth, px, 0).r;
    imageStore(outDepth, px, vec4(isnan(d) ? 1.0 : clamp(d, 0.0, 1.0), 0.0, 0.0, 0.0));
    vec2 vel = vec2(0.0);
    const float kViewmodelFar = 1.0 / 64.0;
    if (d > kViewmodelFar) {
        float z = (d - kViewmodelFar) * (64.0 / 63.0);
        vec2 ndc = vec2((float(px.x) + 0.5) / float(p.res.x) * 2.0 - 1.0, 1.0 - (float(px.y) + 0.5) / float(p.res.y) * 2.0);
        vec4 prev = p.toPrev * vec4(ndc, z, 1.0);
        if (prev.w > 1e-6) {
            vec2 cur = ndc - p.jitterNdc;
            vel = (prev.xy / prev.w - cur) * vec2(0.5 * float(p.res.x), -0.5 * float(p.res.y));
        }
    }
    // never hand XeSS a non-finite or off-screen vector (it would poison its history)
    if (any(isnan(vel)) || any(isinf(vel)) || any(greaterThan(abs(vel), vec2(p.res))))
        vel = vec2(0.0);
    imageStore(outVelocity, px, uvec4(packHalf2x16(vel), 0u, 0u, 0u));
}
)GLSL";

// an image of this file's own on DXVK's device (not a Direct3D 9 resource)
struct OwnImage
{
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView sampleView = VK_NULL_HANDLE, storageView = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    UINT w = 0, h = 0;
};

struct Target
{
    IDirect3DTexture9 *tex = nullptr;
    IDirect3DSurface9 *surf = nullptr;
    VkImage image = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    UINT w = 0, h = 0;
};

struct State
{
    bool failed = false; // set up failed once: the plain stretch is used
    IDirect3DDevice9 *d3d = nullptr;
    ID3D9VkInteropDevice *interop = nullptr;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd[2] = {};
    VkFence fence[2] = {};
    bool inFlight[2] = {}; // submitted and not yet waited for
    int frame = 0;
    VkSampler sampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool descPool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    Target in, out;
#ifdef BO1Z_HAS_XESS
    // XeSS on DXVK's device: no motion vectors / depth yet (zero images, history reset each frame), as the
    // presenter's XeSS: a high-quality spatial upscale
    xess_context_handle_t xess = nullptr;
    bool xessFailed = false, xessReady = false;
    UINT xessInW = 0, xessInH = 0, xessOutW = 0, xessOutH = 0;
    OwnImage velocity, depth;
    // motion vectors
    bool mvFailed = false;
    VkSampler pointSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout mvSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout mvPipeLayout = VK_NULL_HANDLE;
    VkPipeline mvPipeline = VK_NULL_HANDLE;
    VkDescriptorPool mvPool = VK_NULL_HANDLE;
    VkDescriptorSet mvSet[2] = {}; // one per frame in flight
    // the INTZ texture's image each frame slot's set reads, and its view (DXVK gives that texture a new image almost
    // every frame: a slot's view is replaced once that slot's earlier frame is done)
    VkImage depthSrc[2] = {};
    VkImageView depthSrcView[2] = {};
    VkImageAspectFlags depthSrcAspects = 0;
    bool depthLogged = false;
    // the camera of the last temporal frame (unjittered view * projection), for the motion vectors
    // r_vk_xessDebug: the motion vectors / depth copied back now and then and summed up in the console
    VkBuffer dbgBuf = VK_NULL_HANDLE;
    VkDeviceMemory dbgMem = VK_NULL_HANDLE;
    VkDeviceSize dbgSize = 0;
    int dbgPendingFrame = -1; // the cmd buffer slot whose copy is waiting to be read
    UINT dbgW = 0, dbgH = 0;
    double prevViewProj[16] = {};
    float prevOrigin[3] = {};
    bool havePrev = false;
#endif
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    bool temporal = false; // the last upscale built its frame from earlier ones
} g;

void DestroyTarget(Target &t)
{
    if (t.view)
        vkDestroyImageView(g.device, t.view, nullptr);
    if (t.surf)
        t.surf->Release();
    if (t.tex)
        t.tex->Release();
    t = Target();
}

bool MakeTarget(Target &t, UINT w, UINT h, D3DFORMAT format, VkImageUsageFlags extraUsage)
{
    D3D9VkExtImageDesc desc = {};
    desc.Type = D3DRTYPE_TEXTURE;
    desc.Width = w;
    desc.Height = h;
    desc.Depth = 1;
    desc.MipLevels = 1;
    desc.Usage = D3DUSAGE_RENDERTARGET;
    desc.Format = format;
    desc.Pool = D3DPOOL_DEFAULT;
    desc.MultiSample = D3DMULTISAMPLE_NONE;
    desc.ImageUsage = extraUsage;
    IDirect3DResource9 *res = nullptr;
    if (FAILED(g.interop->CreateImage(&desc, &res)) || !res)
        return false;
    res->QueryInterface(__uuidof(IDirect3DTexture9), (void **)&t.tex);
    res->Release();
    if (!t.tex)
        return false;
    t.tex->GetSurfaceLevel(0, &t.surf);
    ID3D9VkInteropTexture *it = nullptr;
    t.tex->QueryInterface(__uuidof(ID3D9VkInteropTexture), (void **)&it);
    if (!it)
        return false;
    VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    it->GetVulkanImageInfo(&t.image, &t.layout, &info);
    it->Release();
    VkImageViewCreateInfo vci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vci.image = t.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = info.format;
    t.format = info.format;
    vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    if (vkCreateImageView(g.device, &vci, nullptr, &t.view) != VK_SUCCESS)
        return false;
    t.w = w;
    t.h = h;
    return true;
}

void WaitIdle();

// DXVK may give a texture a new Vulkan image (it should not, with its memory defragmentation off): the image and view
// follow; true when they changed (the descriptor sets that use them must be written again)
bool RefreshTarget(Target &t)
{
    if (!t.tex)
        return false;
    ID3D9VkInteropTexture *it = nullptr;
    t.tex->QueryInterface(__uuidof(ID3D9VkInteropTexture), (void **)&it);
    if (!it)
        return false;
    VkImage image = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    it->GetVulkanImageInfo(&image, &layout, &info);
    it->Release();
    t.layout = layout;
    if (image == t.image || !image)
        return false;
    WaitIdle(); // our earlier work that used the old view is done
    vkDestroyImageView(g.device, t.view, nullptr);
    VkImageViewCreateInfo vci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vci.image = image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = info.format;
    vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    t.view = VK_NULL_HANDLE;
    vkCreateImageView(g.device, &vci, nullptr, &t.view);
    t.image = image;
    Com_Printf(8, "DXVK upscaler: DXVK moved a %ux%u image; following it\n", t.w, t.h);
    return true;
}

void WriteUpscaleSet()
{
    VkDescriptorImageInfo src = { g.sampler, g.in.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorImageInfo dst = { VK_NULL_HANDLE, g.out.view, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w[2] = {};
    w[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &src, nullptr, nullptr };
    w[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g.set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &dst, nullptr, nullptr };
    vkUpdateDescriptorSets(g.device, 2, w, 0, nullptr);
}

bool Setup(IDirect3DDevice9 *dev)
{
    g.d3d = dev;
    if (FAILED(dev->QueryInterface(__uuidof(ID3D9VkInteropDevice), (void **)&g.interop)) || !g.interop)
        return false;
    VkInstance inst = VK_NULL_HANDLE;
    g.interop->GetVulkanHandles(&inst, &g.phys, &g.device);
    uint32_t queueIndex = 0;
    g.interop->GetSubmissionQueue(&g.queue, &queueIndex, &g.family);
    if (!g.device || !g.queue)
        return false;

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = g.family;
    if (vkCreateCommandPool(g.device, &cpci, nullptr, &g.pool) != VK_SUCCESS)
        return false;
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cbai.commandPool = g.pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 2;
    if (vkAllocateCommandBuffers(g.device, &cbai, g.cmd) != VK_SUCCESS)
        return false;
    for (VkFence &f : g.fence)
    {
        VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (vkCreateFence(g.device, &fci, nullptr, &f) != VK_SUCCESS)
            return false;
    }

    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(g.device, &sci, nullptr, &g.sampler) != VK_SUCCESS)
        return false;

    VkDescriptorSetLayoutBinding b[2] = {};
    b[0] = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    b[1] = { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dslci.bindingCount = 2;
    dslci.pBindings = b;
    if (vkCreateDescriptorSetLayout(g.device, &dslci, nullptr, &g.setLayout) != VK_SUCCESS)
        return false;
    VkPushConstantRange pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 24 };
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &g.setLayout;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(g.device, &plci, nullptr, &g.pipeLayout) != VK_SUCCESS)
        return false;

    std::vector<uint32_t> spirv;
    if (!R_Vk_CompileComputeGLSL(kUpscaleGLSL, "dxvk_upscale_comp", spirv))
        return false;
    VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    smci.codeSize = spirv.size() * sizeof(uint32_t);
    smci.pCode = spirv.data();
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(g.device, &smci, nullptr, &mod) != VK_SUCCESS)
        return false;
    VkComputePipelineCreateInfo cpi = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = mod;
    cpi.stage.pName = "main";
    cpi.layout = g.pipeLayout;
    const VkResult pr = vkCreateComputePipelines(g.device, VK_NULL_HANDLE, 1, &cpi, nullptr, &g.pipeline);
    vkDestroyShaderModule(g.device, mod, nullptr);
    if (pr != VK_SUCCESS)
        return false;

    VkDescriptorPoolSize sizes[2] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 }, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 } };
    VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    dpci.maxSets = 1;
    dpci.poolSizeCount = 2;
    dpci.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(g.device, &dpci, nullptr, &g.descPool) != VK_SUCCESS)
        return false;
    VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    dsai.descriptorPool = g.descPool;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &g.setLayout;
    if (vkAllocateDescriptorSets(g.device, &dsai, &g.set) != VK_SUCCESS)
        return false;
    Com_Printf(8, "DXVK upscaler: ready on DXVK's Vulkan device (queue family %u)\n", g.family);
    return true;
}

// our submitted work is done (a fence that was reset for the frame being recorded is not waited for)
void WaitIdle()
{
    if (!g.device)
        return;
    for (int i = 0; i < 2; ++i)
        if (g.fence[i] && g.inFlight[i])
        {
            vkWaitForFences(g.device, 1, &g.fence[i], VK_TRUE, UINT64_MAX);
            g.inFlight[i] = false;
        }
}

VkImageMemoryBarrier Barrier(const Target &t, VkImageLayout from, VkImageLayout to, VkAccessFlags srcAccess, VkAccessFlags dstAccess)
{
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = dstAccess;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = t.image;
    b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    return b;
}
#ifdef BO1Z_HAS_XESS
void DestroyOwn(OwnImage &t)
{
    if (t.sampleView)
        vkDestroyImageView(g.device, t.sampleView, nullptr);
    if (t.storageView)
        vkDestroyImageView(g.device, t.storageView, nullptr);
    if (t.image)
        vkDestroyImage(g.device, t.image, nullptr);
    if (t.memory)
        vkFreeMemory(g.device, t.memory, nullptr);
    t = OwnImage();
}

// format: what XeSS reads; storageFormat: the view the motion-vector pass writes (same size class)
bool MakeOwn(OwnImage &t, UINT w, UINT h, VkFormat format, VkFormat storageFormat)
{
    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.flags = format != storageFormat ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT : 0;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = { w, h, 1 };
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(g.device, &ici, nullptr, &t.image) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req = {};
    vkGetImageMemoryRequirements(g.device, t.image, &req);
    VkPhysicalDeviceMemoryProperties mp = {};
    vkGetPhysicalDeviceMemoryProperties(g.phys, &mp);
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount && type == UINT32_MAX; ++i)
        if ((req.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            type = i;
    for (uint32_t i = 0; i < mp.memoryTypeCount && type == UINT32_MAX; ++i)
        if (req.memoryTypeBits & (1u << i))
            type = i;
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = type;
    if (type == UINT32_MAX || vkAllocateMemory(g.device, &mai, nullptr, &t.memory) != VK_SUCCESS
        || vkBindImageMemory(g.device, t.image, t.memory, 0) != VK_SUCCESS)
        return false;
    VkImageViewCreateInfo vci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vci.image = t.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vci.format = format;
    if (vkCreateImageView(g.device, &vci, nullptr, &t.sampleView) != VK_SUCCESS)
        return false;
    vci.format = storageFormat;
    if (vkCreateImageView(g.device, &vci, nullptr, &t.storageView) != VK_SUCCESS)
        return false;
    t.format = format;
    t.w = w;
    t.h = h;
    t.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

VkImageMemoryBarrier OwnBarrier(OwnImage &t, VkImageLayout to, VkAccessFlags srcAccess, VkAccessFlags dstAccess)
{
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = dstAccess;
    b.oldLayout = t.layout;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = t.image;
    b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    t.layout = to;
    return b;
}

// the motion-vector pass's pipeline (once)
bool MotionSetup()
{
    if (g.mvPipeline)
        return true;
    if (g.mvFailed)
        return false;
    g.mvFailed = true;
    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(g.device, &sci, nullptr, &g.pointSampler) != VK_SUCCESS)
        return false;
    VkDescriptorSetLayoutBinding b[3] = {};
    b[0] = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    b[1] = { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    b[2] = { 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dslci.bindingCount = 3;
    dslci.pBindings = b;
    if (vkCreateDescriptorSetLayout(g.device, &dslci, nullptr, &g.mvSetLayout) != VK_SUCCESS)
        return false;
    VkPushConstantRange pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 80 };
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &g.mvSetLayout;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(g.device, &plci, nullptr, &g.mvPipeLayout) != VK_SUCCESS)
        return false;
    std::vector<uint32_t> spirv;
    if (!R_Vk_CompileComputeGLSL(kMotionGLSL, "dxvk_motion_comp", spirv))
        return false;
    VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    smci.codeSize = spirv.size() * sizeof(uint32_t);
    smci.pCode = spirv.data();
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(g.device, &smci, nullptr, &mod) != VK_SUCCESS)
        return false;
    VkComputePipelineCreateInfo cpi = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = mod;
    cpi.stage.pName = "main";
    cpi.layout = g.mvPipeLayout;
    const VkResult pr = vkCreateComputePipelines(g.device, VK_NULL_HANDLE, 1, &cpi, nullptr, &g.mvPipeline);
    vkDestroyShaderModule(g.device, mod, nullptr);
    if (pr != VK_SUCCESS)
        return false;
    VkDescriptorPoolSize sizes[2] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 }, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4 } };
    VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    dpci.maxSets = 2;
    dpci.poolSizeCount = 2;
    dpci.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(g.device, &dpci, nullptr, &g.mvPool) != VK_SUCCESS)
        return false;
    VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    const VkDescriptorSetLayout layouts[2] = { g.mvSetLayout, g.mvSetLayout };
    dsai.descriptorPool = g.mvPool;
    dsai.descriptorSetCount = 2;
    dsai.pSetLayouts = layouts;
    if (vkAllocateDescriptorSets(g.device, &dsai, g.mvSet) != VK_SUCCESS)
        return false;
    g.mvFailed = false;
    return true;
}

void MotionShutdown()
{
    for (int i = 0; i < 2; ++i)
    {
        if (g.depthSrcView[i])
            vkDestroyImageView(g.device, g.depthSrcView[i], nullptr);
        g.depthSrcView[i] = VK_NULL_HANDLE;
        g.depthSrc[i] = VK_NULL_HANDLE;
    }
    if (g.mvPool) vkDestroyDescriptorPool(g.device, g.mvPool, nullptr);
    if (g.mvPipeline) vkDestroyPipeline(g.device, g.mvPipeline, nullptr);
    if (g.mvPipeLayout) vkDestroyPipelineLayout(g.device, g.mvPipeLayout, nullptr);
    if (g.mvSetLayout) vkDestroyDescriptorSetLayout(g.device, g.mvSetLayout, nullptr);
    if (g.pointSampler) vkDestroySampler(g.device, g.pointSampler, nullptr);
    g.mvPool = VK_NULL_HANDLE;
    g.mvPipeline = VK_NULL_HANDLE;
    g.mvPipeLayout = VK_NULL_HANDLE;
    g.mvSetLayout = VK_NULL_HANDLE;
    g.pointSampler = VK_NULL_HANDLE;
    g.mvSet[0] = g.mvSet[1] = VK_NULL_HANDLE;
}

// the scene's depth (the INTZ texture) as a sampled depth view for the set; its current image / layout
bool MotionDepthSource(IDirect3DBaseTexture9 *tex, int f, VkImage &image, VkImageLayout &layout)
{
    ID3D9VkInteropTexture *it = nullptr;
    if (!tex || FAILED(tex->QueryInterface(__uuidof(ID3D9VkInteropTexture), (void **)&it)) || !it)
        return false;
    VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    it->GetVulkanImageInfo(&image, &layout, &info);
    it->Release();
    if (!image)
        return false;
    if (image != g.depthSrc[f])
    {
        // slot f's frame before last is done (its fence was waited for): its view can go
        if (g.depthSrcView[f])
            vkDestroyImageView(g.device, g.depthSrcView[f], nullptr);
        g.depthSrcView[f] = VK_NULL_HANDLE;
        g.depthSrc[f] = VK_NULL_HANDLE;
        const bool stencil = info.format == VK_FORMAT_D24_UNORM_S8_UINT || info.format == VK_FORMAT_D32_SFLOAT_S8_UINT
                          || info.format == VK_FORMAT_D16_UNORM_S8_UINT;
        g.depthSrcAspects = VK_IMAGE_ASPECT_DEPTH_BIT | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        VkImageViewCreateInfo vci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vci.image = image;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = info.format;
        vci.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
        if (vkCreateImageView(g.device, &vci, nullptr, &g.depthSrcView[f]) != VK_SUCCESS)
        {
            g.depthSrcView[f] = VK_NULL_HANDLE;
            return false;
        }
        g.depthSrc[f] = image;
        if (!g.depthLogged)
        {
            g.depthLogged = true;
            Com_Printf(8, "DXVK upscaler: motion vectors from the scene depth (%ux%u, Vulkan format %d)\n", info.extent.width,
                       info.extent.height, (int)info.format);
        }
    }
    VkDescriptorImageInfo src = { g.pointSampler, g.depthSrcView[f], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorImageInfo vel = { VK_NULL_HANDLE, g.velocity.storageView, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo dep = { VK_NULL_HANDLE, g.depth.storageView, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w[3] = {};
    w[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g.mvSet[f], 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &src, nullptr, nullptr };
    w[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g.mvSet[f], 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &vel, nullptr, nullptr };
    w[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g.mvSet[f], 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &dep, nullptr, nullptr };
    vkUpdateDescriptorSets(g.device, 3, w, 0, nullptr);
    return true;
}

// r_vk_xessDebug: a host-visible buffer for the motion vectors + depth
bool DebugBuffer(UINT w, UINT h)
{
    const VkDeviceSize size = (VkDeviceSize)w * h * 8;
    if (g.dbgBuf && g.dbgSize == size)
        return true;
    if (g.dbgBuf) vkDestroyBuffer(g.device, g.dbgBuf, nullptr);
    if (g.dbgMem) vkFreeMemory(g.device, g.dbgMem, nullptr);
    g.dbgBuf = VK_NULL_HANDLE;
    g.dbgMem = VK_NULL_HANDLE;
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = size;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(g.device, &bci, nullptr, &g.dbgBuf) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req = {};
    vkGetBufferMemoryRequirements(g.device, g.dbgBuf, &req);
    VkPhysicalDeviceMemoryProperties mp = {};
    vkGetPhysicalDeviceMemoryProperties(g.phys, &mp);
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount && type == UINT32_MAX; ++i)
        if ((req.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want)
            type = i;
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = type;
    if (type == UINT32_MAX || vkAllocateMemory(g.device, &mai, nullptr, &g.dbgMem) != VK_SUCCESS
        || vkBindBufferMemory(g.device, g.dbgBuf, g.dbgMem, 0) != VK_SUCCESS)
        return false;
    g.dbgSize = size;
    g.dbgW = w;
    g.dbgH = h;
    return true;
}

float HalfToFloat(uint16_t h)
{
    const uint32_t sign = (h >> 15) & 1, exp = (h >> 10) & 31, man = h & 1023;
    float v = exp == 0 ? ldexpf((float)man, -24) : exp == 31 ? (man ? NAN : INFINITY) : ldexpf((float)(man | 1024), (int)exp - 25);
    return sign ? -v : v;
}

// the copy made a frame ago (its fence waited on): the motion vectors' and depth's spread
void DebugReport()
{
    void *p = nullptr;
    if (vkMapMemory(g.device, g.dbgMem, 0, g.dbgSize, 0, &p) != VK_SUCCESS)
        return;
    const uint32_t *vel = (const uint32_t *)p;
    const float *dep = (const float *)((const uint8_t *)p + (size_t)g.dbgW * g.dbgH * 4);
    const size_t n = (size_t)g.dbgW * g.dbgH;
    double sum = 0.0, maxLen = 0.0, dmin = 1e9, dmax = -1e9;
    size_t bad = 0, moving = 0, viewmodel = 0;
    for (size_t i = 0; i < n; ++i)
    {
        const float vx = HalfToFloat((uint16_t)(vel[i] & 0xffff)), vy = HalfToFloat((uint16_t)(vel[i] >> 16));
        if (!std::isfinite(vx) || !std::isfinite(vy))
        {
            ++bad;
            continue;
        }
        const double len = sqrt((double)vx * vx + (double)vy * vy);
        sum += len;
        if (len > maxLen) maxLen = len;
        if (len > 0.25) ++moving;
        const float d = dep[i];
        if (d < dmin) dmin = d;
        if (d > dmax) dmax = d;
        if (d <= 1.0f / 64.0f) ++viewmodel;
    }
    const size_t c = (size_t)(g.dbgH / 2) * g.dbgW + g.dbgW / 2;
    Com_Printf(8, "DXVK upscaler debug: motion mean %.3f max %.2f px, %.1f%% moving, %zu bad; depth %.5f..%.5f, "
                  "%.1f%% viewmodel; centre v=(%.3f,%.3f) d=%.6f\n",
               sum / (double)(n ? n : 1), maxLen, 100.0 * moving / (double)(n ? n : 1), bad, dmin, dmax,
               100.0 * viewmodel / (double)(n ? n : 1), HalfToFloat((uint16_t)(vel[c] & 0xffff)),
               HalfToFloat((uint16_t)(vel[c] >> 16)), dep[c]);
    vkUnmapMemory(g.device, g.dbgMem);
}

void Mul44(const double *a, const double *b, double *out)
{
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
        {
            double v = 0.0;
            for (int k = 0; k < 4; ++k)
                v += a[r * 4 + k] * b[k * 4 + c];
            out[r * 4 + c] = v;
        }
}

bool Inverse44(const double *m, double *out)
{
    double a[4][8];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 8; ++c)
            a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r ? 1.0 : 0.0);
    for (int c = 0; c < 4; ++c)
    {
        int piv = c;
        for (int r = c + 1; r < 4; ++r)
            if (fabs(a[r][c]) > fabs(a[piv][c]))
                piv = r;
        if (fabs(a[piv][c]) < 1e-30)
            return false;
        if (piv != c)
            for (int k = 0; k < 8; ++k)
            {
                const double t = a[c][k];
                a[c][k] = a[piv][k];
                a[piv][k] = t;
            }
        const double d = a[c][c];
        for (int k = 0; k < 8; ++k)
            a[c][k] /= d;
        for (int r = 0; r < 4; ++r)
            if (r != c)
            {
                const double f = a[r][c];
                for (int k = 0; k < 8; ++k)
                    a[r][k] -= f * a[c][k];
            }
    }
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            out[r * 4 + c] = a[r][c + 4];
    return true;
}

// XeSS on DXVK's device, for this input / output size; false: use the FSR pass
bool XessPrepare(UINT inW, UINT inH, UINT outW, UINT outH)
{
    if (g.xessFailed)
        return false;
    if (!g.xess)
    {
        VkInstance inst = VK_NULL_HANDLE;
        VkPhysicalDevice phys = VK_NULL_HANDLE;
        VkDevice dev = VK_NULL_HANDLE;
        g.interop->GetVulkanHandles(&inst, &phys, &dev);
        // what XeSS asks of the device (DXVK made it for Direct3D 9, not for XeSS): logged for diagnosis
        {
            uint32_t n = 0;
            const char *const *exts = nullptr;
            if (xessVKGetRequiredDeviceExtensions(inst, phys, &n, &exts) == XESS_RESULT_SUCCESS)
                for (uint32_t i = 0; i < n; ++i)
                    Com_Printf(8, "DXVK upscaler: XeSS wants device extension %s\n", exts[i]);
            void *feat = nullptr;
            if (xessVKGetRequiredDeviceFeatures(inst, phys, &feat) == XESS_RESULT_SUCCESS && feat)
            {
                for (const VkBaseInStructure *f = (const VkBaseInStructure *)feat; f; f = f->pNext)
                {
                    Com_Printf(8, "DXVK upscaler: XeSS wants features struct sType %d\n", (int)f->sType);
                    if (f->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2)
                    {
                        const VkBool32 *b = (const VkBool32 *)&((const VkPhysicalDeviceFeatures2 *)f)->features;
                        for (size_t k = 0; k < sizeof(VkPhysicalDeviceFeatures) / sizeof(VkBool32); ++k)
                            if (b[k])
                                Com_Printf(8, "DXVK upscaler: XeSS wants core feature #%zu\n", k);
                    }
                    else
                    {
                        // feature structs: sType, pNext, then VkBool32s
                        const VkBool32 *b = (const VkBool32 *)((const uint8_t *)f + sizeof(VkBaseInStructure));
                        for (size_t k = 0; k < 64 && (b[k] == 0 || b[k] == 1); ++k)
                            if (b[k])
                                Com_Printf(8, "DXVK upscaler: XeSS wants sType %d feature #%zu\n", (int)f->sType, k);
                    }
                }
            }
        }
        const xess_result_t r = xessVKCreateContext(inst, phys, dev, &g.xess);
        if (r != XESS_RESULT_SUCCESS || !g.xess)
        {
            Com_PrintWarning(8, "DXVK upscaler: XeSS could not start on DXVK's Vulkan device (%d); using FSR\n", (int)r);
            g.xess = nullptr;
            g.xessFailed = true;
            return false;
        }
    }
    if (!g.velocity.image || g.velocity.w != inW || g.velocity.h != inH)
    {
        // the motion vectors and depth XeSS is given (written by the motion-vector pass, or cleared)
        WaitIdle();
        DestroyOwn(g.velocity);
        DestroyOwn(g.depth);
        if (!MakeOwn(g.velocity, inW, inH, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R32_UINT)
            || !MakeOwn(g.depth, inW, inH, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_SFLOAT))
        {
            DestroyOwn(g.velocity);
            DestroyOwn(g.depth);
            Com_PrintWarning(8, "DXVK upscaler: no XeSS input images; using FSR\n");
            g.xessFailed = true;
            return false;
        }
        g.havePrev = false;
    }
    if (!g.xessReady || g.xessInW != inW || g.xessInH != inH || g.xessOutW != outW || g.xessOutH != outH)
    {
        WaitIdle();
        xess_vk_init_params_t xip = {};
        xip.outputResolution = { outW, outH };
        const float ratio = (float)outW / (float)inW;
        xip.qualitySetting = ratio <= 1.01f ? XESS_QUALITY_SETTING_AA
                           : ratio < 1.5f   ? XESS_QUALITY_SETTING_ULTRA_QUALITY
                           : ratio < 1.7f   ? XESS_QUALITY_SETTING_QUALITY
                           : ratio < 2.0f   ? XESS_QUALITY_SETTING_BALANCED
                           : ratio < 3.0f   ? XESS_QUALITY_SETTING_PERFORMANCE
                                            : XESS_QUALITY_SETTING_ULTRA_PERFORMANCE;
        xip.initFlags = XESS_INIT_FLAG_LDR_INPUT_COLOR | XESS_INIT_FLAG_ENABLE_AUTOEXPOSURE;
        xessVKBuildPipelines(g.xess, VK_NULL_HANDLE, true, xip.initFlags);
        const xess_result_t r = xessVKInit(g.xess, &xip);
        g.xessReady = r == XESS_RESULT_SUCCESS;
        Com_Printf(8, "DXVK upscaler: XeSS %ux%u -> %ux%u: %s (%d)\n", inW, inH, outW, outH, g.xessReady ? "ready" : "failed",
                   (int)r);
        if (!g.xessReady)
        {
            g.xessFailed = true;
            return false;
        }
        g.xessInW = inW;
        g.xessInH = inH;
        g.xessOutW = outW;
        g.xessOutH = outH;
    }
    return true;
}

xess_vk_image_view_info ViewInfo(const Target &t, VkFormat format)
{
    xess_vk_image_view_info v = {};
    v.imageView = t.view;
    v.image = t.image;
    v.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    v.format = format;
    v.width = t.w;
    v.height = t.h;
    return v;
}

xess_vk_image_view_info ViewInfo(const OwnImage &t)
{
    xess_vk_image_view_info v = {};
    v.imageView = t.sampleView;
    v.image = t.image;
    v.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    v.format = t.format;
    v.width = t.w;
    v.height = t.h;
    return v;
}
#endif
} // namespace

bool R_DxvkUpscaleScene(IDirect3DDevice9 *dev, IDirect3DSurface9 *sceneSurf, const RECT *sceneRect,
                        IDirect3DSurface9 *backBuffer, unsigned int sceneW, unsigned int sceneH, unsigned int displayW,
                        unsigned int displayH, bool wantXess, const R_DxvkTemporalInput *temporal)
{
    g.temporal = false;
    if (g.failed)
        return false;
    if (!g.interop || g.d3d != dev)
    {
        R_DxvkUpscaleShutdown();
        if (!Setup(dev))
        {
            Com_PrintWarning(8, "DXVK upscaler: not available (no DXVK interop / Vulkan setup failed); using a plain stretch\n");
            R_DxvkUpscaleShutdown();
            g.failed = true;
            return false;
        }
    }
    if (g.in.w != sceneW || g.in.h != sceneH || g.out.w != displayW || g.out.h != displayH)
    {
        WaitIdle();
        DestroyTarget(g.in);
        DestroyTarget(g.out);
        D3DSURFACE_DESC bbDesc = {};
        backBuffer->GetDesc(&bbDesc);
        // the output is RGBA (a storage image every GPU can write); the copy to the back buffer converts
        if (!MakeTarget(g.in, sceneW, sceneH, bbDesc.Format, 0)
            || !MakeTarget(g.out, displayW, displayH, D3DFMT_A8B8G8R8, VK_IMAGE_USAGE_STORAGE_BIT))
        {
            Com_PrintWarning(8, "DXVK upscaler: could not make its %ux%u -> %ux%u images; using a plain stretch\n", sceneW, sceneH,
                             displayW, displayH);
            DestroyTarget(g.in);
            DestroyTarget(g.out);
            g.failed = true;
            return false;
        }
        WriteUpscaleSet();
        Com_Printf(8, "DXVK upscaler: %ux%u -> %ux%u\n", sceneW, sceneH, displayW, displayH);
    }

    // 1. the scene into the input image (Direct3D 9, i.e. DXVK's own commands; resolves multisampling)
    if (FAILED(dev->StretchRect(sceneSurf, sceneRect, g.in.surf, nullptr, D3DTEXF_NONE)))
        return false;

    // 2. the upscale on DXVK's queue, after everything DXVK has recorded so far
#ifdef BO1Z_HAS_XESS
    const bool useXess = wantXess && XessPrepare(sceneW, sceneH, displayW, displayH);
#else
    (void)wantXess;
#endif
    const int exper = r_vk_xessExperiment ? r_vk_xessExperiment->current.integer : 0;
    if (exper & 8)
        WaitIdle();
    const int f = g.frame++ & 1;
    if (g.inFlight[f])
        vkWaitForFences(g.device, 1, &g.fence[f], VK_TRUE, UINT64_MAX);
    g.inFlight[f] = false;
#ifdef BO1Z_HAS_XESS
    if (g.dbgPendingFrame == f)
    {
        g.dbgPendingFrame = -1;
        DebugReport();
    }
#endif
    // the images' current Vulkan handles and layouts (DXVK owns them)
    if (RefreshTarget(g.in) | RefreshTarget(g.out))
        WriteUpscaleSet();
    VkCommandBuffer cmd = g.cmd[f];
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    VkImageMemoryBarrier pre[2] = {
        Barrier(g.in, g.in.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT),
        Barrier(g.out, g.out.layout, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_WRITE_BIT),
    };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 2, pre);
    bool done = false;
#ifdef BO1Z_HAS_XESS
    if (useXess)
    {
        // this frame's camera: the motion vectors (temporal) or none (a single-frame upscale)
        // the temporal pass needs device features DXVK does not turn on by itself (bo1z_vklayer.dll adds them)
        static int s_layer = -1;
        if (s_layer < 0)
        {
            char v[16] = {};
            s_layer = GetEnvironmentVariableA("BO1Z_VKLAYER_XESS", v, sizeof(v)) && !strcmp(v, "1") ? 1 : 0;
            Com_Printf(8, "DXVK upscaler: XeSS temporal upscale %s\n",
                       s_layer ? "available (bo1z_vklayer gave DXVK's device XeSS's features)"
                               : "not available (DXVK's device lacks XeSS's features: bo1z_vklayer.dll missing or the GPU "
                                 "lacks them); single-frame XeSS");
        }
        bool useMotion = s_layer == 1 && temporal && temporal->depth && MotionSetup();
        if (exper & 32)
        {
            g.temporal = useMotion; // keep the jitter going
            useMotion = false;
        }
        const bool zeroMotion = (exper & 4) != 0;
        VkImage depthImage = VK_NULL_HANDLE;
        VkImageLayout depthLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        useMotion = useMotion && MotionDepthSource(temporal->depth, f, depthImage, depthLayout);
        float toPrev[16] = {};
        float jitterNdc[2] = {}, jitterPx[2] = {};
        bool reset = true;
        if (useMotion)
        {
            double view[16], proj[16], projUnj[16], vpJit[16], vpUnj[16], invJit[16], toPrevD[16];
            for (int i = 0; i < 16; ++i)
            {
                view[i] = temporal->viewMatrix[i];
                proj[i] = projUnj[i] = temporal->projectionMatrix[i];
            }
            projUnj[2 * 4 + 0] = projUnj[2 * 4 + 1] = 0.0; // the jitter
            Mul44(view, proj, vpJit);
            Mul44(view, projUnj, vpUnj);
            // the camera's position: the view matrix's translation undone (rows 0-2 hold the axes)
            float origin[3];
            for (int c = 0; c < 3; ++c)
                origin[c] = (float)-(view[12] * view[c * 4 + 0] + view[13] * view[c * 4 + 1] + view[14] * view[c * 4 + 2]);
            const float dx = origin[0] - g.prevOrigin[0], dy = origin[1] - g.prevOrigin[1], dz = origin[2] - g.prevOrigin[2];
            const bool cut = !g.havePrev || temporal->reset || dx * dx + dy * dy + dz * dz > 256.0f * 256.0f;
            if (Inverse44(vpJit, invJit))
            {
                Mul44(invJit, cut ? vpUnj : g.prevViewProj, toPrevD);
                for (int i = 0; i < 16; ++i)
                    toPrev[i] = (float)toPrevD[i]; // row-major here = the transposed (column) matrix GLSL multiplies
                reset = cut;
            }
            else
                useMotion = false;
            memcpy(g.prevViewProj, vpUnj, sizeof(vpUnj));
            memcpy(g.prevOrigin, origin, sizeof(origin));
            g.havePrev = true;
            jitterNdc[0] = (float)proj[2 * 4 + 0];
            jitterNdc[1] = (float)proj[2 * 4 + 1];
            const int flip = r_vk_xessJitterFlip ? r_vk_xessJitterFlip->current.integer : 0;
            jitterPx[0] = jitterNdc[0] * 0.5f * (float)sceneW * ((flip & 1) ? -1.0f : 1.0f);
            jitterPx[1] = -jitterNdc[1] * 0.5f * (float)sceneH * ((flip & 2) ? -1.0f : 1.0f);
        }
        if (!useMotion)
            g.havePrev = false;

        VkImageMemoryBarrier toGeneral[2] = {
            OwnBarrier(g.velocity, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT),
            OwnBarrier(g.depth, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT),
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 2, toGeneral);
        if (useMotion && !zeroMotion)
        {
            VkImageMemoryBarrier db = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
            db.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            db.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            db.oldLayout = depthLayout;
            db.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            db.srcQueueFamilyIndex = db.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            db.image = depthImage;
            db.subresourceRange = { g.depthSrcAspects, 0, 1, 0, 1 };
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &db);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.mvPipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.mvPipeLayout, 0, 1, &g.mvSet[f], 0, nullptr);
            struct { float toPrev[16]; float jitterNdc[2]; int res[2]; } pc = {};
            memcpy(pc.toPrev, toPrev, sizeof(toPrev));
            pc.jitterNdc[0] = jitterNdc[0];
            pc.jitterNdc[1] = jitterNdc[1];
            pc.res[0] = (int)sceneW;
            pc.res[1] = (int)sceneH;
            vkCmdPushConstants(cmd, g.mvPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdDispatch(cmd, (sceneW + 7) / 8, (sceneH + 7) / 8, 1);
            db.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
            db.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
            db.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            db.newLayout = depthLayout;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &db);
        }
        else
        {
            const VkClearColorValue zero = {};
            const VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            vkCmdClearColorImage(cmd, g.velocity.image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
            vkCmdClearColorImage(cmd, g.depth.image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
        }
        static int s_dbgCounter;
        if (useMotion && r_vk_xessDebug && r_vk_xessDebug->current.enabled && ++s_dbgCounter % 120 == 0 && g.dbgPendingFrame < 0
            && DebugBuffer(sceneW, sceneH))
        {
            VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
            mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
            VkBufferImageCopy bic = {};
            bic.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            bic.imageExtent = { sceneW, sceneH, 1 };
            vkCmdCopyImageToBuffer(cmd, g.velocity.image, VK_IMAGE_LAYOUT_GENERAL, g.dbgBuf, 1, &bic);
            bic.bufferOffset = (VkDeviceSize)sceneW * sceneH * 4;
            vkCmdCopyImageToBuffer(cmd, g.depth.image, VK_IMAGE_LAYOUT_GENERAL, g.dbgBuf, 1, &bic);
            mb.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
            g.dbgPendingFrame = f;
            Com_Printf(8, "DXVK upscaler debug: jitter (%.3f, %.3f) px, reset %d\n", jitterPx[0], jitterPx[1], reset ? 1 : 0);
        }
        VkImageMemoryBarrier toRead[2] = {
            OwnBarrier(g.velocity, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT),
            OwnBarrier(g.depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT),
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 2, toRead);

        xess_vk_execute_params_t xp = {};
        xp.colorTexture = ViewInfo(g.in, g.in.format);
        xp.velocityTexture = ViewInfo(g.velocity);
        xp.depthTexture = ViewInfo(g.depth);
        xp.outputTexture = ViewInfo(g.out, g.out.format);
        xp.exposureScale = 1.0f;
        xp.jitterOffsetX = useMotion ? jitterPx[0] : 0.0f;
        xp.jitterOffsetY = useMotion ? jitterPx[1] : 0.0f;
        xp.resetHistory = useMotion && !(exper & 2) ? (reset ? 1u : 0u) : 1u;
        xp.inputWidth = sceneW;
        xp.inputHeight = sceneH;
        done = xessVKExecute(g.xess, cmd, &xp) == XESS_RESULT_SUCCESS;
        g.temporal = done && (useMotion || ((exper & 32) && g.temporal));
        if (!done)
        {
            Com_PrintWarning(8, "DXVK upscaler: XeSS failed to run; using FSR\n");
            g.xessFailed = true;
        }
    }
#endif
    if (!done)
    {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.pipeLayout, 0, 1, &g.set, 0, nullptr);
        struct { int inRes[2]; int outRes[2]; float sharpness; int pad; } pc = {
            { (int)sceneW, (int)sceneH }, { (int)displayW, (int)displayH }, r_vk_sharpness ? r_vk_sharpness->current.value : 0.5f, 0
        };
        vkCmdPushConstants(cmd, g.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, (displayW + 7) / 8, (displayH + 7) / 8, 1);
    }
    // back to the layouts DXVK keeps them in
    VkImageMemoryBarrier post[2] = {
        Barrier(g.in, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, g.in.layout, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT),
        Barrier(g.out, VK_IMAGE_LAYOUT_GENERAL, g.out.layout, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT),
    };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, post);
    vkEndCommandBuffer(cmd);

    g.interop->FlushRenderingCommands(); // DXVK submits the copy above first
    vkResetFences(g.device, 1, &g.fence[f]);
    g.interop->LockSubmissionQueue();
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    const VkResult sr = vkQueueSubmit(g.queue, 1, &si, g.fence[f]);
    g.interop->ReleaseSubmissionQueue();
    g.inFlight[f] = sr == VK_SUCCESS;
    if (sr != VK_SUCCESS)
        return false;

    // 3. the upscaled frame over the back buffer (DXVK again; its next submission follows ours on the queue)
    dev->StretchRect(g.out.surf, nullptr, backBuffer, nullptr, D3DTEXF_NONE);
    return true;
}

bool R_DxvkUpscaleIsTemporal()
{
    return g.temporal;
}

void R_DxvkUpscaleRelease()
{
    WaitIdle();
    DestroyTarget(g.in);
    DestroyTarget(g.out);
#ifdef BO1Z_HAS_XESS
    DestroyOwn(g.velocity);
    DestroyOwn(g.depth);
    for (int i = 0; i < 2; ++i)
    {
        if (g.depthSrcView[i])
            vkDestroyImageView(g.device, g.depthSrcView[i], nullptr);
        g.depthSrcView[i] = VK_NULL_HANDLE;
        g.depthSrc[i] = VK_NULL_HANDLE; // the INTZ texture is made again after a reset
    }
    g.xessReady = false;
    g.havePrev = false;
    g.dbgPendingFrame = -1;
#endif
    g.temporal = false;
}

void R_DxvkUpscaleShutdown()
{
    if (g.device)
    {
        WaitIdle();
        DestroyTarget(g.in);
        DestroyTarget(g.out);
#ifdef BO1Z_HAS_XESS
        DestroyOwn(g.velocity);
        DestroyOwn(g.depth);
        MotionShutdown();
        if (g.dbgBuf) vkDestroyBuffer(g.device, g.dbgBuf, nullptr);
        if (g.dbgMem) vkFreeMemory(g.device, g.dbgMem, nullptr);
        if (g.xess)
            xessDestroyContext(g.xess);
#endif
        if (g.descPool) vkDestroyDescriptorPool(g.device, g.descPool, nullptr);
        if (g.pipeline) vkDestroyPipeline(g.device, g.pipeline, nullptr);
        if (g.pipeLayout) vkDestroyPipelineLayout(g.device, g.pipeLayout, nullptr);
        if (g.setLayout) vkDestroyDescriptorSetLayout(g.device, g.setLayout, nullptr);
        if (g.sampler) vkDestroySampler(g.device, g.sampler, nullptr);
        for (VkFence f : g.fence)
            if (f) vkDestroyFence(g.device, f, nullptr);
        if (g.pool) vkDestroyCommandPool(g.device, g.pool, nullptr);
    }
    if (g.interop)
        g.interop->Release();
    const bool failed = g.failed;
    g = State();
    g.failed = failed;
}

#else

bool R_DxvkUpscaleScene(IDirect3DDevice9 *, IDirect3DSurface9 *, const RECT *, IDirect3DSurface9 *, unsigned int, unsigned int,
                        unsigned int, unsigned int, bool, const R_DxvkTemporalInput *)
{
    return false;
}
bool R_DxvkUpscaleIsTemporal()
{
    return false;
}
void R_DxvkUpscaleRelease() {}
void R_DxvkUpscaleShutdown() {}

#endif
