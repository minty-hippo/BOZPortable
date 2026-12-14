// BOZportable: the upscaler on DXVK's own Vulkan device (r_backend dxvk).
//
// With DXVK the game's Direct3D 9 already runs on Vulkan, so there is nothing to copy to another device: the scene is
// copied into a scene-sized texture, a compute pass (the same edge-adaptive upscale + sharpening as the presenter's
// FSR) writes a display-sized texture on DXVK's VkDevice and queue, and that is copied over the back buffer before
// the HUD is drawn. DXVK's interop interface (src/d3d9/d3d9_interfaces.h in DXVK 2.6) gives the Vulkan handles of the
// device and of those two textures; the textures are made through it so the output one can be a storage image.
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
    Target velocity, depth;
    bool zeroed = false;
#endif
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

bool Setup(IDirect3DDevice9 *dev)
{
    g.d3d = dev;
    if (FAILED(dev->QueryInterface(__uuidof(ID3D9VkInteropDevice), (void **)&g.interop)) || !g.interop)
        return false;
    VkInstance inst = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    g.interop->GetVulkanHandles(&inst, &phys, &g.device);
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

void WaitIdle()
{
    if (g.device && g.fence[0])
        vkWaitForFences(g.device, 2, g.fence, VK_TRUE, UINT64_MAX);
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
        const xess_result_t r = xessVKCreateContext(inst, phys, dev, &g.xess);
        if (r != XESS_RESULT_SUCCESS || !g.xess)
        {
            Com_PrintWarning(8, "DXVK upscaler: XeSS could not start on DXVK's Vulkan device (%d); using FSR\n", (int)r);
            g.xess = nullptr;
            g.xessFailed = true;
            return false;
        }
    }
    if (!g.velocity.tex)
    {
        // the zero motion vectors and depth XeSS is given
        if (!MakeTarget(g.velocity, inW, inH, D3DFMT_G16R16F, 0) || !MakeTarget(g.depth, inW, inH, D3DFMT_R32F, 0))
        {
            Com_PrintWarning(8, "DXVK upscaler: no XeSS input images; using FSR\n");
            g.xessFailed = true;
            return false;
        }
        g.d3d->ColorFill(g.velocity.surf, nullptr, 0);
        g.d3d->ColorFill(g.depth.surf, nullptr, 0);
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
#endif
} // namespace

bool R_DxvkUpscaleScene(IDirect3DDevice9 *dev, IDirect3DSurface9 *sceneSurf, const RECT *sceneRect,
                        IDirect3DSurface9 *backBuffer, unsigned int sceneW, unsigned int sceneH, unsigned int displayW,
                        unsigned int displayH, bool wantXess)
{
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
#ifdef BO1Z_HAS_XESS
        DestroyTarget(g.velocity);
        DestroyTarget(g.depth);
#endif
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
        VkDescriptorImageInfo src = { g.sampler, g.in.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorImageInfo dst = { VK_NULL_HANDLE, g.out.view, VK_IMAGE_LAYOUT_GENERAL };
        VkWriteDescriptorSet w[2] = {};
        w[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &src, nullptr, nullptr };
        w[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g.set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &dst, nullptr, nullptr };
        vkUpdateDescriptorSets(g.device, 2, w, 0, nullptr);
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
    const int f = g.frame++ & 1;
    vkWaitForFences(g.device, 1, &g.fence[f], VK_TRUE, UINT64_MAX);
    vkResetFences(g.device, 1, &g.fence[f]);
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
        VkImageMemoryBarrier aux[2] = {
            Barrier(g.velocity, g.velocity.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT),
            Barrier(g.depth, g.depth.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT),
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 2, aux);
        xess_vk_execute_params_t xp = {};
        xp.colorTexture = ViewInfo(g.in, g.in.format);
        xp.velocityTexture = ViewInfo(g.velocity, g.velocity.format);
        xp.depthTexture = ViewInfo(g.depth, g.depth.format);
        xp.outputTexture = ViewInfo(g.out, g.out.format);
        xp.exposureScale = 1.0f;
        xp.resetHistory = 1;
        xp.inputWidth = sceneW;
        xp.inputHeight = sceneH;
        done = xessVKExecute(g.xess, cmd, &xp) == XESS_RESULT_SUCCESS;
        VkImageMemoryBarrier auxBack[2] = {
            Barrier(g.velocity, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, g.velocity.layout, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT),
            Barrier(g.depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, g.depth.layout, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT),
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, auxBack);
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
    g.interop->LockSubmissionQueue();
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    const VkResult sr = vkQueueSubmit(g.queue, 1, &si, g.fence[f]);
    g.interop->ReleaseSubmissionQueue();
    if (sr != VK_SUCCESS)
        return false;

    // 3. the upscaled frame over the back buffer (DXVK again; its next submission follows ours on the queue)
    dev->StretchRect(g.out.surf, nullptr, backBuffer, nullptr, D3DTEXF_NONE);
    return true;
}

void R_DxvkUpscaleRelease()
{
    WaitIdle();
    DestroyTarget(g.in);
    DestroyTarget(g.out);
#ifdef BO1Z_HAS_XESS
    DestroyTarget(g.velocity);
    DestroyTarget(g.depth);
    g.xessReady = false;
    g.zeroed = false;
#endif
}

void R_DxvkUpscaleShutdown()
{
    if (g.device)
    {
        WaitIdle();
        DestroyTarget(g.in);
        DestroyTarget(g.out);
#ifdef BO1Z_HAS_XESS
        DestroyTarget(g.velocity);
        DestroyTarget(g.depth);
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
                        unsigned int, unsigned int, bool)
{
    return false;
}
void R_DxvkUpscaleRelease() {}
void R_DxvkUpscaleShutdown() {}

#endif
