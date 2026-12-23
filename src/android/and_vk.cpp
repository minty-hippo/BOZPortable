// BOZportable for Android: the Vulkan 1.2 / 1.3 functions the native renderer (src/vulkan) calls directly.
//
// Android's libvulkan.so exports only the Vulkan 1.0 / 1.1 entry points to an app built for API level 29, so these
// don't link. They are defined here instead, each one calling through a pointer that BO1And_VkLoadDevice fills from the
// device once vk_context.cpp has made it (the core name, or the same function under its KHR / EXT extension name on a
// driver that offers the feature as an extension). The renderer only runs on a device that has them all (Vulkan 1.3 with
// push descriptors); without one it falls back before drawing anything.
#include <vulkan/vulkan.h>
#include <android/log.h>
#include <string>

namespace
{
template <typename T>
void Load(VkDevice dev, T &fn, const char *name)
{
    fn = (T)vkGetDeviceProcAddr(dev, name);
    for (const char *suffix : { "KHR", "EXT" })
    {
        if (fn)
            break;
        fn = (T)vkGetDeviceProcAddr(dev, (std::string(name) + suffix).c_str());
    }
    if (!fn)
        __android_log_print(ANDROID_LOG_WARN, "BOZportable", "Vulkan: the device has no %s", name);
}

PFN_vkCmdBeginRendering p_vkCmdBeginRendering;
PFN_vkCmdEndRendering p_vkCmdEndRendering;
PFN_vkCmdPipelineBarrier2 p_vkCmdPipelineBarrier2;
PFN_vkCmdSetCullMode p_vkCmdSetCullMode;
PFN_vkCmdSetDepthBiasEnable p_vkCmdSetDepthBiasEnable;
PFN_vkCmdSetDepthBoundsTestEnable p_vkCmdSetDepthBoundsTestEnable;
PFN_vkCmdSetDepthCompareOp p_vkCmdSetDepthCompareOp;
PFN_vkCmdSetDepthTestEnable p_vkCmdSetDepthTestEnable;
PFN_vkCmdSetDepthWriteEnable p_vkCmdSetDepthWriteEnable;
PFN_vkCmdSetFrontFace p_vkCmdSetFrontFace;
PFN_vkCmdSetPrimitiveRestartEnable p_vkCmdSetPrimitiveRestartEnable;
PFN_vkCmdSetPrimitiveTopology p_vkCmdSetPrimitiveTopology;
PFN_vkCmdSetStencilOp p_vkCmdSetStencilOp;
PFN_vkCmdSetStencilTestEnable p_vkCmdSetStencilTestEnable;
PFN_vkCmdWriteTimestamp2 p_vkCmdWriteTimestamp2;
PFN_vkGetSemaphoreCounterValue p_vkGetSemaphoreCounterValue;
PFN_vkQueueSubmit2 p_vkQueueSubmit2;
PFN_vkWaitSemaphores p_vkWaitSemaphores;
} // namespace

void BO1And_VkLoadDevice(VkDevice dev)
{
    Load(dev, p_vkCmdBeginRendering, "vkCmdBeginRendering");
    Load(dev, p_vkCmdEndRendering, "vkCmdEndRendering");
    Load(dev, p_vkCmdPipelineBarrier2, "vkCmdPipelineBarrier2");
    Load(dev, p_vkCmdSetCullMode, "vkCmdSetCullMode");
    Load(dev, p_vkCmdSetDepthBiasEnable, "vkCmdSetDepthBiasEnable");
    Load(dev, p_vkCmdSetDepthBoundsTestEnable, "vkCmdSetDepthBoundsTestEnable");
    Load(dev, p_vkCmdSetDepthCompareOp, "vkCmdSetDepthCompareOp");
    Load(dev, p_vkCmdSetDepthTestEnable, "vkCmdSetDepthTestEnable");
    Load(dev, p_vkCmdSetDepthWriteEnable, "vkCmdSetDepthWriteEnable");
    Load(dev, p_vkCmdSetFrontFace, "vkCmdSetFrontFace");
    Load(dev, p_vkCmdSetPrimitiveRestartEnable, "vkCmdSetPrimitiveRestartEnable");
    Load(dev, p_vkCmdSetPrimitiveTopology, "vkCmdSetPrimitiveTopology");
    Load(dev, p_vkCmdSetStencilOp, "vkCmdSetStencilOp");
    Load(dev, p_vkCmdSetStencilTestEnable, "vkCmdSetStencilTestEnable");
    Load(dev, p_vkCmdWriteTimestamp2, "vkCmdWriteTimestamp2");
    Load(dev, p_vkGetSemaphoreCounterValue, "vkGetSemaphoreCounterValue");
    Load(dev, p_vkQueueSubmit2, "vkQueueSubmit2");
    Load(dev, p_vkWaitSemaphores, "vkWaitSemaphores");
}

extern "C" {
VKAPI_ATTR void VKAPI_CALL vkCmdBeginRendering(VkCommandBuffer cb, const VkRenderingInfo *info)
{
    p_vkCmdBeginRendering(cb, info);
}
VKAPI_ATTR void VKAPI_CALL vkCmdEndRendering(VkCommandBuffer cb)
{
    p_vkCmdEndRendering(cb);
}
VKAPI_ATTR void VKAPI_CALL vkCmdPipelineBarrier2(VkCommandBuffer cb, const VkDependencyInfo *dep)
{
    p_vkCmdPipelineBarrier2(cb, dep);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetCullMode(VkCommandBuffer cb, VkCullModeFlags mode)
{
    p_vkCmdSetCullMode(cb, mode);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBiasEnable(VkCommandBuffer cb, VkBool32 on)
{
    p_vkCmdSetDepthBiasEnable(cb, on);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBoundsTestEnable(VkCommandBuffer cb, VkBool32 on)
{
    p_vkCmdSetDepthBoundsTestEnable(cb, on);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthCompareOp(VkCommandBuffer cb, VkCompareOp op)
{
    p_vkCmdSetDepthCompareOp(cb, op);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthTestEnable(VkCommandBuffer cb, VkBool32 on)
{
    p_vkCmdSetDepthTestEnable(cb, on);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthWriteEnable(VkCommandBuffer cb, VkBool32 on)
{
    p_vkCmdSetDepthWriteEnable(cb, on);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetFrontFace(VkCommandBuffer cb, VkFrontFace face)
{
    p_vkCmdSetFrontFace(cb, face);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetPrimitiveRestartEnable(VkCommandBuffer cb, VkBool32 on)
{
    p_vkCmdSetPrimitiveRestartEnable(cb, on);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetPrimitiveTopology(VkCommandBuffer cb, VkPrimitiveTopology topology)
{
    p_vkCmdSetPrimitiveTopology(cb, topology);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilOp(VkCommandBuffer cb, VkStencilFaceFlags faces, VkStencilOp failOp,
                                             VkStencilOp passOp, VkStencilOp depthFailOp, VkCompareOp compareOp)
{
    p_vkCmdSetStencilOp(cb, faces, failOp, passOp, depthFailOp, compareOp);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilTestEnable(VkCommandBuffer cb, VkBool32 on)
{
    p_vkCmdSetStencilTestEnable(cb, on);
}
VKAPI_ATTR void VKAPI_CALL vkCmdWriteTimestamp2(VkCommandBuffer cb, VkPipelineStageFlags2 stage, VkQueryPool pool,
                                                uint32_t query)
{
    p_vkCmdWriteTimestamp2(cb, stage, pool, query);
}
VKAPI_ATTR VkResult VKAPI_CALL vkGetSemaphoreCounterValue(VkDevice dev, VkSemaphore sem, uint64_t *value)
{
    return p_vkGetSemaphoreCounterValue(dev, sem, value);
}
VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence)
{
    return p_vkQueueSubmit2(queue, count, submits, fence);
}
VKAPI_ATTR VkResult VKAPI_CALL vkWaitSemaphores(VkDevice dev, const VkSemaphoreWaitInfo *info, uint64_t timeout)
{
    return p_vkWaitSemaphores(dev, info, timeout);
}
}
