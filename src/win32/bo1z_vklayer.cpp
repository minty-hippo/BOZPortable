// BOZportable: a small Vulkan layer for the Vulkan (DXVK) renderer.
//
// DXVK makes its Vulkan device with the features Direct3D 9 needs. Intel XeSS, which the game runs on that same device
// (r_dxvk_upscale.cpp), needs a few more: storage images written without a format, VK_EXT_mutable_descriptor_type,
// 8-bit shader integers, scalar block layout and integer dot products. Without them XeSS's temporal pass is undefined
// (a garbled picture). This layer adds them to the device DXVK makes, where the GPU has them, and changes nothing
// else. The game turns it on for itself only (R_CreateDxvk: a manifest next to DXVK and the loader's
// VK_ADD_LAYER_PATH / VK_INSTANCE_LAYERS environment variables in its own process).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#define VK_NO_PROTOTYPES // this file defines vkGetInstanceProcAddr / vkGetDeviceProcAddr itself (the layer's)
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#define BO1Z_LAYER_EXPORT extern "C" __declspec(dllexport)

namespace
{
struct InstanceData
{
    VkInstance instance = VK_NULL_HANDLE;
    PFN_vkGetInstanceProcAddr next = nullptr;
};

std::mutex g_mx;
std::unordered_map<void *, InstanceData> g_instances;          // by dispatch key (an instance's and its GPUs')
std::unordered_map<void *, PFN_vkGetDeviceProcAddr> g_devices; // by dispatch key

void *Key(const void *handle)
{
    return *(void *const *)handle;
}

void Log(const char *text)
{
    OutputDebugStringA(text);
}

VKAPI_ATTR VkResult VKAPI_CALL Layer_CreateInstance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *alloc,
                                                    VkInstance *out)
{
    auto *link = (VkLayerInstanceCreateInfo *)info->pNext;
    while (link && !(link->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && link->function == VK_LAYER_LINK_INFO))
        link = (VkLayerInstanceCreateInfo *)link->pNext;
    if (!link)
        return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr next = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    auto create = (PFN_vkCreateInstance)next(VK_NULL_HANDLE, "vkCreateInstance");
    if (!create)
        return VK_ERROR_INITIALIZATION_FAILED;
    const VkResult r = create(info, alloc, out);
    if (r == VK_SUCCESS)
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_instances[Key(*out)] = { *out, next };
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL Layer_DestroyInstance(VkInstance instance, const VkAllocationCallbacks *alloc)
{
    InstanceData data;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        auto it = g_instances.find(Key(instance));
        if (it == g_instances.end())
            return;
        data = it->second;
        g_instances.erase(it);
    }
    if (auto destroy = (PFN_vkDestroyInstance)data.next(instance, "vkDestroyInstance"))
        destroy(instance, alloc);
}

template <typename T> T *FindInChain(const void *chain, VkStructureType type)
{
    for (auto *s = (VkBaseOutStructure *)chain; s; s = s->pNext)
        if (s->sType == type)
            return (T *)s;
    return nullptr;
}

VKAPI_ATTR VkResult VKAPI_CALL Layer_CreateDevice(VkPhysicalDevice gpu, const VkDeviceCreateInfo *info,
                                                  const VkAllocationCallbacks *alloc, VkDevice *out)
{
    auto *link = (VkLayerDeviceCreateInfo *)info->pNext;
    while (link && !(link->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && link->function == VK_LAYER_LINK_INFO))
        link = (VkLayerDeviceCreateInfo *)link->pNext;
    if (!link)
        return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr nextGipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr nextGdpa = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;

    InstanceData inst;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        auto it = g_instances.find(Key(gpu));
        if (it != g_instances.end())
            inst = it->second;
    }
    auto create = (PFN_vkCreateDevice)nextGipa(inst.instance, "vkCreateDevice");
    if (!create)
        return VK_ERROR_INITIALIZATION_FAILED;

    // what the GPU has
    auto getFeatures2 = (PFN_vkGetPhysicalDeviceFeatures2)nextGipa(inst.instance, "vkGetPhysicalDeviceFeatures2");
    auto enumExtensions = (PFN_vkEnumerateDeviceExtensionProperties)nextGipa(inst.instance, "vkEnumerateDeviceExtensionProperties");
    VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT hasMutable = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT };
    VkPhysicalDeviceVulkan13Features has13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &hasMutable };
    VkPhysicalDeviceVulkan12Features has12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &has13 };
    VkPhysicalDeviceFeatures2 has = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &has12 };
    bool mutableExt = false;
    if (enumExtensions)
    {
        uint32_t n = 0;
        enumExtensions(gpu, nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> exts(n);
        enumExtensions(gpu, nullptr, &n, exts.data());
        for (const auto &e : exts)
            if (!strcmp(e.extensionName, VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME))
                mutableExt = true;
    }
    if (!mutableExt)
        has13.pNext = nullptr; // not asked about without the extension
    if (getFeatures2)
        getFeatures2(gpu, &has);

    // the device as asked for, plus XeSS's needs
    VkDeviceCreateInfo ci = *info;
    std::vector<const char *> extensions(info->ppEnabledExtensionNames, info->ppEnabledExtensionNames + info->enabledExtensionCount);
    bool haveMutableExt = false;
    for (const char *e : extensions)
        if (!strcmp(e, VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME))
            haveMutableExt = true;
    if (mutableExt && hasMutable.mutableDescriptorType && !haveMutableExt)
        extensions.push_back(VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME);
    ci.enabledExtensionCount = (uint32_t)extensions.size();
    ci.ppEnabledExtensionNames = extensions.data();

    VkPhysicalDeviceFeatures coreCopy = {};
    VkPhysicalDeviceFeatures *core = nullptr;
    if (auto *f2 = FindInChain<VkPhysicalDeviceFeatures2>(info->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2))
        core = &f2->features;
    else
    {
        if (info->pEnabledFeatures)
            coreCopy = *info->pEnabledFeatures;
        core = &coreCopy;
        ci.pEnabledFeatures = &coreCopy;
    }
    core->shaderStorageImageWriteWithoutFormat |= has.features.shaderStorageImageWriteWithoutFormat;
    core->shaderStorageImageReadWithoutFormat |= has.features.shaderStorageImageReadWithoutFormat;
    core->shaderStorageImageExtendedFormats |= has.features.shaderStorageImageExtendedFormats;

    // structs added to the chain when the caller has none (kept alive through the call)
    VkPhysicalDeviceVulkan12Features add12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    VkPhysicalDeviceVulkan13Features add13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT addMutable = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT };
    const void *chain = ci.pNext;
    if (auto *f = FindInChain<VkPhysicalDeviceVulkan12Features>(info->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES))
    {
        f->shaderInt8 |= has12.shaderInt8;
        f->scalarBlockLayout |= has12.scalarBlockLayout;
    }
    else if (!FindInChain<VkBaseOutStructure>(info->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES)
             && !FindInChain<VkBaseOutStructure>(info->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES))
    {
        add12.shaderInt8 = has12.shaderInt8;
        add12.scalarBlockLayout = has12.scalarBlockLayout;
        add12.pNext = (void *)chain;
        chain = &add12;
    }
    if (auto *f = FindInChain<VkPhysicalDeviceVulkan13Features>(info->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES))
        f->shaderIntegerDotProduct |= has13.shaderIntegerDotProduct;
    else if (!FindInChain<VkBaseOutStructure>(info->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_FEATURES))
    {
        add13.shaderIntegerDotProduct = has13.shaderIntegerDotProduct;
        add13.pNext = (void *)chain;
        chain = &add13;
    }
    if (mutableExt && hasMutable.mutableDescriptorType)
    {
        if (auto *f = FindInChain<VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT>(
                info->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT))
            f->mutableDescriptorType = VK_TRUE;
        else
        {
            addMutable.mutableDescriptorType = VK_TRUE;
            addMutable.pNext = (void *)chain;
            chain = &addMutable;
        }
    }
    ci.pNext = chain;

    const VkResult r = create(gpu, &ci, alloc, out);
    if (r == VK_SUCCESS)
    {
        {
            std::lock_guard<std::mutex> lk(g_mx);
            g_devices[Key(*out)] = nextGdpa;
        }
        // the game checks this before running XeSS's temporal upscale on DXVK's device
        const bool complete = has.features.shaderStorageImageWriteWithoutFormat && has12.shaderInt8 && has12.scalarBlockLayout
                           && has13.shaderIntegerDotProduct && mutableExt && hasMutable.mutableDescriptorType;
        SetEnvironmentVariableA("BO1Z_VKLAYER_XESS", complete ? "1" : "partial");
        Log(complete ? "bo1z_vklayer: device made with XeSS's features\n"
                     : "bo1z_vklayer: device made; the GPU lacks some of XeSS's features\n");
    }
    else
    {
        // the extra features were refused: make the device as asked
        Log("bo1z_vklayer: the device with XeSS's features failed; made as asked\n");
        const VkResult r2 = create(gpu, info, alloc, out);
        if (r2 == VK_SUCCESS)
        {
            std::lock_guard<std::mutex> lk(g_mx);
            g_devices[Key(*out)] = nextGdpa;
        }
        return r2;
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL Layer_DestroyDevice(VkDevice device, const VkAllocationCallbacks *alloc)
{
    PFN_vkGetDeviceProcAddr next = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        auto it = g_devices.find(Key(device));
        if (it == g_devices.end())
            return;
        next = it->second;
        g_devices.erase(it);
    }
    if (auto destroy = (PFN_vkDestroyDevice)next(device, "vkDestroyDevice"))
        destroy(device, alloc);
}
} // namespace

BO1Z_LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char *name);

BO1Z_LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char *name)
{
    if (!strcmp(name, "vkGetInstanceProcAddr"))
        return (PFN_vkVoidFunction)&vkGetInstanceProcAddr;
    if (!strcmp(name, "vkGetDeviceProcAddr"))
        return (PFN_vkVoidFunction)&vkGetDeviceProcAddr;
    if (!strcmp(name, "vkCreateInstance"))
        return (PFN_vkVoidFunction)&Layer_CreateInstance;
    if (!strcmp(name, "vkDestroyInstance"))
        return (PFN_vkVoidFunction)&Layer_DestroyInstance;
    if (!strcmp(name, "vkCreateDevice"))
        return (PFN_vkVoidFunction)&Layer_CreateDevice;
    if (!strcmp(name, "vkDestroyDevice"))
        return (PFN_vkVoidFunction)&Layer_DestroyDevice;
    if (!instance)
        return nullptr;
    PFN_vkGetInstanceProcAddr next = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        auto it = g_instances.find(Key(instance));
        if (it != g_instances.end())
            next = it->second.next;
    }
    return next ? next(instance, name) : nullptr;
}

BO1Z_LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char *name)
{
    if (!strcmp(name, "vkGetDeviceProcAddr"))
        return (PFN_vkVoidFunction)&vkGetDeviceProcAddr;
    if (!strcmp(name, "vkDestroyDevice"))
        return (PFN_vkVoidFunction)&Layer_DestroyDevice;
    PFN_vkGetDeviceProcAddr next = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        auto it = g_devices.find(Key(device));
        if (it != g_devices.end())
            next = it->second;
    }
    return next ? next(device, name) : nullptr;
}

BO1Z_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *version)
{
    if (!version || version->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT)
        return VK_ERROR_INITIALIZATION_FAILED;
    if (version->loaderLayerInterfaceVersion >= 2)
    {
        version->pfnGetInstanceProcAddr = &vkGetInstanceProcAddr;
        version->pfnGetDeviceProcAddr = &vkGetDeviceProcAddr;
        version->pfnGetPhysicalDeviceProcAddr = nullptr;
        version->loaderLayerInterfaceVersion = 2;
    }
    return VK_SUCCESS;
}
