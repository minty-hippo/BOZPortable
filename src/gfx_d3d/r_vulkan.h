#pragma once

#include <Windows.h>
#include <cstdint>
#include <vector>

struct R_Vk_Buffer
{
    uint64_t handle = 0; // VkBuffer
    uint64_t memory = 0; // VkDeviceMemory
    uint64_t size = 0;
};

struct R_Vk_Image
{
    uint64_t handle = 0; // VkImage
    uint64_t memory = 0; // VkDeviceMemory
    uint64_t view = 0;   // VkImageView
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mipLevels = 1;
    uint32_t vkFormat = 0;
};

// Experimental native Vulkan backend (Milestones 1 & 2: device, swapchain, RHI buffers/images, shaderc + SM3->SPIR-V).
bool R_Vk_IsEnabled();
bool R_Vk_IsInitialized();
bool R_Vk_Init(HWND hwnd, int width, int height);
bool R_Vk_Resize(int width, int height);
bool R_Vk_RenderClearFrame(float r, float g, float b, float a);
void R_Vk_Shutdown();
// releases the Direct3D 9 surfaces the Vulkan presenter copies through (default pool): a device Reset fails while any
// default-pool resource exists. They are made again on the next present.
void R_Vk_ReleaseD3DResources();
const char *R_Vk_GetDeviceName();

// RHI format & resource helpers
uint32_t R_Vk_TranslateD3DFormat(uint32_t d3dFormat);
bool R_Vk_CreateBuffer(uint64_t size, uint32_t usageFlags, uint32_t memProps, R_Vk_Buffer &outBuf);
bool R_Vk_UploadBuffer(const R_Vk_Buffer &dstBuf, const void *data, uint64_t size);
void R_Vk_DestroyBuffer(R_Vk_Buffer &buf);

bool R_Vk_CreateImage(uint32_t width, uint32_t height, uint32_t mipLevels, uint32_t vkFormat, uint32_t usageFlags, uint32_t aspectMask, R_Vk_Image &outImg);
bool R_Vk_UploadImage2D(const R_Vk_Image &dstImg, const void *rgbaOrRawData, uint64_t dataSize);
void R_Vk_DestroyImage(R_Vk_Image &img);

// Shader compilation & SM3->SPIR-V translation
bool R_Vk_CompileGLSL(bool isPixelShader, const char *glslSource, const char *debugName, std::vector<uint32_t> &outSpirv);
bool R_Vk_CompileComputeGLSL(const char *glslSource, const char *debugName, std::vector<uint32_t> &outSpirv);
uint64_t R_Vk_CreateShaderModuleFromSM3(const uint32_t *sm3Bytecode, const char *debugName, bool *outIsPixelShader = nullptr);
void R_Vk_DestroyShaderModule(uint64_t shaderModuleHandle);

// Pipeline cache, descriptor pool, and motion-vector / temporal-AA compute pipeline
struct R_Vk_PipelineDesc
{
    uint64_t vsModule = 0;
    uint64_t psModule = 0;
    uint32_t vertexStride = 32;
    bool depthTest = true;
    bool depthWrite = true;
    bool alphaBlend = false;
    bool cullBack = true;
};

uint64_t R_Vk_GetOrCreatePipeline(const R_Vk_PipelineDesc &desc);
bool R_Vk_DispatchMotionVectorsAndTAA(const float *invCurrViewProj, const float *prevViewProj, int width, int height);

// Live draw/shader/buffer routing hooks
void R_Vk_BindVertexShader(const void *key, const uint32_t *bytecode, const char *name);
void R_Vk_BindPixelShader(const void *key, const uint32_t *bytecode, const char *name);
void R_Vk_RecordDrawIndexed(uint32_t indexCount, uint32_t baseVertex, uint32_t startIndex);
void R_Vk_EndFrameAndPresent();
void R_Vk_Apply3DRenderScale(void *d3dDevice9);
float R_Vk_GetDynamicRenderScale();
bool R_Vk_PresentD3D9Backbuffer(void *d3dDevice9);
void R_Vk_MirrorBuffer(const void *d3dKey, uint64_t size, bool isIndex);


