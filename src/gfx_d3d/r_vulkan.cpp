#include "r_vulkan.h"
#include "r_vulkan_sm3.h"
#include "r_dvars.h"
#include <qcommon/common.h>

#ifdef BO1Z_HAS_VULKAN

#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>
#include <shaderc/shaderc.hpp>
#ifdef BO1Z_HAS_XESS
#include <xess_vk.h>
#endif
#include <d3d9.h>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    constexpr int kMaxFramesInFlight = 2;

    struct VkState
    {
        bool initialized = false;
        HWND hwnd = nullptr;
        int width = 0;
        int height = 0;
        char deviceName[256] = "None";

        VkInstance instance = VK_NULL_HANDLE;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        uint32_t graphicsFamily = UINT32_MAX;
        uint32_t presentFamily = UINT32_MAX;
        VkQueue graphicsQueue = VK_NULL_HANDLE;
        VkQueue presentQueue = VK_NULL_HANDLE;

        VkSwapchainKHR swapchain = VK_NULL_HANDLE;
        VkFormat swapchainFormat = VK_FORMAT_B8G8R8A8_UNORM;
        VkExtent2D swapchainExtent = {};
        bool swapchainVsync = true;
        std::vector<VkImage> swapchainImages;
        std::vector<VkImageView> swapchainImageViews;

        VkRenderPass renderPass = VK_NULL_HANDLE;
        std::vector<VkFramebuffer> framebuffers;

        VkDescriptorSetLayout defaultDescLayout = VK_NULL_HANDLE;
        VkPipelineLayout defaultPipelineLayout = VK_NULL_HANDLE;
        VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
        VkSampler linearSampler = VK_NULL_HANDLE;
        R_Vk_Image fallbackWhite = {};
        std::unordered_map<uint64_t, VkPipeline> pipelineCache;
        std::unordered_map<const void *, uint64_t> vsCache;
        std::unordered_map<const void *, uint64_t> psCache;
        std::unordered_map<const void *, R_Vk_Buffer> mirroredBuffers;
        uint64_t boundVS = 0;
        uint64_t boundPS = 0;
        uint64_t frameDraws = 0;
        uint64_t presentedFrames = 0;

        // Present bridge resources (D3D9 backbuffer -> Vulkan image -> VkSwapchainKHR)
        IDirect3DTexture9 *d3dSharedTex = nullptr;
        IDirect3DSurface9 *d3dSharedSurf = nullptr;
        IDirect3DSurface9 *d3dSysMemSurf = nullptr;
        // BOZportable: a second copy target, so the CPU reads the previous frame while the GPU copies this one
        // (GetRenderTargetData waits for the GPU: reading the frame just drawn stalled every frame)
        IDirect3DTexture9 *d3dSharedTex2 = nullptr;
        IDirect3DSurface9 *d3dSharedSurf2 = nullptr;
        bool d3dPrevCopyValid = false;
        int d3dCopyIndex = 0;
        IDirect3DTexture9 *d3d3dTex = nullptr;
        IDirect3DSurface9 *d3d3dSurf = nullptr;
        int d3d3dW = 0;
        int d3d3dH = 0;
        R_Vk_Image presentSrcImg = {};
        R_Vk_Buffer presentStaging[kMaxFramesInFlight] = {};
        void *presentMapped[kMaxFramesInFlight] = {};
        int presentW = 0;
        int presentH = 0;

        // FSR compute & Intel XeSS upscaling state
        VkDescriptorSetLayout fsrDescLayout = VK_NULL_HANDLE;
        VkPipelineLayout fsrPipelineLayout = VK_NULL_HANDLE;
        VkPipeline fsrComputePipeline = VK_NULL_HANDLE;
        VkDescriptorSet fsrDescSets[kMaxFramesInFlight] = {};
        R_Vk_Image upscaleOutImg = {};
        R_Vk_Image depthFallbackImg = {};
        R_Vk_Buffer fsrParamsUbo[kMaxFramesInFlight] = {};
        void *fsrParamsMapped[kMaxFramesInFlight] = {};
        int upscaleW = 0;
        int upscaleH = 0;
        bool upscaleImgsCleared = false;
        float dynScale = 1.0f;
        float emaFrameMs = 16.67f;
        int64_t lastPresentTick = 0;
        int64_t qpcFreq = 0;
#ifdef BO1Z_HAS_XESS
        xess_context_handle_t xessCtx = nullptr;
        bool xessReady = false;
        int xessMode = -1;
        int xessW = 0;
        int xessH = 0;
#endif

        // Motion-vector & Temporal AA compute pipeline
        VkDescriptorSetLayout motionDescLayout = VK_NULL_HANDLE;
        VkPipelineLayout motionPipelineLayout = VK_NULL_HANDLE;
        VkPipeline motionComputePipeline = VK_NULL_HANDLE;
        R_Vk_Image motionVectorImage = {};
        R_Vk_Buffer motionParamsUbo = {};

        VkCommandPool commandPool = VK_NULL_HANDLE;
        std::vector<VkCommandBuffer> commandBuffers;

        std::vector<VkSemaphore> imageAvailable;
        std::vector<VkSemaphore> renderFinished;
        std::vector<VkFence> inFlight;
        uint32_t currentFrame = 0;
    };

    VkState g_vk;

    uint32_t FindMemoryType(uint32_t typeFilter, VkMemoryPropertyFlags properties)
    {
        VkPhysicalDeviceMemoryProperties memProps = {};
        vkGetPhysicalDeviceMemoryProperties(g_vk.physicalDevice, &memProps);
        for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i)
        {
            if ((typeFilter & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & properties) == properties)
                return i;
        }
        return UINT32_MAX;
    }

    VkCommandBuffer BeginOneShotCommands()
    {
        VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandPool = g_vk.commandPool;
        ai.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        if (vkAllocateCommandBuffers(g_vk.device, &ai, &cmd) != VK_SUCCESS)
            return VK_NULL_HANDLE;
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &bi);
        return cmd;
    }

    void EndOneShotCommands(VkCommandBuffer cmd)
    {
        vkEndCommandBuffer(cmd);
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        vkQueueSubmit(g_vk.graphicsQueue, 1, &si, VK_NULL_HANDLE);
        vkQueueWaitIdle(g_vk.graphicsQueue);
        vkFreeCommandBuffers(g_vk.device, g_vk.commandPool, 1, &cmd);
    }

    bool FindQueueFamilies(VkPhysicalDevice dev, VkSurfaceKHR surface, uint32_t &outGraphics, uint32_t &outPresent)
    {
        uint32_t count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &count, families.data());

        outGraphics = UINT32_MAX;
        outPresent = UINT32_MAX;
        for (uint32_t i = 0; i < count; ++i)
        {
            if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
                outGraphics = i;
            VkBool32 presentSupport = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(dev, i, surface, &presentSupport);
            if (presentSupport)
                outPresent = i;
            if (outGraphics != UINT32_MAX && outPresent != UINT32_MAX)
                return true;
        }
        return false;
    }

    bool CheckDeviceSwapchainSupport(VkPhysicalDevice dev, VkSurfaceKHR surface)
    {
        uint32_t extCount = 0;
        vkEnumerateDeviceExtensionProperties(dev, nullptr, &extCount, nullptr);
        std::vector<VkExtensionProperties> exts(extCount);
        vkEnumerateDeviceExtensionProperties(dev, nullptr, &extCount, exts.data());
        bool hasSwapchain = false;
        for (const auto &e : exts)
        {
            if (std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0)
            {
                hasSwapchain = true;
                break;
            }
        }
        if (!hasSwapchain)
            return false;

        uint32_t fmtCount = 0, modeCount = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(dev, surface, &fmtCount, nullptr);
        vkGetPhysicalDeviceSurfacePresentModesKHR(dev, surface, &modeCount, nullptr);
        return fmtCount > 0 && modeCount > 0;
    }

    void DestroySwapchainResources()
    {
        for (VkFramebuffer fb : g_vk.framebuffers)
            if (fb != VK_NULL_HANDLE)
                vkDestroyFramebuffer(g_vk.device, fb, nullptr);
        g_vk.framebuffers.clear();

        if (g_vk.renderPass != VK_NULL_HANDLE)
        {
            vkDestroyRenderPass(g_vk.device, g_vk.renderPass, nullptr);
            g_vk.renderPass = VK_NULL_HANDLE;
        }

        for (VkImageView iv : g_vk.swapchainImageViews)
            if (iv != VK_NULL_HANDLE)
                vkDestroyImageView(g_vk.device, iv, nullptr);
        g_vk.swapchainImageViews.clear();
        g_vk.swapchainImages.clear();

        if (g_vk.swapchain != VK_NULL_HANDLE)
        {
            vkDestroySwapchainKHR(g_vk.device, g_vk.swapchain, nullptr);
            g_vk.swapchain = VK_NULL_HANDLE;
        }
    }

    bool CreateSwapchainResources(int width, int height)
    {
        VkSurfaceCapabilitiesKHR caps = {};
        if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.physicalDevice, g_vk.surface, &caps) != VK_SUCCESS)
            return false;

        uint32_t fmtCount = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.physicalDevice, g_vk.surface, &fmtCount, nullptr);
        std::vector<VkSurfaceFormatKHR> formats(fmtCount);
        vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.physicalDevice, g_vk.surface, &fmtCount, formats.data());

        VkSurfaceFormatKHR chosenFmt = formats[0];
        for (const auto &f : formats)
        {
            if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            {
                chosenFmt = f;
                break;
            }
        }

        uint32_t modeCount = 0;
        vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.physicalDevice, g_vk.surface, &modeCount, nullptr);
        std::vector<VkPresentModeKHR> modes(modeCount);
        vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.physicalDevice, g_vk.surface, &modeCount, modes.data());

        VkPresentModeKHR chosenMode = VK_PRESENT_MODE_FIFO_KHR;
        const bool vsync = !r_vsync || r_vsync->current.enabled;
        g_vk.swapchainVsync = vsync;
        if (!vsync)
        {
            for (VkPresentModeKHR m : modes)
            {
                if (m == VK_PRESENT_MODE_MAILBOX_KHR || m == VK_PRESENT_MODE_IMMEDIATE_KHR)
                {
                    chosenMode = m;
                    break;
                }
            }
        }
        else if (r_vk_lowLatency && r_vk_lowLatency->current.enabled)
        {
            // vsync without a queue of finished frames waiting for their turn: no tearing, a frame less of latency
            for (VkPresentModeKHR m : modes)
                if (m == VK_PRESENT_MODE_MAILBOX_KHR)
                    chosenMode = m;
        }

        VkExtent2D extent = caps.currentExtent;
        if (extent.width == UINT32_MAX)
        {
            extent.width = std::clamp(static_cast<uint32_t>(width > 0 ? width : 1280),
                                      caps.minImageExtent.width, caps.maxImageExtent.width);
            extent.height = std::clamp(static_cast<uint32_t>(height > 0 ? height : 720),
                                       caps.minImageExtent.height, caps.maxImageExtent.height);
        }
        if (extent.width == 0 || extent.height == 0)
            return false;

        uint32_t imageCount = caps.minImageCount + 1;
        if (caps.maxImageCount > 0 && imageCount > caps.maxImageCount)
            imageCount = caps.maxImageCount;

        VkSwapchainCreateInfoKHR sci = {};
        sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        sci.surface = g_vk.surface;
        sci.minImageCount = imageCount;
        sci.imageFormat = chosenFmt.format;
        sci.imageColorSpace = chosenFmt.colorSpace;
        sci.imageExtent = extent;
        sci.imageArrayLayers = 1;
        sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        uint32_t qFamilies[2] = { g_vk.graphicsFamily, g_vk.presentFamily };
        if (g_vk.graphicsFamily != g_vk.presentFamily)
        {
            sci.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
            sci.queueFamilyIndexCount = 2;
            sci.pQueueFamilyIndices = qFamilies;
        }
        else
        {
            sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        }
        sci.preTransform = caps.currentTransform;
        sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        sci.presentMode = chosenMode;
        sci.clipped = VK_TRUE;

        if (vkCreateSwapchainKHR(g_vk.device, &sci, nullptr, &g_vk.swapchain) != VK_SUCCESS)
            return false;

        g_vk.swapchainFormat = chosenFmt.format;
        g_vk.swapchainExtent = extent;
        g_vk.width = static_cast<int>(extent.width);
        g_vk.height = static_cast<int>(extent.height);

        uint32_t actualCount = 0;
        vkGetSwapchainImagesKHR(g_vk.device, g_vk.swapchain, &actualCount, nullptr);
        g_vk.swapchainImages.resize(actualCount);
        vkGetSwapchainImagesKHR(g_vk.device, g_vk.swapchain, &actualCount, g_vk.swapchainImages.data());

        g_vk.swapchainImageViews.resize(actualCount, VK_NULL_HANDLE);
        for (uint32_t i = 0; i < actualCount; ++i)
        {
            VkImageViewCreateInfo ivci = {};
            ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            ivci.image = g_vk.swapchainImages[i];
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = g_vk.swapchainFormat;
            ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            ivci.subresourceRange.levelCount = 1;
            ivci.subresourceRange.layerCount = 1;
            if (vkCreateImageView(g_vk.device, &ivci, nullptr, &g_vk.swapchainImageViews[i]) != VK_SUCCESS)
                return false;
        }

        VkAttachmentDescription colorAtt = {};
        colorAtt.format = g_vk.swapchainFormat;
        colorAtt.samples = VK_SAMPLE_COUNT_1_BIT;
        colorAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        colorAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        colorAtt.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        colorAtt.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        colorAtt.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        colorAtt.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

        VkAttachmentReference colorRef = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
        VkSubpassDescription subpass = {};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colorRef;

        VkSubpassDependency dep = {};
        dep.srcSubpass = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass = 0;
        dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        VkRenderPassCreateInfo rpci = {};
        rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rpci.attachmentCount = 1;
        rpci.pAttachments = &colorAtt;
        rpci.subpassCount = 1;
        rpci.pSubpasses = &subpass;
        rpci.dependencyCount = 1;
        rpci.pDependencies = &dep;
        if (vkCreateRenderPass(g_vk.device, &rpci, nullptr, &g_vk.renderPass) != VK_SUCCESS)
            return false;

        g_vk.framebuffers.resize(actualCount, VK_NULL_HANDLE);
        for (uint32_t i = 0; i < actualCount; ++i)
        {
            VkFramebufferCreateInfo fbci = {};
            fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            fbci.renderPass = g_vk.renderPass;
            fbci.attachmentCount = 1;
            fbci.pAttachments = &g_vk.swapchainImageViews[i];
            fbci.width = extent.width;
            fbci.height = extent.height;
            fbci.layers = 1;
            if (vkCreateFramebuffer(g_vk.device, &fbci, nullptr, &g_vk.framebuffers[i]) != VK_SUCCESS)
                return false;
        }
        return true;
    }

    bool CreateDefaultLayouts()
    {
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        VkDescriptorSetLayoutBinding ubo = {};
        ubo.binding = 0;
        ubo.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        ubo.descriptorCount = 1;
        ubo.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        bindings.push_back(ubo);

        for (uint32_t s = 0; s < 16; ++s)
        {
            VkDescriptorSetLayoutBinding smp = {};
            smp.binding = 1 + s;
            smp.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            smp.descriptorCount = 1;
            smp.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;
            bindings.push_back(smp);
        }

        VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        dslci.bindingCount = static_cast<uint32_t>(bindings.size());
        dslci.pBindings = bindings.data();
        if (vkCreateDescriptorSetLayout(g_vk.device, &dslci, nullptr, &g_vk.defaultDescLayout) != VK_SUCCESS)
            return false;

        VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &g_vk.defaultDescLayout;
        if (vkCreatePipelineLayout(g_vk.device, &plci, nullptr, &g_vk.defaultPipelineLayout) != VK_SUCCESS)
            return false;

        VkDescriptorPoolSize poolSizes[] = {
            { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 512 },
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2048 },
            { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 64 },
        };
        VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        dpci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        dpci.maxSets = 512;
        dpci.poolSizeCount = 3;
        dpci.pPoolSizes = poolSizes;
        if (vkCreateDescriptorPool(g_vk.device, &dpci, nullptr, &g_vk.descriptorPool) != VK_SUCCESS)
            return false;

        VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        sci.magFilter = VK_FILTER_LINEAR;
        sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sci.maxLod = 16.0f;
        return vkCreateSampler(g_vk.device, &sci, nullptr, &g_vk.linearSampler) == VK_SUCCESS;
    }

    bool InitMotionVectorCompute()
    {
        static const char *kMotionCompGLSL = R"GLSL(
#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(set = 0, binding = 0) uniform MotionUBO {
    mat4 invCurrViewProj;
    mat4 prevViewProj;
    ivec2 resolution;
    vec2 jitterDelta;
} ubo;
layout(set = 0, binding = 1, rg16f) uniform writeonly image2D outVelocity;
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (px.x >= ubo.resolution.x || px.y >= ubo.resolution.y) return;
    vec2 uv = (vec2(px) + 0.5) / vec2(ubo.resolution);
    vec4 ndc = vec4(uv * 2.0 - 1.0, 0.5, 1.0);
    vec4 world = ubo.invCurrViewProj * ndc;
    world /= max(abs(world.w), 1e-5);
    vec4 prevClip = ubo.prevViewProj * world;
    vec2 prevUv = (prevClip.xy / max(abs(prevClip.w), 1e-5)) * 0.5 + 0.5;
    vec2 vel = (prevUv - uv) - ubo.jitterDelta;
    imageStore(outVelocity, px, vec4(vel, 0.0, 0.0));
}
)GLSL";
        std::vector<uint32_t> spirv;
        if (!R_Vk_CompileComputeGLSL(kMotionCompGLSL, "motion_vectors_comp", spirv))
            return false;

        VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        smci.codeSize = spirv.size() * sizeof(uint32_t);
        smci.pCode = spirv.data();
        VkShaderModule csMod = VK_NULL_HANDLE;
        if (vkCreateShaderModule(g_vk.device, &smci, nullptr, &csMod) != VK_SUCCESS)
            return false;

        VkDescriptorSetLayoutBinding b[2] = {};
        b[0] = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
        b[1] = { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
        VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        dslci.bindingCount = 2;
        dslci.pBindings = b;
        if (vkCreateDescriptorSetLayout(g_vk.device, &dslci, nullptr, &g_vk.motionDescLayout) != VK_SUCCESS)
        {
            vkDestroyShaderModule(g_vk.device, csMod, nullptr);
            return false;
        }

        VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &g_vk.motionDescLayout;
        if (vkCreatePipelineLayout(g_vk.device, &plci, nullptr, &g_vk.motionPipelineLayout) != VK_SUCCESS)
        {
            vkDestroyShaderModule(g_vk.device, csMod, nullptr);
            return false;
        }

        VkComputePipelineCreateInfo cpci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpci.stage.module = csMod;
        cpci.stage.pName = "main";
        cpci.layout = g_vk.motionPipelineLayout;
        const VkResult res = vkCreateComputePipelines(g_vk.device, VK_NULL_HANDLE, 1, &cpci, nullptr, &g_vk.motionComputePipeline);
        vkDestroyShaderModule(g_vk.device, csMod, nullptr);
        return res == VK_SUCCESS;
    }

    bool InitFsrCompute()
    {
        // AMD FidelityFX-inspired EASU/RCAS Vulkan compute shader for spatial upscaling & Native AA sharpening.
        static const char *kFsrCompGLSL = R"GLSL(
#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(set = 0, binding = 0) uniform FsrUBO {
    ivec2 inRes;
    ivec2 outRes;
    float sharpness;
    int mode;
    vec2 pad;
} ubo;
layout(set = 0, binding = 1) uniform sampler2D inColor;
layout(set = 0, binding = 2, rgba8) uniform writeonly image2D outColor;

float Luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

vec3 SampleEASU(vec2 uv, vec2 texel) {
    // 5-tap edge-adaptive directional interpolation when upscaling from inRes -> outRes
    vec3 c  = texture(inColor, uv).rgb;
    vec3 n  = texture(inColor, uv + vec2(0.0, -texel.y)).rgb;
    vec3 s  = texture(inColor, uv + vec2(0.0,  texel.y)).rgb;
    vec3 w  = texture(inColor, uv + vec2(-texel.x, 0.0)).rgb;
    vec3 e  = texture(inColor, uv + vec2( texel.x, 0.0)).rgb;
    float gx = abs(Luma(e) - Luma(w));
    float gy = abs(Luma(s) - Luma(n));
    float edge = clamp((gx + gy) * 2.0, 0.0, 1.0);
    vec3 dir = (gx > gy) ? 0.5 * (n + s) : 0.5 * (w + e);
    return mix(c, mix(c, dir, 0.25), edge);
}

void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (px.x >= ubo.outRes.x || px.y >= ubo.outRes.y) return;
    vec2 uv = (vec2(px) + 0.5) / vec2(ubo.outRes);
    vec2 texel = 1.0 / vec2(ubo.inRes);
    bool isUpscale = (ubo.mode == 5) && (ubo.inRes.x < ubo.outRes.x || ubo.inRes.y < ubo.outRes.y);
    vec3 c = isUpscale ? SampleEASU(uv, texel) : texture(inColor, uv).rgb;
    vec3 n = texture(inColor, uv + vec2(0.0, -texel.y)).rgb;
    vec3 s = texture(inColor, uv + vec2(0.0,  texel.y)).rgb;
    vec3 w = texture(inColor, uv + vec2(-texel.x, 0.0)).rgb;
    vec3 e = texture(inColor, uv + vec2( texel.x, 0.0)).rgb;

    float minL = min(Luma(c), min(min(Luma(n), Luma(s)), min(Luma(w), Luma(e))));
    float maxL = max(Luma(c), max(max(Luma(n), Luma(s)), max(Luma(w), Luma(e))));
    float contrast = clamp(1.0 - (maxL - minL), 0.0, 1.0);
    float weight = -0.18 * ubo.sharpness * contrast;
    vec3 sharpened = (c + (n + s + w + e) * weight) / (1.0 + 4.0 * weight);
    imageStore(outColor, px, vec4(clamp(sharpened, 0.0, 1.0), 1.0));
}
)GLSL";
        std::vector<uint32_t> spirv;
        if (!R_Vk_CompileComputeGLSL(kFsrCompGLSL, "fsr_rcas_comp", spirv))
            return false;

        VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        smci.codeSize = spirv.size() * sizeof(uint32_t);
        smci.pCode = spirv.data();
        VkShaderModule csMod = VK_NULL_HANDLE;
        if (vkCreateShaderModule(g_vk.device, &smci, nullptr, &csMod) != VK_SUCCESS)
            return false;

        VkDescriptorSetLayoutBinding b[3] = {};
        b[0] = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
        b[1] = { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
        b[2] = { 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
        VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        dslci.bindingCount = 3;
        dslci.pBindings = b;
        if (vkCreateDescriptorSetLayout(g_vk.device, &dslci, nullptr, &g_vk.fsrDescLayout) != VK_SUCCESS)
        {
            vkDestroyShaderModule(g_vk.device, csMod, nullptr);
            return false;
        }

        VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &g_vk.fsrDescLayout;
        if (vkCreatePipelineLayout(g_vk.device, &plci, nullptr, &g_vk.fsrPipelineLayout) != VK_SUCCESS)
        {
            vkDestroyShaderModule(g_vk.device, csMod, nullptr);
            return false;
        }

        VkComputePipelineCreateInfo cpci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpci.stage.module = csMod;
        cpci.stage.pName = "main";
        cpci.layout = g_vk.fsrPipelineLayout;
        const VkResult res = vkCreateComputePipelines(g_vk.device, VK_NULL_HANDLE, 1, &cpci, nullptr, &g_vk.fsrComputePipeline);
        vkDestroyShaderModule(g_vk.device, csMod, nullptr);
        return res == VK_SUCCESS;
    }
}

bool R_Vk_IsEnabled()
{
    // the D3D9 + Vulkan presenter mode (r_backend vulkan) is retired: R_RetireBackends turns it into native. This file
    // still holds the GLSL compiler the upscalers use (R_Vk_CompileComputeGLSL)
    return false;
}

bool R_Vk_IsInitialized()
{
    return g_vk.initialized;
}

const char *R_Vk_GetDeviceName()
{
    return g_vk.deviceName;
}

bool R_Vk_Init(HWND hwnd, int width, int height)
{
    if (g_vk.initialized)
        return true;
    if (!hwnd)
        return false;

    g_vk.hwnd = hwnd;

    VkApplicationInfo appInfo = {};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "BO1Zombies";
    appInfo.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    appInfo.pEngineName = "BOZportable";
    appInfo.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    appInfo.apiVersion = VK_API_VERSION_1_2;

    std::vector<const char *> instanceExts = {
        VK_KHR_SURFACE_EXTENSION_NAME,
        VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
    };
#ifdef BO1Z_HAS_XESS
    {
        uint32_t xInstCount = 0;
        const char *const *xInstExts = nullptr;
        uint32_t xMinApi = 0;
        if (xessVKGetRequiredInstanceExtensions(&xInstCount, &xInstExts, &xMinApi) == XESS_RESULT_SUCCESS)
        {
            if (xMinApi > appInfo.apiVersion)
                appInfo.apiVersion = xMinApi;
            uint32_t availCount = 0;
            vkEnumerateInstanceExtensionProperties(nullptr, &availCount, nullptr);
            std::vector<VkExtensionProperties> avail(availCount);
            if (availCount > 0)
                vkEnumerateInstanceExtensionProperties(nullptr, &availCount, avail.data());
            for (uint32_t i = 0; i < xInstCount; ++i)
            {
                const char *ext = xInstExts[i];
                bool supported = false;
                for (const auto &p : avail)
                {
                    if (std::strcmp(p.extensionName, ext) == 0) { supported = true; break; }
                }
                bool dup = false;
                for (const char *e : instanceExts)
                {
                    if (std::strcmp(e, ext) == 0) { dup = true; break; }
                }
                if (supported && !dup)
                    instanceExts.push_back(ext);
            }
        }
    }
#endif
    VkInstanceCreateInfo ici = {};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &appInfo;
    ici.enabledExtensionCount = static_cast<uint32_t>(instanceExts.size());
    ici.ppEnabledExtensionNames = instanceExts.data();

    if (vkCreateInstance(&ici, nullptr, &g_vk.instance) != VK_SUCCESS)
    {
        Com_Printf(8, "Vulkan: vkCreateInstance failed\n");
        R_Vk_Shutdown();
        return false;
    }

    VkWin32SurfaceCreateInfoKHR wsci = {};
    wsci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    wsci.hinstance = GetModuleHandleW(nullptr);
    wsci.hwnd = hwnd;
    if (vkCreateWin32SurfaceKHR(g_vk.instance, &wsci, nullptr, &g_vk.surface) != VK_SUCCESS)
    {
        Com_Printf(8, "Vulkan: vkCreateWin32SurfaceKHR failed\n");
        R_Vk_Shutdown();
        return false;
    }

    uint32_t gpuCount = 0;
    vkEnumeratePhysicalDevices(g_vk.instance, &gpuCount, nullptr);
    if (gpuCount == 0)
    {
        Com_Printf(8, "Vulkan: no physical GPUs found\n");
        R_Vk_Shutdown();
        return false;
    }
    std::vector<VkPhysicalDevice> gpus(gpuCount);
    vkEnumeratePhysicalDevices(g_vk.instance, &gpuCount, gpus.data());

    int bestScore = -1;
    for (VkPhysicalDevice dev : gpus)
    {
        uint32_t gf = UINT32_MAX, pf = UINT32_MAX;
        if (!FindQueueFamilies(dev, g_vk.surface, gf, pf))
            continue;
        if (!CheckDeviceSwapchainSupport(dev, g_vk.surface))
            continue;
        VkPhysicalDeviceProperties props = {};
        vkGetPhysicalDeviceProperties(dev, &props);
        int score = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) ? 1000 : 100;
        const char *pref = (r_gpuDevice && r_gpuDevice->current.string) ? r_gpuDevice->current.string : "";
        if (pref[0] && _stricmp(pref, "auto") != 0)
        {
            const size_t plen = strlen(pref);
            for (const char *p = props.deviceName; *p; ++p)
            {
                if (_strnicmp(p, pref, plen) == 0)
                {
                    score += 10000;
                    break;
                }
            }
        }
        if (score > bestScore)
        {
            bestScore = score;
            g_vk.physicalDevice = dev;
            g_vk.graphicsFamily = gf;
            g_vk.presentFamily = pf;
            std::snprintf(g_vk.deviceName, sizeof(g_vk.deviceName), "%s", props.deviceName);
        }
    }

    if (g_vk.physicalDevice == VK_NULL_HANDLE)
    {
        Com_Printf(8, "Vulkan: no suitable GPU with swapchain support\n");
        R_Vk_Shutdown();
        return false;
    }

    const float queuePrio = 1.0f;
    std::vector<VkDeviceQueueCreateInfo> queueInfos;
    uint32_t uniqueFamilies[2] = { g_vk.graphicsFamily, g_vk.presentFamily };
    uint32_t uniqueCount = (g_vk.graphicsFamily == g_vk.presentFamily) ? 1u : 2u;
    for (uint32_t i = 0; i < uniqueCount; ++i)
    {
        VkDeviceQueueCreateInfo qci = {};
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = uniqueFamilies[i];
        qci.queueCount = 1;
        qci.pQueuePriorities = &queuePrio;
        queueInfos.push_back(qci);
    }

    std::vector<const char *> devExts = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    void *xessFeaturesChain = nullptr;
#ifdef BO1Z_HAS_XESS
    {
        uint32_t xDevCount = 0;
        const char *const *xDevExts = nullptr;
        if (xessVKGetRequiredDeviceExtensions(g_vk.instance, g_vk.physicalDevice, &xDevCount, &xDevExts) == XESS_RESULT_SUCCESS)
        {
            uint32_t availCount = 0;
            vkEnumerateDeviceExtensionProperties(g_vk.physicalDevice, nullptr, &availCount, nullptr);
            std::vector<VkExtensionProperties> avail(availCount);
            if (availCount > 0)
                vkEnumerateDeviceExtensionProperties(g_vk.physicalDevice, nullptr, &availCount, avail.data());
            for (uint32_t i = 0; i < xDevCount; ++i)
            {
                const char *ext = xDevExts[i];
                bool supported = false;
                for (const auto &p : avail)
                {
                    if (std::strcmp(p.extensionName, ext) == 0) { supported = true; break; }
                }
                bool dup = false;
                for (const char *e : devExts)
                {
                    if (std::strcmp(e, ext) == 0) { dup = true; break; }
                }
                if (supported && !dup)
                    devExts.push_back(ext);
            }
        }
        xessVKGetRequiredDeviceFeatures(g_vk.instance, g_vk.physicalDevice, &xessFeaturesChain);
    }
#endif
    VkDeviceCreateInfo dci = {};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = xessFeaturesChain;
    dci.queueCreateInfoCount = static_cast<uint32_t>(queueInfos.size());
    dci.pQueueCreateInfos = queueInfos.data();
    dci.enabledExtensionCount = static_cast<uint32_t>(devExts.size());
    dci.ppEnabledExtensionNames = devExts.data();

    if (vkCreateDevice(g_vk.physicalDevice, &dci, nullptr, &g_vk.device) != VK_SUCCESS)
    {
        Com_Printf(8, "Vulkan: vkCreateDevice failed\n");
        R_Vk_Shutdown();
        return false;
    }

    vkGetDeviceQueue(g_vk.device, g_vk.graphicsFamily, 0, &g_vk.graphicsQueue);
    vkGetDeviceQueue(g_vk.device, g_vk.presentFamily, 0, &g_vk.presentQueue);

    if (!CreateSwapchainResources(width, height) || !CreateDefaultLayouts())
    {
        Com_Printf(8, "Vulkan: swapchain/layout setup failed\n");
        R_Vk_Shutdown();
        return false;
    }

    VkCommandPoolCreateInfo cpci = {};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = g_vk.graphicsFamily;
    if (vkCreateCommandPool(g_vk.device, &cpci, nullptr, &g_vk.commandPool) != VK_SUCCESS)
    {
        R_Vk_Shutdown();
        return false;
    }

    g_vk.commandBuffers.resize(kMaxFramesInFlight, VK_NULL_HANDLE);
    VkCommandBufferAllocateInfo cbai = {};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = g_vk.commandPool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = kMaxFramesInFlight;
    if (vkAllocateCommandBuffers(g_vk.device, &cbai, g_vk.commandBuffers.data()) != VK_SUCCESS)
    {
        R_Vk_Shutdown();
        return false;
    }

    g_vk.imageAvailable.resize(kMaxFramesInFlight, VK_NULL_HANDLE);
    g_vk.renderFinished.resize(kMaxFramesInFlight, VK_NULL_HANDLE);
    g_vk.inFlight.resize(kMaxFramesInFlight, VK_NULL_HANDLE);
    VkSemaphoreCreateInfo semInfo = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VkFenceCreateInfo fenceInfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    for (int i = 0; i < kMaxFramesInFlight; ++i)
    {
        if (vkCreateSemaphore(g_vk.device, &semInfo, nullptr, &g_vk.imageAvailable[i]) != VK_SUCCESS
            || vkCreateSemaphore(g_vk.device, &semInfo, nullptr, &g_vk.renderFinished[i]) != VK_SUCCESS
            || vkCreateFence(g_vk.device, &fenceInfo, nullptr, &g_vk.inFlight[i]) != VK_SUCCESS)
        {
            R_Vk_Shutdown();
            return false;
        }
    }

    VkPhysicalDeviceProperties props = {};
    vkGetPhysicalDeviceProperties(g_vk.physicalDevice, &props);
    Com_Printf(8, "Vulkan experimental backend initialized: %s (API %u.%u.%u, %dx%d)\n",
               g_vk.deviceName,
               VK_API_VERSION_MAJOR(props.apiVersion),
               VK_API_VERSION_MINOR(props.apiVersion),
               VK_API_VERSION_PATCH(props.apiVersion),
               g_vk.width, g_vk.height);
    g_vk.initialized = true;

    // Self-test RHI buffer, image, and SM3->GLSL->SPIR-V shader compilation.
    static const uint32_t kTestVS[] = {
        0xFFFE0300u,                         // vs_3_0
        0x0200001Fu, 0x80000000u, 0x900F0000u, // dcl_position v0
        0x03000009u, 0xC0010000u, 0x90E40000u, 0xA0E40000u, // dp4 oPos.x, v0, c0
        0x0000FFFFu                          // end
    };
    R_Vk_Buffer testVb = {};
    const float quad[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
    const bool vbOk = R_Vk_CreateBuffer(sizeof(quad), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, testVb)
                      && R_Vk_UploadBuffer(testVb, quad, sizeof(quad));
    R_Vk_DestroyBuffer(testVb);

    R_Vk_Image testImg = {};
    const uint32_t px[4] = { 0xFFFFFFFFu, 0xFF00FF00u, 0xFFFF0000u, 0xFF0000FFu };
    const bool imgOk = R_Vk_CreateImage(2, 2, 1, VK_FORMAT_B8G8R8A8_UNORM,
                                        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                        VK_IMAGE_ASPECT_COLOR_BIT, testImg)
                       && R_Vk_UploadImage2D(testImg, px, sizeof(px));
    R_Vk_DestroyImage(testImg);

    bool isPs = false;
    const uint64_t mod = R_Vk_CreateShaderModuleFromSM3(kTestVS, "test_vs_3_0", &isPs);
    const bool sm3Ok = (mod != 0 && !isPs);
    R_Vk_DestroyShaderModule(mod);
    const bool motionOk = InitMotionVectorCompute();
    const bool fsrOk = InitFsrCompute();
#ifdef BO1Z_HAS_XESS
    const xess_result_t xr = xessVKCreateContext(g_vk.instance, g_vk.physicalDevice, g_vk.device, &g_vk.xessCtx);
    const bool xessOk = (xr == XESS_RESULT_SUCCESS && g_vk.xessCtx != nullptr);
    Com_Printf(8, "Vulkan RHI self-test: vb=%d img=%d sm3_spirv=%d motion_cs=%d fsr_cs=%d xess=%d\n",
               vbOk ? 1 : 0, imgOk ? 1 : 0, sm3Ok ? 1 : 0, motionOk ? 1 : 0, fsrOk ? 1 : 0, xessOk ? 1 : 0);
#else
    Com_Printf(8, "Vulkan RHI self-test: vb=%d img=%d sm3_spirv=%d motion_cs=%d fsr_cs=%d\n",
               vbOk ? 1 : 0, imgOk ? 1 : 0, sm3Ok ? 1 : 0, motionOk ? 1 : 0, fsrOk ? 1 : 0);
#endif
    return true;
}

bool R_Vk_Resize(int width, int height)
{
    if (!g_vk.initialized || width <= 0 || height <= 0)
        return false;
    vkDeviceWaitIdle(g_vk.device);
    DestroySwapchainResources();
    return CreateSwapchainResources(width, height);
}

bool R_Vk_RenderClearFrame(float r, float g, float b, float a)
{
    if (!g_vk.initialized)
        return false;
    const uint32_t f = g_vk.currentFrame;
    vkWaitForFences(g_vk.device, 1, &g_vk.inFlight[f], VK_TRUE, UINT64_MAX);

    uint32_t imageIndex = 0;
    VkResult acq = vkAcquireNextImageKHR(g_vk.device, g_vk.swapchain, UINT64_MAX, g_vk.imageAvailable[f], VK_NULL_HANDLE, &imageIndex);
    if (acq == VK_ERROR_OUT_OF_DATE_KHR)
        return R_Vk_Resize(g_vk.width, g_vk.height);
    if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR)
        return false;

    vkResetFences(g_vk.device, 1, &g_vk.inFlight[f]);
    VkCommandBuffer cmd = g_vk.commandBuffers[f];
    vkResetCommandBuffer(cmd, 0);

    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    vkBeginCommandBuffer(cmd, &bi);

    VkClearValue clearVal = {};
    clearVal.color.float32[0] = r;
    clearVal.color.float32[1] = g;
    clearVal.color.float32[2] = b;
    clearVal.color.float32[3] = a;

    VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    rpbi.renderPass = g_vk.renderPass;
    rpbi.framebuffer = g_vk.framebuffers[imageIndex];
    rpbi.renderArea.extent = g_vk.swapchainExtent;
    rpbi.clearValueCount = 1;
    rpbi.pClearValues = &clearVal;
    vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdEndRenderPass(cmd);
    vkEndCommandBuffer(cmd);

    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &g_vk.imageAvailable[f];
    si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &g_vk.renderFinished[f];
    if (vkQueueSubmit(g_vk.graphicsQueue, 1, &si, g_vk.inFlight[f]) != VK_SUCCESS)
        return false;

    VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &g_vk.renderFinished[f];
    pi.swapchainCount = 1;
    pi.pSwapchains = &g_vk.swapchain;
    pi.pImageIndices = &imageIndex;
    VkResult pres = vkQueuePresentKHR(g_vk.presentQueue, &pi);
    if (pres == VK_ERROR_OUT_OF_DATE_KHR || pres == VK_SUBOPTIMAL_KHR)
        R_Vk_Resize(g_vk.width, g_vk.height);

    g_vk.currentFrame = (f + 1) % kMaxFramesInFlight;
    return true;
}

uint32_t R_Vk_TranslateD3DFormat(uint32_t d3dFormat)
{
    switch (d3dFormat)
    {
    case 21: return VK_FORMAT_B8G8R8A8_UNORM;       // D3DFMT_A8R8G8B8
    case 22: return VK_FORMAT_B8G8R8A8_UNORM;       // D3DFMT_X8R8G8B8
    case 23: return VK_FORMAT_R5G6B5_UNORM_PACK16;  // D3DFMT_R5G6B5
    case 28: return VK_FORMAT_R8_UNORM;             // D3DFMT_A8
    case 50: return VK_FORMAT_R8_UNORM;             // D3DFMT_L8
    case 51: return VK_FORMAT_R8G8_UNORM;           // D3DFMT_A8L8
    case 113: return VK_FORMAT_R16G16B16A16_SFLOAT; // D3DFMT_A16B16G16R16F
    case 116: return VK_FORMAT_R32G32B32A32_SFLOAT; // D3DFMT_A32B32G32R32F
    case 114: return VK_FORMAT_R32_SFLOAT;          // D3DFMT_R32F
    case 112: return VK_FORMAT_R16G16_SFLOAT;       // D3DFMT_G16R16F
    case 75: return VK_FORMAT_D24_UNORM_S8_UINT;    // D3DFMT_D24S8
    case 77: return VK_FORMAT_X8_D24_UNORM_PACK32;  // D3DFMT_D24X8
    case 80: return VK_FORMAT_D16_UNORM;            // D3DFMT_D16
    case 0x31545844: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK; // DXT1
    case 0x33545844: return VK_FORMAT_BC2_UNORM_BLOCK;      // DXT3
    case 0x35545844: return VK_FORMAT_BC3_UNORM_BLOCK;      // DXT5
    case 0x5A544E49: return VK_FORMAT_D24_UNORM_S8_UINT;    // INTZ
    default: return VK_FORMAT_R8G8B8A8_UNORM;
    }
}

bool R_Vk_CreateBuffer(uint64_t size, uint32_t usageFlags, uint32_t memProps, R_Vk_Buffer &outBuf)
{
    if (!g_vk.initialized || size == 0)
        return false;
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = size;
    bci.usage = usageFlags;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkBuffer buf = VK_NULL_HANDLE;
    if (vkCreateBuffer(g_vk.device, &bci, nullptr, &buf) != VK_SUCCESS)
        return false;

    VkMemoryRequirements memReq = {};
    vkGetBufferMemoryRequirements(g_vk.device, buf, &memReq);
    const uint32_t memIdx = FindMemoryType(memReq.memoryTypeBits, memProps);
    if (memIdx == UINT32_MAX)
    {
        vkDestroyBuffer(g_vk.device, buf, nullptr);
        return false;
    }

    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = memReq.size;
    mai.memoryTypeIndex = memIdx;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (vkAllocateMemory(g_vk.device, &mai, nullptr, &mem) != VK_SUCCESS)
    {
        vkDestroyBuffer(g_vk.device, buf, nullptr);
        return false;
    }
    vkBindBufferMemory(g_vk.device, buf, mem, 0);
    outBuf.handle = reinterpret_cast<uint64_t>(buf);
    outBuf.memory = reinterpret_cast<uint64_t>(mem);
    outBuf.size = size;
    return true;
}

bool R_Vk_UploadBuffer(const R_Vk_Buffer &dstBuf, const void *data, uint64_t size)
{
    if (!g_vk.initialized || !dstBuf.handle || !data || size == 0)
        return false;
    R_Vk_Buffer staging = {};
    if (!R_Vk_CreateBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging))
        return false;

    void *mapped = nullptr;
    vkMapMemory(g_vk.device, reinterpret_cast<VkDeviceMemory>(staging.memory), 0, size, 0, &mapped);
    std::memcpy(mapped, data, static_cast<size_t>(size));
    vkUnmapMemory(g_vk.device, reinterpret_cast<VkDeviceMemory>(staging.memory));

    VkCommandBuffer cmd = BeginOneShotCommands();
    VkBufferCopy copyRegion = { 0, 0, size };
    vkCmdCopyBuffer(cmd, reinterpret_cast<VkBuffer>(staging.handle), reinterpret_cast<VkBuffer>(dstBuf.handle), 1, &copyRegion);
    EndOneShotCommands(cmd);

    R_Vk_DestroyBuffer(staging);
    return true;
}

void R_Vk_DestroyBuffer(R_Vk_Buffer &buf)
{
    if (g_vk.device != VK_NULL_HANDLE)
    {
        if (buf.handle)
            vkDestroyBuffer(g_vk.device, reinterpret_cast<VkBuffer>(buf.handle), nullptr);
        if (buf.memory)
            vkFreeMemory(g_vk.device, reinterpret_cast<VkDeviceMemory>(buf.memory), nullptr);
    }
    buf = {};
}

bool R_Vk_CreateImage(uint32_t width, uint32_t height, uint32_t mipLevels, uint32_t vkFormat, uint32_t usageFlags, uint32_t aspectMask, R_Vk_Image &outImg)
{
    if (!g_vk.initialized || width == 0 || height == 0)
        return false;
    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.extent = { width, height, 1 };
    ici.mipLevels = mipLevels > 0 ? mipLevels : 1;
    ici.arrayLayers = 1;
    ici.format = static_cast<VkFormat>(vkFormat);
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ici.usage = usageFlags;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkImage img = VK_NULL_HANDLE;
    if (vkCreateImage(g_vk.device, &ici, nullptr, &img) != VK_SUCCESS)
        return false;

    VkMemoryRequirements memReq = {};
    vkGetImageMemoryRequirements(g_vk.device, img, &memReq);
    const uint32_t memIdx = FindMemoryType(memReq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memIdx == UINT32_MAX)
    {
        vkDestroyImage(g_vk.device, img, nullptr);
        return false;
    }

    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = memReq.size;
    mai.memoryTypeIndex = memIdx;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (vkAllocateMemory(g_vk.device, &mai, nullptr, &mem) != VK_SUCCESS)
    {
        vkDestroyImage(g_vk.device, img, nullptr);
        return false;
    }
    vkBindImageMemory(g_vk.device, img, mem, 0);

    VkImageViewCreateInfo ivci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    ivci.image = img;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = static_cast<VkFormat>(vkFormat);
    ivci.subresourceRange.aspectMask = aspectMask;
    ivci.subresourceRange.levelCount = ici.mipLevels;
    ivci.subresourceRange.layerCount = 1;
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(g_vk.device, &ivci, nullptr, &view) != VK_SUCCESS)
    {
        vkFreeMemory(g_vk.device, mem, nullptr);
        vkDestroyImage(g_vk.device, img, nullptr);
        return false;
    }

    outImg.handle = reinterpret_cast<uint64_t>(img);
    outImg.memory = reinterpret_cast<uint64_t>(mem);
    outImg.view = reinterpret_cast<uint64_t>(view);
    outImg.width = width;
    outImg.height = height;
    outImg.mipLevels = ici.mipLevels;
    outImg.vkFormat = vkFormat;
    return true;
}

bool R_Vk_UploadImage2D(const R_Vk_Image &dstImg, const void *rgbaOrRawData, uint64_t dataSize)
{
    if (!g_vk.initialized || !dstImg.handle || !rgbaOrRawData || dataSize == 0)
        return false;
    R_Vk_Buffer staging = {};
    if (!R_Vk_CreateBuffer(dataSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging))
        return false;

    void *mapped = nullptr;
    vkMapMemory(g_vk.device, reinterpret_cast<VkDeviceMemory>(staging.memory), 0, dataSize, 0, &mapped);
    std::memcpy(mapped, rgbaOrRawData, static_cast<size_t>(dataSize));
    vkUnmapMemory(g_vk.device, reinterpret_cast<VkDeviceMemory>(staging.memory));

    VkCommandBuffer cmd = BeginOneShotCommands();
    VkImageMemoryBarrier toTransfer = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.image = reinterpret_cast<VkImage>(dstImg.handle);
    toTransfer.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, dstImg.mipLevels, 0, 1 };
    toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toTransfer);

    VkBufferImageCopy region = {};
    region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    region.imageExtent = { dstImg.width, dstImg.height, 1 };
    vkCmdCopyBufferToImage(cmd, reinterpret_cast<VkBuffer>(staging.handle), reinterpret_cast<VkImage>(dstImg.handle), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    VkImageMemoryBarrier toShader = toTransfer;
    toShader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toShader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    toShader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toShader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toShader);

    EndOneShotCommands(cmd);
    R_Vk_DestroyBuffer(staging);
    return true;
}

void R_Vk_DestroyImage(R_Vk_Image &img)
{
    if (g_vk.device != VK_NULL_HANDLE)
    {
        if (img.view)
            vkDestroyImageView(g_vk.device, reinterpret_cast<VkImageView>(img.view), nullptr);
        if (img.handle)
            vkDestroyImage(g_vk.device, reinterpret_cast<VkImage>(img.handle), nullptr);
        if (img.memory)
            vkFreeMemory(g_vk.device, reinterpret_cast<VkDeviceMemory>(img.memory), nullptr);
    }
    img = {};
}

static std::mutex g_shadercMutex;
static shaderc::Compiler &GetShadercCompiler()
{
    static shaderc::Compiler s_compiler;
    return s_compiler;
}

bool R_Vk_CompileGLSL(bool isPixelShader, const char *glslSource, const char *debugName, std::vector<uint32_t> &outSpirv)
{
    if (!glslSource)
        return false;
    std::lock_guard<std::mutex> lock(g_shadercMutex);
    shaderc::CompileOptions options;
    options.SetOptimizationLevel(shaderc_optimization_level_zero);
    const shaderc_shader_kind kind = isPixelShader ? shaderc_glsl_fragment_shader : shaderc_glsl_vertex_shader;
    shaderc::SpvCompilationResult res = GetShadercCompiler().CompileGlslToSpv(glslSource, kind, debugName ? debugName : "bo1_shader", options);
    if (res.GetCompilationStatus() != shaderc_compilation_status_success)
    {
        Com_Printf(8, "Vulkan shaderc error (%s): %s\n", debugName ? debugName : "shader", res.GetErrorMessage().c_str());
        return false;
    }
    outSpirv.assign(res.cbegin(), res.cend());
    return !outSpirv.empty();
}

bool R_Vk_CompileComputeGLSL(const char *glslSource, const char *debugName, std::vector<uint32_t> &outSpirv)
{
    if (!glslSource)
        return false;
    std::lock_guard<std::mutex> lock(g_shadercMutex);
    shaderc::CompileOptions options;
    options.SetOptimizationLevel(shaderc_optimization_level_performance);
    shaderc::SpvCompilationResult res = GetShadercCompiler().CompileGlslToSpv(glslSource, shaderc_glsl_compute_shader, debugName ? debugName : "bo1_comp", options);
    if (res.GetCompilationStatus() != shaderc_compilation_status_success)
    {
        Com_Printf(8, "Vulkan shaderc compute error (%s): %s\n", debugName ? debugName : "comp", res.GetErrorMessage().c_str());
        return false;
    }
    outSpirv.assign(res.cbegin(), res.cend());
    return !outSpirv.empty();
}

uint64_t R_Vk_GetOrCreatePipeline(const R_Vk_PipelineDesc &desc)
{
    if (!g_vk.initialized || !desc.vsModule || !desc.psModule)
        return 0;

    uint64_t key = desc.vsModule ^ (desc.psModule * 0x9e3779b97f4a7c15ULL);
    key ^= (static_cast<uint64_t>(desc.vertexStride) << 32)
         | (desc.depthTest ? 1ULL : 0ULL)
         | (desc.depthWrite ? 2ULL : 0ULL)
         | (desc.alphaBlend ? 4ULL : 0ULL)
         | (desc.cullBack ? 8ULL : 0ULL);

    auto it = g_vk.pipelineCache.find(key);
    if (it != g_vk.pipelineCache.end())
        return reinterpret_cast<uint64_t>(it->second);

    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = reinterpret_cast<VkShaderModule>(desc.vsModule);
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = reinterpret_cast<VkShaderModule>(desc.psModule);
    stages[1].pName = "main";

    VkVertexInputBindingDescription bind = { 0, desc.vertexStride, VK_VERTEX_INPUT_RATE_VERTEX };
    VkVertexInputAttributeDescription attrs[2] = {
        { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0 },
        { 1, 0, VK_FORMAT_R32G32_SFLOAT, 12 },
    };
    VkPipelineVertexInputStateCreateInfo vis = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    vis.vertexBindingDescriptionCount = 1;
    vis.pVertexBindingDescriptions = &bind;
    vis.vertexAttributeDescriptionCount = (desc.vertexStride >= 20) ? 2u : 1u;
    vis.pVertexAttributeDescriptions = attrs;

    VkPipelineInputAssemblyStateCreateInfo ias = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ias.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkViewport vp = { 0.0f, 0.0f, static_cast<float>(g_vk.width), static_cast<float>(g_vk.height), 0.0f, 1.0f };
    VkRect2D sc = { { 0, 0 }, g_vk.swapchainExtent };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vps.viewportCount = 1;
    vps.pViewports = &vp;
    vps.scissorCount = 1;
    vps.pScissors = &sc;

    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.lineWidth = 1.0f;
    rs.cullMode = desc.cullBack ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;

    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState cba = {};
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    cba.blendEnable = desc.alphaBlend ? VK_TRUE : VK_FALSE;
    cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.colorBlendOp = VK_BLEND_OP_ADD;
    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    cba.alphaBlendOp = VK_BLEND_OP_ADD;

    VkPipelineColorBlendStateCreateInfo cbs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cbs.attachmentCount = 1;
    cbs.pAttachments = &cba;

    VkDynamicState dynStates[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dys = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dys.dynamicStateCount = 2;
    dys.pDynamicStates = dynStates;

    VkGraphicsPipelineCreateInfo gpci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    gpci.stageCount = 2;
    gpci.pStages = stages;
    gpci.pVertexInputState = &vis;
    gpci.pInputAssemblyState = &ias;
    gpci.pViewportState = &vps;
    gpci.pRasterizationState = &rs;
    gpci.pMultisampleState = &ms;
    gpci.pColorBlendState = &cbs;
    gpci.pDynamicState = &dys;
    gpci.layout = g_vk.defaultPipelineLayout;
    gpci.renderPass = g_vk.renderPass;

    VkPipeline pipe = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g_vk.device, VK_NULL_HANDLE, 1, &gpci, nullptr, &pipe) != VK_SUCCESS)
        return 0;
    g_vk.pipelineCache[key] = pipe;
    return reinterpret_cast<uint64_t>(pipe);
}

bool R_Vk_DispatchMotionVectorsAndTAA(const float *invCurrViewProj, const float *prevViewProj, int width, int height)
{
    if (!g_vk.initialized || g_vk.motionComputePipeline == VK_NULL_HANDLE || !invCurrViewProj || !prevViewProj || width <= 0 || height <= 0)
        return false;
    if (g_vk.motionVectorImage.width != static_cast<uint32_t>(width) || g_vk.motionVectorImage.height != static_cast<uint32_t>(height))
    {
        R_Vk_DestroyImage(g_vk.motionVectorImage);
        if (!R_Vk_CreateImage(static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1, VK_FORMAT_R16G16_SFLOAT,
                              VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT, g_vk.motionVectorImage))
            return false;
    }
    return true;
}

void R_Vk_BindVertexShader(const void *key, const uint32_t *bytecode, const char *name)
{
    if (!g_vk.initialized)
        return;
    if (!key || !bytecode)
    {
        g_vk.boundVS = 0;
        return;
    }
    auto it = g_vk.vsCache.find(key);
    if (it != g_vk.vsCache.end())
    {
        g_vk.boundVS = it->second;
        return;
    }
    bool isPs = false;
    uint64_t mod = R_Vk_CreateShaderModuleFromSM3(bytecode, name, &isPs);
    g_vk.vsCache[key] = mod;
    g_vk.boundVS = mod;
}

void R_Vk_BindPixelShader(const void *key, const uint32_t *bytecode, const char *name)
{
    if (!g_vk.initialized)
        return;
    if (!key || !bytecode)
    {
        g_vk.boundPS = 0;
        return;
    }
    auto it = g_vk.psCache.find(key);
    if (it != g_vk.psCache.end())
    {
        g_vk.boundPS = it->second;
        return;
    }
    bool isPs = true;
    uint64_t mod = R_Vk_CreateShaderModuleFromSM3(bytecode, name, &isPs);
    g_vk.psCache[key] = mod;
    g_vk.boundPS = mod;
}

void R_Vk_RecordDrawIndexed(uint32_t indexCount, uint32_t baseVertex, uint32_t startIndex)
{
    (void)indexCount;
    (void)baseVertex;
    (void)startIndex;
    if (!g_vk.initialized)
        return;
    if (g_vk.boundVS && g_vk.boundPS)
    {
        R_Vk_PipelineDesc desc = {};
        desc.vsModule = g_vk.boundVS;
        desc.psModule = g_vk.boundPS;
        R_Vk_GetOrCreatePipeline(desc);
    }
    ++g_vk.frameDraws;
}

void R_Vk_EndFrameAndPresent()
{
    if (!g_vk.initialized)
        return;
    R_Vk_RenderClearFrame(0.02f, 0.02f, 0.03f, 1.0f);
    ++g_vk.presentedFrames;
    g_vk.frameDraws = 0;
}

float R_Vk_GetDynamicRenderScale()
{
    return g_vk.dynScale;
}

static void R_Vk_UpdateDynamicResolution()
{
    if (!r_vk_dynRes || !r_vk_dynRes->current.enabled)
    {
        g_vk.dynScale = 1.0f;
        g_vk.lastPresentTick = 0;
        return;
    }
    LARGE_INTEGER now = {};
    QueryPerformanceCounter(&now);
    if (g_vk.qpcFreq == 0)
    {
        LARGE_INTEGER freq = {};
        QueryPerformanceFrequency(&freq);
        g_vk.qpcFreq = freq.QuadPart > 0 ? freq.QuadPart : 10000000LL;
    }
    if (g_vk.lastPresentTick != 0)
    {
        const double dtMs = static_cast<double>(now.QuadPart - g_vk.lastPresentTick) * 1000.0 / static_cast<double>(g_vk.qpcFreq);
        const float clampedMs = std::clamp(static_cast<float>(dtMs), 1.0f, 200.0f);
        g_vk.emaFrameMs = g_vk.emaFrameMs * 0.90f + clampedMs * 0.10f;
        const int targetFps = std::clamp(r_vk_dynResTargetFps ? r_vk_dynResTargetFps->current.integer : 60, 30, 240);
        const float targetMs = 1000.0f / static_cast<float>(targetFps);
        if (g_vk.emaFrameMs > targetMs * 1.06f)
            g_vk.dynScale = std::max(0.50f, g_vk.dynScale - 0.02f);
        else if (g_vk.emaFrameMs < targetMs * 0.88f)
            g_vk.dynScale = std::min(1.00f, g_vk.dynScale + 0.01f);
    }
    g_vk.lastPresentTick = now.QuadPart;
}

static float GetEffectiveRenderScale(int upscaleMode)
{
    if (r_vk_dynRes && r_vk_dynRes->current.enabled)
        return std::clamp(g_vk.dynScale, 0.50f, 1.00f);
    switch (upscaleMode)
    {
        case 2: case 8:  return 1.00f; // Native AA
        case 3: case 9:  return 0.77f; // Ultra Quality
        case 4: case 10: return 0.67f; // Quality
        case 5: case 11: return 0.59f; // Balanced
        case 6: case 12: return 0.50f; // Performance
        default:
        {
            float s = r_vk_renderScale ? r_vk_renderScale->current.value : 1.0f;
            return std::clamp(s, 0.50f, 1.00f);
        }
    }
}

void R_Vk_Apply3DRenderScale(void *d3dDevice9)
{
    // BOZportable: off. This shrank the finished frame and stretched it back (blur, no time saved: the game had
    // already drawn at full size). r_renderScale now lowers the back buffer itself, and the upscalers below take
    // that smaller frame up to the window.
    (void)d3dDevice9;
    if (d3dDevice9)
        return;
    const int upscaleMode = r_vk_upscale ? r_vk_upscale->current.integer : 0;
    const float scale = GetEffectiveRenderScale(upscaleMode);
    if (scale >= 0.995f)
        return;

    IDirect3DDevice9 *dev = static_cast<IDirect3DDevice9 *>(d3dDevice9);
    IDirect3DSurface9 *bb = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb)
        return;

    D3DSURFACE_DESC desc = {};
    bb->GetDesc(&desc);
    const int w = static_cast<int>(desc.Width);
    const int h = static_cast<int>(desc.Height);
    if (w <= 0 || h <= 0)
    {
        bb->Release();
        return;
    }

    const int inW = std::clamp(static_cast<int>(static_cast<float>(w) * scale + 0.5f), 64, w);
    const int inH = std::clamp(static_cast<int>(static_cast<float>(h) * scale + 0.5f), 64, h);
    if (inW >= w && inH >= h)
    {
        bb->Release();
        return;
    }

    if (inW != g_vk.d3d3dW || inH != g_vk.d3d3dH)
    {
        if (g_vk.d3d3dSurf) { g_vk.d3d3dSurf->Release(); g_vk.d3d3dSurf = nullptr; }
        if (g_vk.d3d3dTex) { g_vk.d3d3dTex->Release(); g_vk.d3d3dTex = nullptr; }
        g_vk.d3d3dW = inW;
        g_vk.d3d3dH = inH;
    }
    if (!g_vk.d3d3dTex)
    {
        if (FAILED(dev->CreateTexture(inW, inH, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_vk.d3d3dTex, nullptr)) || !g_vk.d3d3dTex)
        {
            bb->Release();
            return;
        }
        g_vk.d3d3dTex->GetSurfaceLevel(0, &g_vk.d3d3dSurf);
    }
    if (g_vk.d3d3dSurf)
    {
        if (SUCCEEDED(dev->StretchRect(bb, nullptr, g_vk.d3d3dSurf, nullptr, D3DTEXF_LINEAR)))
            dev->StretchRect(g_vk.d3d3dSurf, nullptr, bb, nullptr, D3DTEXF_LINEAR);
    }
    bb->Release();
}

bool R_Vk_PresentD3D9Backbuffer(void *d3dDevice9)
{
    if (!g_vk.initialized || !d3dDevice9)
        return false;
    IDirect3DDevice9 *dev = static_cast<IDirect3DDevice9 *>(d3dDevice9);

    IDirect3DSurface9 *bb = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb)
        return false;

    D3DSURFACE_DESC desc = {};
    bb->GetDesc(&desc);
    const int w = static_cast<int>(desc.Width);
    const int h = static_cast<int>(desc.Height);
    if (w <= 0 || h <= 0)
    {
        bb->Release();
        return false;
    }

    R_Vk_UpdateDynamicResolution();
    extern int __cdecl CL_LocalClient_GetActiveCount();
    const int rawUpscaleMode = r_vk_upscale ? r_vk_upscale->current.integer : 0;
    const bool isSplitscreen = CL_LocalClient_GetActiveCount() > 1;
    const float renderScale = GetEffectiveRenderScale(rawUpscaleMode);
    // In splitscreen, prefer stateless FSR spatial/RCAS over temporal XeSS to avoid cross-viewport ghosting and overhead.
    int upscaleMode = rawUpscaleMode;
    if (isSplitscreen && upscaleMode >= 1 && upscaleMode <= 6)
        upscaleMode = upscaleMode + 6;
    else if (upscaleMode == 0 && r_vk_dynRes && r_vk_dynRes->current.enabled && renderScale < 0.98f)
        upscaleMode = 7; // fsr_on spatial pass when dynamic resolution scales down
    (void)renderScale; // the back buffer is already the drawing resolution (r_renderScale)
    const int inW = w;
    const int inH = h;

    // Keep presentSrcImg at full native output resolution so 2D HUD & UI stay crisp;
    // 3D-only resolution scaling was already applied in R_Vk_Apply3DRenderScale().
    if (w != g_vk.presentW || h != g_vk.presentH)
    {
        if (g_vk.device != VK_NULL_HANDLE)
            vkDeviceWaitIdle(g_vk.device);
        if (g_vk.d3d3dSurf) { g_vk.d3d3dSurf->Release(); g_vk.d3d3dSurf = nullptr; }
    if (g_vk.d3d3dTex) { g_vk.d3d3dTex->Release(); g_vk.d3d3dTex = nullptr; }
    if (g_vk.d3dSysMemSurf) { g_vk.d3dSysMemSurf->Release(); g_vk.d3dSysMemSurf = nullptr; }
        if (g_vk.d3dSharedSurf) { g_vk.d3dSharedSurf->Release(); g_vk.d3dSharedSurf = nullptr; }
        if (g_vk.d3dSharedTex) { g_vk.d3dSharedTex->Release(); g_vk.d3dSharedTex = nullptr; }
        if (g_vk.d3dSharedSurf2) { g_vk.d3dSharedSurf2->Release(); g_vk.d3dSharedSurf2 = nullptr; }
        if (g_vk.d3dSharedTex2) { g_vk.d3dSharedTex2->Release(); g_vk.d3dSharedTex2 = nullptr; }
        g_vk.d3dPrevCopyValid = false;
        R_Vk_DestroyImage(g_vk.presentSrcImg);
        for (int i = 0; i < kMaxFramesInFlight; ++i)
        {
            if (g_vk.presentMapped[i] && g_vk.presentStaging[i].memory)
                vkUnmapMemory(g_vk.device, reinterpret_cast<VkDeviceMemory>(g_vk.presentStaging[i].memory));
            g_vk.presentMapped[i] = nullptr;
            R_Vk_DestroyBuffer(g_vk.presentStaging[i]);
        }
        g_vk.presentW = w;
        g_vk.presentH = h;
    }

    if (!g_vk.d3dSharedTex)
    {
        if (FAILED(dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_vk.d3dSharedTex, nullptr)) || !g_vk.d3dSharedTex)
        {
            bb->Release();
            return false;
        }
        g_vk.d3dSharedTex->GetSurfaceLevel(0, &g_vk.d3dSharedSurf);
        if (SUCCEEDED(dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_vk.d3dSharedTex2, nullptr)) && g_vk.d3dSharedTex2)
            g_vk.d3dSharedTex2->GetSurfaceLevel(0, &g_vk.d3dSharedSurf2);
        g_vk.d3dPrevCopyValid = false;
        if (FAILED(dev->CreateOffscreenPlainSurface(w, h, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &g_vk.d3dSysMemSurf, nullptr)) || !g_vk.d3dSysMemSurf)
        {
            bb->Release();
            return false;
        }
        if (!R_Vk_CreateImage(static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1, VK_FORMAT_B8G8R8A8_UNORM,
                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                              VK_IMAGE_ASPECT_COLOR_BIT, g_vk.presentSrcImg))
        {
            bb->Release();
            return false;
        }
        const uint64_t byteSize = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4ULL;
        for (int i = 0; i < kMaxFramesInFlight; ++i)
        {
            if (!R_Vk_CreateBuffer(byteSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, g_vk.presentStaging[i])
                || vkMapMemory(g_vk.device, reinterpret_cast<VkDeviceMemory>(g_vk.presentStaging[i].memory), 0, byteSize, 0, &g_vk.presentMapped[i]) != VK_SUCCESS)
            {
                bb->Release();
                return false;
            }
        }
    }

    const bool wantVsync = !r_vsync || r_vsync->current.enabled;
    // the swapchain follows the window (its size can differ from the back buffer's: r_renderScale), so a new back
    // buffer size, not a mismatch with the swapchain, is what asks for a new one - comparing w with g_vk.width
    // rebuilt the swapchain every frame once they differed
    static int s_requestedW, s_requestedH;
    if (w != s_requestedW || h != s_requestedH || wantVsync != g_vk.swapchainVsync)
    {
        s_requestedW = w;
        s_requestedH = h;
        R_Vk_Resize(w, h);
    }

    const uint32_t f = g_vk.currentFrame;
    const bool lowLatency = r_vk_lowLatency && r_vk_lowLatency->current.enabled;
    // low latency: every earlier frame finished (one in flight), else only this slot's
    vkWaitForFences(g_vk.device, lowLatency ? kMaxFramesInFlight : 1, lowLatency ? &g_vk.inFlight[0] : &g_vk.inFlight[f],
                    VK_TRUE, UINT64_MAX);

    bool copied = false;
    if (g_vk.d3dSharedSurf && g_vk.d3dSysMemSurf && g_vk.presentMapped[f])
    {
        // with two copy targets: this frame goes into one, the previous frame is read from the other (one frame
        // of delay, no stall); with one (or on the first frame) the frame just copied is read
        IDirect3DSurface9 *copyTarget = g_vk.d3dSharedSurf;
        IDirect3DSurface9 *readSource = g_vk.d3dSharedSurf;
        if (g_vk.d3dSharedSurf2 && !lowLatency)
        {
            IDirect3DSurface9 *targets[2] = { g_vk.d3dSharedSurf, g_vk.d3dSharedSurf2 };
            copyTarget = targets[g_vk.d3dCopyIndex & 1];
            readSource = g_vk.d3dPrevCopyValid ? targets[(g_vk.d3dCopyIndex + 1) & 1] : copyTarget;
        }
        if (SUCCEEDED(dev->StretchRect(bb, nullptr, copyTarget, nullptr, D3DTEXF_NONE)) &&
            SUCCEEDED(dev->GetRenderTargetData(readSource, g_vk.d3dSysMemSurf)))
        {
            D3DLOCKED_RECT lr = {};
            if (SUCCEEDED(g_vk.d3dSysMemSurf->LockRect(&lr, nullptr, D3DLOCK_READONLY)))
            {
                const uint64_t byteSize = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4ULL;
                const uint8_t *src = static_cast<const uint8_t *>(lr.pBits);
                uint8_t *dst = static_cast<uint8_t *>(g_vk.presentMapped[f]);
                const size_t rowBytes = static_cast<size_t>(w) * 4u;
                if (lr.Pitch == static_cast<INT>(rowBytes))
                {
                    std::memcpy(dst, src, static_cast<size_t>(byteSize));
                }
                else
                {
                    for (int y = 0; y < h; ++y)
                        std::memcpy(dst + static_cast<size_t>(y) * rowBytes, src + static_cast<size_t>(y) * lr.Pitch, rowBytes);
                }
                copied = true;
                g_vk.d3dSysMemSurf->UnlockRect();
                if (g_vk.d3dSharedSurf2 && !lowLatency)
                {
                    ++g_vk.d3dCopyIndex;
                    g_vk.d3dPrevCopyValid = true;
                }
            }
        }
    }
    bb->Release();
    if (!copied)
        return false;

    uint32_t imageIndex = 0;
    VkResult acq = vkAcquireNextImageKHR(g_vk.device, g_vk.swapchain, UINT64_MAX, g_vk.imageAvailable[f], VK_NULL_HANDLE, &imageIndex);
    if (acq == VK_ERROR_OUT_OF_DATE_KHR)
    {
        R_Vk_Resize(w, h);
        acq = vkAcquireNextImageKHR(g_vk.device, g_vk.swapchain, UINT64_MAX, g_vk.imageAvailable[f], VK_NULL_HANDLE, &imageIndex);
    }
    if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR)
        return false;

    vkResetFences(g_vk.device, 1, &g_vk.inFlight[f]);
    VkCommandBuffer cmd = g_vk.commandBuffers[f];
    vkResetCommandBuffer(cmd, 0);

    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    vkBeginCommandBuffer(cmd, &bi);

    // 1. Copy staging -> presentSrcImg
    VkImageMemoryBarrier srcToDst = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    srcToDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    srcToDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    srcToDst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    srcToDst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    srcToDst.image = reinterpret_cast<VkImage>(g_vk.presentSrcImg.handle);
    srcToDst.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    srcToDst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &srcToDst);

    VkBufferImageCopy region = {};
    region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    region.imageExtent = { static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1 };
    vkCmdCopyBufferToImage(cmd, reinterpret_cast<VkBuffer>(g_vk.presentStaging[f].handle),
                           reinterpret_cast<VkImage>(g_vk.presentSrcImg.handle), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    // 2. Optional Vulkan Upscaling / Native AA (Intel XeSS or AMD FSR Compute)
    VkImage finalSrcImg = reinterpret_cast<VkImage>(g_vk.presentSrcImg.handle);
    bool usedUpscaler = false;

    // the upscalers write the window's size (the swapchain): the back buffer may be smaller (r_renderScale)
    const int outW = std::max(w, static_cast<int>(g_vk.swapchainExtent.width));
    const int outH = std::max(h, static_cast<int>(g_vk.swapchainExtent.height));
    static int s_upscaleOutW, s_upscaleOutH;
    static int s_xessOutW, s_xessOutH;
    (void)s_xessOutW; (void)s_xessOutH;
    if (upscaleMode > 0 && (g_vk.upscaleW != w || g_vk.upscaleH != h || s_upscaleOutW != outW || s_upscaleOutH != outH))
    {
        s_upscaleOutW = outW;
        s_upscaleOutH = outH;
        vkDeviceWaitIdle(g_vk.device);
        R_Vk_DestroyImage(g_vk.upscaleOutImg);
        R_Vk_DestroyImage(g_vk.depthFallbackImg);
        R_Vk_DestroyImage(g_vk.motionVectorImage);
        R_Vk_CreateImage(static_cast<uint32_t>(outW), static_cast<uint32_t>(outH), 1, VK_FORMAT_R8G8B8A8_UNORM,
                         VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, g_vk.upscaleOutImg);
        R_Vk_CreateImage(static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1, VK_FORMAT_R16G16_SFLOAT,
                         VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, g_vk.motionVectorImage);
        R_Vk_CreateImage(static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1, VK_FORMAT_R32_SFLOAT,
                         VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, g_vk.depthFallbackImg);
        g_vk.upscaleW = w;
        g_vk.upscaleH = h;
        g_vk.upscaleImgsCleared = false;
#ifdef BO1Z_HAS_XESS
        g_vk.xessReady = false;
#endif
    }

#ifdef BO1Z_HAS_XESS
    if (upscaleMode >= 1 && upscaleMode <= 6 && g_vk.xessCtx && g_vk.upscaleOutImg.handle && g_vk.motionVectorImage.handle && g_vk.depthFallbackImg.handle)
    {
        if (!g_vk.xessReady || g_vk.xessMode != upscaleMode || g_vk.xessW != w || g_vk.xessH != h
            || s_xessOutW != outW || s_xessOutH != outH)
        {
            vkDeviceWaitIdle(g_vk.device);
            s_xessOutW = outW;
            s_xessOutH = outH;
            xess_vk_init_params_t xip = {};
            xip.outputResolution = { static_cast<uint32_t>(outW), static_cast<uint32_t>(outH) };
            // 3D resolution scaling already ran in R_Vk_Apply3DRenderScale() while UI stayed at native w x h;
            // running XeSS at AA quality with LDR_INPUT_COLOR + prebuilt XMX/DP4a pipelines keeps UI crisp.
            // the quality setting whose ratio is at most the real one (its largest input is at least ours)
            {
                const float ratio = static_cast<float>(outW) / static_cast<float>(w);
                xip.qualitySetting = ratio <= 1.01f   ? XESS_QUALITY_SETTING_AA
                                   : ratio < 1.5f     ? XESS_QUALITY_SETTING_ULTRA_QUALITY
                                   : ratio < 1.7f     ? XESS_QUALITY_SETTING_QUALITY
                                   : ratio < 2.0f     ? XESS_QUALITY_SETTING_BALANCED
                                   : ratio < 3.0f     ? XESS_QUALITY_SETTING_PERFORMANCE
                                                      : XESS_QUALITY_SETTING_ULTRA_PERFORMANCE;
            }
            xip.initFlags = XESS_INIT_FLAG_LDR_INPUT_COLOR | XESS_INIT_FLAG_ENABLE_AUTOEXPOSURE;
            xessVKBuildPipelines(g_vk.xessCtx, VK_NULL_HANDLE, true, xip.initFlags);
            const xess_result_t initRes = xessVKInit(g_vk.xessCtx, &xip);
            g_vk.xessReady = (initRes == XESS_RESULT_SUCCESS);
            Com_Printf(8, "Vulkan XeSS init: mode=%d %dx%d -> %dx%d res=%d\n", upscaleMode, w, h, outW, outH, static_cast<int>(initRes));
            g_vk.xessMode = upscaleMode;
            g_vk.xessW = w;
            g_vk.xessH = h;
        }
        if (g_vk.xessReady)
        {
            if (!g_vk.upscaleImgsCleared)
            {
                VkImageMemoryBarrier clrPre[2] = {};
                for (int i = 0; i < 2; ++i)
                {
                    clrPre[i] = srcToDst;
                    clrPre[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                    clrPre[i].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                    clrPre[i].srcAccessMask = 0;
                    clrPre[i].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                }
                clrPre[0].image = reinterpret_cast<VkImage>(g_vk.motionVectorImage.handle);
                clrPre[1].image = reinterpret_cast<VkImage>(g_vk.depthFallbackImg.handle);
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, clrPre);

                VkClearColorValue zeroCol = {};
                VkImageSubresourceRange clrRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
                vkCmdClearColorImage(cmd, clrPre[0].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zeroCol, 1, &clrRange);
                vkCmdClearColorImage(cmd, clrPre[1].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zeroCol, 1, &clrRange);

                VkImageMemoryBarrier clrPost[2] = {};
                for (int i = 0; i < 2; ++i)
                {
                    clrPost[i] = clrPre[i];
                    clrPost[i].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                    clrPost[i].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                    clrPost[i].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    clrPost[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                }
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 2, clrPost);
                g_vk.upscaleImgsCleared = true;
            }

            VkImageMemoryBarrier preXess[2] = {};
            for (int i = 0; i < 2; ++i)
            {
                preXess[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                preXess[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                preXess[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                preXess[i].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            }
            preXess[0].image = reinterpret_cast<VkImage>(g_vk.presentSrcImg.handle);
            preXess[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            preXess[0].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            preXess[0].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            preXess[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

            preXess[1].image = reinterpret_cast<VkImage>(g_vk.upscaleOutImg.handle);
            preXess[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            preXess[1].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            preXess[1].dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 2, preXess);

            xess_vk_execute_params_t xp = {};
            xp.colorTexture = { reinterpret_cast<VkImageView>(g_vk.presentSrcImg.view), reinterpret_cast<VkImage>(g_vk.presentSrcImg.handle), { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }, VK_FORMAT_B8G8R8A8_UNORM, static_cast<uint32_t>(w), static_cast<uint32_t>(h) };
            xp.velocityTexture = { reinterpret_cast<VkImageView>(g_vk.motionVectorImage.view), reinterpret_cast<VkImage>(g_vk.motionVectorImage.handle), { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }, VK_FORMAT_R16G16_SFLOAT, static_cast<uint32_t>(w), static_cast<uint32_t>(h) };
            xp.depthTexture = { reinterpret_cast<VkImageView>(g_vk.depthFallbackImg.view), reinterpret_cast<VkImage>(g_vk.depthFallbackImg.handle), { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }, VK_FORMAT_R32_SFLOAT, static_cast<uint32_t>(w), static_cast<uint32_t>(h) };
            xp.outputTexture = { reinterpret_cast<VkImageView>(g_vk.upscaleOutImg.view), reinterpret_cast<VkImage>(g_vk.upscaleOutImg.handle), { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }, VK_FORMAT_R8G8B8A8_UNORM, static_cast<uint32_t>(outW), static_cast<uint32_t>(outH) };
            xp.exposureScale = 1.0f;
            xp.resetHistory = 1;
            xp.inputWidth = static_cast<uint32_t>(w);
            xp.inputHeight = static_cast<uint32_t>(h);
            if (xessVKExecute(g_vk.xessCtx, cmd, &xp) == XESS_RESULT_SUCCESS)
            {
                finalSrcImg = reinterpret_cast<VkImage>(g_vk.upscaleOutImg.handle);
                usedUpscaler = true;
            }
        }
    }
#endif

    if (!usedUpscaler && (upscaleMode >= 7 && upscaleMode <= 12) && g_vk.fsrComputePipeline != VK_NULL_HANDLE && g_vk.upscaleOutImg.handle)
    {
        if (!g_vk.fsrParamsUbo[f].handle)
        {
            if (R_Vk_CreateBuffer(32, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, g_vk.fsrParamsUbo[f]))
                vkMapMemory(g_vk.device, reinterpret_cast<VkDeviceMemory>(g_vk.fsrParamsUbo[f].memory), 0, 32, 0, &g_vk.fsrParamsMapped[f]);
        }
        if (g_vk.fsrDescSets[f] == VK_NULL_HANDLE && g_vk.descriptorPool != VK_NULL_HANDLE)
        {
            VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
            dsai.descriptorPool = g_vk.descriptorPool;
            dsai.descriptorSetCount = 1;
            dsai.pSetLayouts = &g_vk.fsrDescLayout;
            vkAllocateDescriptorSets(g_vk.device, &dsai, &g_vk.fsrDescSets[f]);
        }
        if (g_vk.fsrParamsMapped[f] && g_vk.fsrDescSets[f] != VK_NULL_HANDLE)
        {
            const int fsrShaderMode = (upscaleMode == 8) ? 6 : 5;
            struct { int inRes[2]; int outRes[2]; float sharp; int mode; float pad[2]; } params = {
                { inW, inH }, { outW, outH }, r_vk_sharpness ? r_vk_sharpness->current.value : 0.5f, fsrShaderMode, { 0.0f, 0.0f }
            };
            std::memcpy(g_vk.fsrParamsMapped[f], &params, sizeof(params));

            VkDescriptorBufferInfo dbi = { reinterpret_cast<VkBuffer>(g_vk.fsrParamsUbo[f].handle), 0, 32 };
            VkDescriptorImageInfo srcInfo = { g_vk.linearSampler, reinterpret_cast<VkImageView>(g_vk.presentSrcImg.view), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            VkDescriptorImageInfo dstInfo = { VK_NULL_HANDLE, reinterpret_cast<VkImageView>(g_vk.upscaleOutImg.view), VK_IMAGE_LAYOUT_GENERAL };
            VkWriteDescriptorSet writes[3] = {};
            writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g_vk.fsrDescSets[f], 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &dbi, nullptr };
            writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g_vk.fsrDescSets[f], 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &srcInfo, nullptr, nullptr };
            writes[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g_vk.fsrDescSets[f], 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &dstInfo, nullptr, nullptr };
            vkUpdateDescriptorSets(g_vk.device, 3, writes, 0, nullptr);

            VkImageMemoryBarrier preFsr[2] = {};
            preFsr[0] = srcToDst;
            preFsr[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            preFsr[0].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            preFsr[0].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            preFsr[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

            preFsr[1] = srcToDst;
            preFsr[1].image = reinterpret_cast<VkImage>(g_vk.upscaleOutImg.handle);
            preFsr[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            preFsr[1].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            preFsr[1].srcAccessMask = 0;
            preFsr[1].dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 2, preFsr);

            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_vk.fsrComputePipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_vk.fsrPipelineLayout, 0, 1, &g_vk.fsrDescSets[f], 0, nullptr);
            vkCmdDispatch(cmd, static_cast<uint32_t>((outW + 7) / 8), static_cast<uint32_t>((outH + 7) / 8), 1);

            finalSrcImg = reinterpret_cast<VkImage>(g_vk.upscaleOutImg.handle);
            usedUpscaler = true;
        }
    }

    // 3. Transition finalSrcImg -> TRANSFER_SRC_OPTIMAL, swapchain image -> TRANSFER_DST_OPTIMAL
    VkImageMemoryBarrier barriers[2] = {};
    barriers[0] = srcToDst;
    barriers[0].image = finalSrcImg;
    barriers[0].oldLayout = usedUpscaler ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barriers[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barriers[0].srcAccessMask = usedUpscaler ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_TRANSFER_WRITE_BIT;
    barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

    barriers[1] = srcToDst;
    barriers[1].image = g_vk.swapchainImages[imageIndex];
    barriers[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barriers[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barriers[1].srcAccessMask = 0;
    barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, usedUpscaler ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);

    // 4. Copy or Blit finalSrcImg -> swapchain image
    const int finalW = usedUpscaler ? outW : w;
    const int finalH = usedUpscaler ? outH : h;
    if (!usedUpscaler && static_cast<uint32_t>(finalW) == g_vk.swapchainExtent.width &&
        static_cast<uint32_t>(finalH) == g_vk.swapchainExtent.height &&
        g_vk.swapchainFormat == VK_FORMAT_B8G8R8A8_UNORM)
    {
        VkImageCopy copy = {};
        copy.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        copy.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        copy.extent = { static_cast<uint32_t>(finalW), static_cast<uint32_t>(finalH), 1 };
        vkCmdCopyImage(cmd, finalSrcImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       g_vk.swapchainImages[imageIndex], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    }
    else
    {
        VkImageBlit blit = {};
        blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        blit.srcOffsets[1] = { finalW, finalH, 1 };
        blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        blit.dstOffsets[1] = { static_cast<int32_t>(g_vk.swapchainExtent.width), static_cast<int32_t>(g_vk.swapchainExtent.height), 1 };
        vkCmdBlitImage(cmd, finalSrcImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       g_vk.swapchainImages[imageIndex], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    }

    // 4. Transition swapchain image -> PRESENT_SRC_KHR
    VkImageMemoryBarrier toPresent = srcToDst;
    toPresent.image = g_vk.swapchainImages[imageIndex];
    toPresent.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toPresent.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    toPresent.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toPresent.dstAccessMask = 0;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &toPresent);

    vkEndCommandBuffer(cmd);

    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &g_vk.imageAvailable[f];
    si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &g_vk.renderFinished[f];
    if (vkQueueSubmit(g_vk.graphicsQueue, 1, &si, g_vk.inFlight[f]) != VK_SUCCESS)
        return false;

    VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &g_vk.renderFinished[f];
    pi.swapchainCount = 1;
    pi.pSwapchains = &g_vk.swapchain;
    pi.pImageIndices = &imageIndex;
    VkResult pres = vkQueuePresentKHR(g_vk.presentQueue, &pi);
    if (pres == VK_ERROR_OUT_OF_DATE_KHR || pres == VK_SUBOPTIMAL_KHR)
        R_Vk_Resize(w, h);

    g_vk.currentFrame = (f + 1) % kMaxFramesInFlight;
    ++g_vk.presentedFrames;
    g_vk.frameDraws = 0;
    return true;
}

void R_Vk_MirrorBuffer(const void *d3dKey, uint64_t size, bool isIndex)
{
    if (!g_vk.initialized || !d3dKey || size == 0)
        return;
    if (g_vk.mirroredBuffers.find(d3dKey) != g_vk.mirroredBuffers.end())
        return;
    R_Vk_Buffer buf = {};
    const uint32_t usage = (isIndex ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT : VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)
                         | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (R_Vk_CreateBuffer(size, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, buf))
        g_vk.mirroredBuffers[d3dKey] = buf;
}

uint64_t R_Vk_CreateShaderModuleFromSM3(const uint32_t *sm3Bytecode, const char *debugName, bool *outIsPixelShader)
{
    if (!g_vk.initialized || !sm3Bytecode)
        return 0;
    std::string glsl;
    bool isPs = false;
    if (!R_Vk_TranslateSM3ToGLSL(sm3Bytecode, glsl, isPs))
        return 0;
    if (outIsPixelShader)
        *outIsPixelShader = isPs;

    std::vector<uint32_t> spirv;
    if (!R_Vk_CompileGLSL(isPs, glsl.c_str(), debugName, spirv))
        return 0;

    VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    smci.codeSize = spirv.size() * sizeof(uint32_t);
    smci.pCode = spirv.data();
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(g_vk.device, &smci, nullptr, &mod) != VK_SUCCESS)
        return 0;
    return reinterpret_cast<uint64_t>(mod);
}

void R_Vk_DestroyShaderModule(uint64_t shaderModuleHandle)
{
    if (g_vk.device != VK_NULL_HANDLE && shaderModuleHandle)
        vkDestroyShaderModule(g_vk.device, reinterpret_cast<VkShaderModule>(shaderModuleHandle), nullptr);
}

void R_Vk_ReleaseD3DResources()
{
    if (g_vk.device != VK_NULL_HANDLE)
        vkDeviceWaitIdle(g_vk.device);
    if (g_vk.d3d3dSurf) { g_vk.d3d3dSurf->Release(); g_vk.d3d3dSurf = nullptr; }
    if (g_vk.d3d3dTex) { g_vk.d3d3dTex->Release(); g_vk.d3d3dTex = nullptr; }
    if (g_vk.d3dSysMemSurf) { g_vk.d3dSysMemSurf->Release(); g_vk.d3dSysMemSurf = nullptr; }
    if (g_vk.d3dSharedSurf) { g_vk.d3dSharedSurf->Release(); g_vk.d3dSharedSurf = nullptr; }
    if (g_vk.d3dSharedTex) { g_vk.d3dSharedTex->Release(); g_vk.d3dSharedTex = nullptr; }
    if (g_vk.d3dSharedSurf2) { g_vk.d3dSharedSurf2->Release(); g_vk.d3dSharedSurf2 = nullptr; }
    if (g_vk.d3dSharedTex2) { g_vk.d3dSharedTex2->Release(); g_vk.d3dSharedTex2 = nullptr; }
    g_vk.d3dPrevCopyValid = false;
    g_vk.presentW = 0; // the next present makes them again
    g_vk.presentH = 0;
}

void R_Vk_Shutdown()
{
    if (g_vk.device != VK_NULL_HANDLE)
        vkDeviceWaitIdle(g_vk.device);

    for (VkSemaphore s : g_vk.imageAvailable)
        if (s != VK_NULL_HANDLE)
            vkDestroySemaphore(g_vk.device, s, nullptr);
    for (VkSemaphore s : g_vk.renderFinished)
        if (s != VK_NULL_HANDLE)
            vkDestroySemaphore(g_vk.device, s, nullptr);
    for (VkFence fn : g_vk.inFlight)
        if (fn != VK_NULL_HANDLE)
            vkDestroyFence(g_vk.device, fn, nullptr);
    g_vk.imageAvailable.clear();
    g_vk.renderFinished.clear();
    g_vk.inFlight.clear();

    if (g_vk.commandPool != VK_NULL_HANDLE)
    {
        vkDestroyCommandPool(g_vk.device, g_vk.commandPool, nullptr);
        g_vk.commandPool = VK_NULL_HANDLE;
    }
    g_vk.commandBuffers.clear();

    if (g_vk.d3d3dSurf) { g_vk.d3d3dSurf->Release(); g_vk.d3d3dSurf = nullptr; }
    if (g_vk.d3d3dTex) { g_vk.d3d3dTex->Release(); g_vk.d3d3dTex = nullptr; }
    if (g_vk.d3dSysMemSurf) { g_vk.d3dSysMemSurf->Release(); g_vk.d3dSysMemSurf = nullptr; }
    if (g_vk.d3dSharedSurf) { g_vk.d3dSharedSurf->Release(); g_vk.d3dSharedSurf = nullptr; }
    if (g_vk.d3dSharedTex) { g_vk.d3dSharedTex->Release(); g_vk.d3dSharedTex = nullptr; }
    if (g_vk.d3dSharedSurf2) { g_vk.d3dSharedSurf2->Release(); g_vk.d3dSharedSurf2 = nullptr; }
    if (g_vk.d3dSharedTex2) { g_vk.d3dSharedTex2->Release(); g_vk.d3dSharedTex2 = nullptr; }
    g_vk.d3dPrevCopyValid = false;
    R_Vk_DestroyImage(g_vk.presentSrcImg);
    for (int i = 0; i < kMaxFramesInFlight; ++i)
    {
        if (g_vk.presentMapped[i] && g_vk.presentStaging[i].memory)
            vkUnmapMemory(g_vk.device, reinterpret_cast<VkDeviceMemory>(g_vk.presentStaging[i].memory));
        g_vk.presentMapped[i] = nullptr;
        R_Vk_DestroyBuffer(g_vk.presentStaging[i]);
    }
    g_vk.presentW = 0;
    g_vk.presentH = 0;

    for (auto &kv : g_vk.pipelineCache)
        if (kv.second != VK_NULL_HANDLE)
            vkDestroyPipeline(g_vk.device, kv.second, nullptr);
    g_vk.pipelineCache.clear();
    for (auto &kv : g_vk.vsCache)
        R_Vk_DestroyShaderModule(kv.second);
    g_vk.vsCache.clear();
    for (auto &kv : g_vk.psCache)
        R_Vk_DestroyShaderModule(kv.second);
    g_vk.psCache.clear();
    for (auto &kv : g_vk.mirroredBuffers)
        R_Vk_DestroyBuffer(kv.second);
    g_vk.mirroredBuffers.clear();

#ifdef BO1Z_HAS_XESS
    if (g_vk.xessCtx)
    {
        xessDestroyContext(g_vk.xessCtx);
        g_vk.xessCtx = nullptr;
        g_vk.xessReady = false;
    }
#endif
    if (g_vk.fsrComputePipeline != VK_NULL_HANDLE)
    {
        vkDestroyPipeline(g_vk.device, g_vk.fsrComputePipeline, nullptr);
        g_vk.fsrComputePipeline = VK_NULL_HANDLE;
    }
    if (g_vk.fsrPipelineLayout != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(g_vk.device, g_vk.fsrPipelineLayout, nullptr);
        g_vk.fsrPipelineLayout = VK_NULL_HANDLE;
    }
    if (g_vk.fsrDescLayout != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorSetLayout(g_vk.device, g_vk.fsrDescLayout, nullptr);
        g_vk.fsrDescLayout = VK_NULL_HANDLE;
    }
    R_Vk_DestroyImage(g_vk.upscaleOutImg);
    R_Vk_DestroyImage(g_vk.depthFallbackImg);
    for (int i = 0; i < kMaxFramesInFlight; ++i)
    {
        if (g_vk.fsrParamsMapped[i] && g_vk.fsrParamsUbo[i].memory)
            vkUnmapMemory(g_vk.device, reinterpret_cast<VkDeviceMemory>(g_vk.fsrParamsUbo[i].memory));
        g_vk.fsrParamsMapped[i] = nullptr;
        R_Vk_DestroyBuffer(g_vk.fsrParamsUbo[i]);
    }
    for (auto &ds : g_vk.fsrDescSets)
        ds = VK_NULL_HANDLE;

    if (g_vk.motionComputePipeline != VK_NULL_HANDLE)
    {
        vkDestroyPipeline(g_vk.device, g_vk.motionComputePipeline, nullptr);
        g_vk.motionComputePipeline = VK_NULL_HANDLE;
    }
    if (g_vk.motionPipelineLayout != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(g_vk.device, g_vk.motionPipelineLayout, nullptr);
        g_vk.motionPipelineLayout = VK_NULL_HANDLE;
    }
    if (g_vk.motionDescLayout != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorSetLayout(g_vk.device, g_vk.motionDescLayout, nullptr);
        g_vk.motionDescLayout = VK_NULL_HANDLE;
    }
    R_Vk_DestroyImage(g_vk.motionVectorImage);
    R_Vk_DestroyBuffer(g_vk.motionParamsUbo);
    R_Vk_DestroyImage(g_vk.fallbackWhite);

    if (g_vk.linearSampler != VK_NULL_HANDLE)
    {
        vkDestroySampler(g_vk.device, g_vk.linearSampler, nullptr);
        g_vk.linearSampler = VK_NULL_HANDLE;
    }
    if (g_vk.descriptorPool != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorPool(g_vk.device, g_vk.descriptorPool, nullptr);
        g_vk.descriptorPool = VK_NULL_HANDLE;
    }

    if (g_vk.defaultPipelineLayout != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(g_vk.device, g_vk.defaultPipelineLayout, nullptr);
        g_vk.defaultPipelineLayout = VK_NULL_HANDLE;
    }
    if (g_vk.defaultDescLayout != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorSetLayout(g_vk.device, g_vk.defaultDescLayout, nullptr);
        g_vk.defaultDescLayout = VK_NULL_HANDLE;
    }

    DestroySwapchainResources();

    if (g_vk.device != VK_NULL_HANDLE)
    {
        vkDestroyDevice(g_vk.device, nullptr);
        g_vk.device = VK_NULL_HANDLE;
    }
    if (g_vk.surface != VK_NULL_HANDLE)
    {
        vkDestroySurfaceKHR(g_vk.instance, g_vk.surface, nullptr);
        g_vk.surface = VK_NULL_HANDLE;
    }
    if (g_vk.instance != VK_NULL_HANDLE)
    {
        vkDestroyInstance(g_vk.instance, nullptr);
        g_vk.instance = VK_NULL_HANDLE;
    }
    g_vk.physicalDevice = VK_NULL_HANDLE;
    g_vk.initialized = false;
}

#else

bool R_Vk_IsEnabled() { return false; }
bool R_Vk_IsInitialized() { return false; }
bool R_Vk_Init(HWND, int, int) { return false; }
bool R_Vk_Resize(int, int) { return false; }
bool R_Vk_RenderClearFrame(float, float, float, float) { return false; }
void R_Vk_Shutdown() {}
void R_Vk_ReleaseD3DResources() {}
const char *R_Vk_GetDeviceName() { return "Unavailable"; }
uint32_t R_Vk_TranslateD3DFormat(uint32_t) { return 0; }
bool R_Vk_CreateBuffer(uint64_t, uint32_t, uint32_t, R_Vk_Buffer &) { return false; }
bool R_Vk_UploadBuffer(const R_Vk_Buffer &, const void *, uint64_t) { return false; }
void R_Vk_DestroyBuffer(R_Vk_Buffer &) {}
bool R_Vk_CreateImage(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, R_Vk_Image &) { return false; }
bool R_Vk_UploadImage2D(const R_Vk_Image &, const void *, uint64_t) { return false; }
void R_Vk_DestroyImage(R_Vk_Image &) {}
bool R_Vk_CompileGLSL(bool, const char *, const char *, std::vector<uint32_t> &) { return false; }
bool R_Vk_CompileComputeGLSL(const char *, const char *, std::vector<uint32_t> &) { return false; }
uint64_t R_Vk_CreateShaderModuleFromSM3(const uint32_t *, const char *, bool *) { return 0; }
void R_Vk_DestroyShaderModule(uint64_t) {}
uint64_t R_Vk_GetOrCreatePipeline(const R_Vk_PipelineDesc &) { return 0; }
bool R_Vk_DispatchMotionVectorsAndTAA(const float *, const float *, int, int) { return false; }
void R_Vk_BindVertexShader(const void *, const uint32_t *, const char *) {}
void R_Vk_BindPixelShader(const void *, const uint32_t *, const char *) {}
void R_Vk_RecordDrawIndexed(uint32_t, uint32_t, uint32_t) {}
void R_Vk_EndFrameAndPresent() {}
void R_Vk_Apply3DRenderScale(void *) {}
bool R_Vk_PresentD3D9Backbuffer(void *) { return false; }
void R_Vk_MirrorBuffer(const void *, uint64_t, bool) {}

#endif
