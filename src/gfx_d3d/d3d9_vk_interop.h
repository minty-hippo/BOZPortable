// BOZportable: the Direct3D 9 <-> Vulkan interop interfaces of DXVK 2.6 (src/d3d9/d3d9_interfaces.h; zlib licence).
// DXVK answers them, and so does the game's native Vulkan renderer (src/vulkan), so the upscalers
// (r_dxvk_upscale.cpp) run on either.
#pragma once
#include <d3d9.h>
#include <vulkan/vulkan.h>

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


// Other compilers ignore __declspec(uuid): give __uuidof() these interfaces' IDs the way DXVK-Native's (and MinGW's)
// headers declare theirs (DECLARE_UUIDOF_HELPER / __CRT_UUID_DECL), so Linux and Android builds of the native renderer link
#if !defined(_MSC_VER) && defined(DECLARE_UUIDOF_HELPER)
#define BO1_INTEROP_UUID DECLARE_UUIDOF_HELPER
#elif !defined(_MSC_VER) && defined(__CRT_UUID_DECL)
#define BO1_INTEROP_UUID __CRT_UUID_DECL
#endif
#ifdef BO1_INTEROP_UUID
BO1_INTEROP_UUID(ID3D9VkInteropInterface, 0x3461a81b, 0xce41, 0x485b, 0xb6, 0xb5, 0xfc, 0xf0, 0x8b, 0xa6, 0xa6, 0xbd)
BO1_INTEROP_UUID(ID3D9VkInteropTexture, 0xd56344f5, 0x8d35, 0x46fd, 0x80, 0x6d, 0x94, 0xc3, 0x51, 0xb4, 0x72, 0xc1)
BO1_INTEROP_UUID(ID3D9VkInteropDevice, 0x2eaa4b89, 0x0107, 0x4bdb, 0x87, 0xf7, 0x0f, 0x54, 0x1c, 0x49, 0x3c, 0xe0)
#endif
