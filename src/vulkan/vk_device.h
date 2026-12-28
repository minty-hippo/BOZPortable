#include "vk_sgsr2.h"
// BOZportable native Vulkan renderer: the Direct3D 9 device.
#pragma once

#include "vk_objects.h"

#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <thread>
#include <unordered_map>

namespace bo1xr
{
struct EyeImage; // (VR: vr/bo1_xr_vk.h)
}

namespace bo1vk
{
void DbgSeq(const char *line);
class SwapChain;

// a graphics pipeline, built on a worker thread
struct Pipeline
{
    std::atomic<int> state{ 0 }; // 0 building, 1 ready, -1 failed
    VkPipeline pipe = VK_NULL_HANDLE;
};

// a vertex layout: the declaration matched to a vertex shader's inputs
struct Layout
{
    std::vector<VkVertexInputBindingDescription> bindings;
    std::vector<VkVertexInputAttributeDescription> attrs;
    VertexVariant variant; // the vertex shader's input types
    uint32_t streamsUsed = 0;
    uint64_t hash = 0;
};

class Device;
// DXVK's ID3D9VkInteropDevice, so the upscalers (r_dxvk_upscale.cpp) run on this renderer as they do on DXVK: they get
// the Vulkan handles, make images with extra usage, and submit their own work on the queue between this renderer's
class InteropDevice final : public ID3D9VkInteropDevice
{
  public:
    Device *d = nullptr;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **pp) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;
    void STDMETHODCALLTYPE GetVulkanHandles(VkInstance *inst, VkPhysicalDevice *phys, VkDevice *dev) override;
    void STDMETHODCALLTYPE GetSubmissionQueue(VkQueue *queue, uint32_t *index, uint32_t *family) override;
    void STDMETHODCALLTYPE TransitionTextureLayout(ID3D9VkInteropTexture *, const VkImageSubresourceRange *, VkImageLayout,
                                                   VkImageLayout) override {} // all images stay in GENERAL
    void STDMETHODCALLTYPE FlushRenderingCommands() override;
    void STDMETHODCALLTYPE LockSubmissionQueue() override;
    void STDMETHODCALLTYPE ReleaseSubmissionQueue() override
    {
        g_queueMx.unlock();
        g_devMx.unlock();
    }
    void STDMETHODCALLTYPE LockDevice() override { g_devMx.lock(); }
    void STDMETHODCALLTYPE UnlockDevice() override { g_devMx.unlock(); }
    bool STDMETHODCALLTYPE WaitForResource(IDirect3DResource9 *, DWORD) override;
    HRESULT STDMETHODCALLTYPE CreateImage(const D3D9VkExtImageDesc *desc, IDirect3DResource9 **out) override;
};

class Device final : public IDirect3DDevice9
{
  public:
    Device(IDirect3D9 *d3d, HWND window, DWORD behavior, const D3DPRESENT_PARAMETERS &pp);
    ~Device();

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;
    HRESULT STDMETHODCALLTYPE TestCooperativeLevel() override;
    UINT STDMETHODCALLTYPE GetAvailableTextureMem() override;
    HRESULT STDMETHODCALLTYPE EvictManagedResources() override;
    HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D9** ppD3D9) override;
    HRESULT STDMETHODCALLTYPE GetDeviceCaps(D3DCAPS9* pCaps) override;
    HRESULT STDMETHODCALLTYPE GetDisplayMode(UINT iSwapChain, D3DDISPLAYMODE* pMode) override;
    HRESULT STDMETHODCALLTYPE GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS *pParameters) override;
    HRESULT STDMETHODCALLTYPE SetCursorProperties(UINT XHotSpot, UINT YHotSpot, IDirect3DSurface9* pCursorBitmap) override;
    void STDMETHODCALLTYPE SetCursorPosition(int X,int Y, DWORD Flags) override;
    BOOL STDMETHODCALLTYPE ShowCursor(BOOL bShow) override;
    HRESULT STDMETHODCALLTYPE CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS* pPresentationParameters, IDirect3DSwapChain9** pSwapChain) override;
    HRESULT STDMETHODCALLTYPE GetSwapChain(UINT iSwapChain, IDirect3DSwapChain9** pSwapChain) override;
    UINT STDMETHODCALLTYPE GetNumberOfSwapChains() override;
    HRESULT STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS* pPresentationParameters) override;
    HRESULT STDMETHODCALLTYPE Present(const RECT *src_rect, const RECT *dst_rect, HWND dst_window_override, const RGNDATA *dirty_region) override;
    void FrameStats(); // every 300 frames: the frame log (timing, draws, the draw profile)
    // GPU time by phase of the scene (a "vk_gpuphases" file in the game folder, or BO1_VK_GPUPHASES=1): a timestamp
    // at each of the renderer's phase marks, per eye, averaged in the frame log
    void GpuPhase(int phase, int eye);
    // the engine's next draw is a full-screen filter: if it starts a rendering scope and overwrites every pixel of the
    // colour target (opaque, all channels, the whole target, no discard), the scope doesn't load the target's old
    // contents (a whole-target read from memory on a tiled GPU). BO1_VK_LOADALL=1: always loaded.
    void FullScreenNext(bool on) { m_fullScreenNext = on; } // (off again after the filter: never another draw's)
    bool m_fullScreenNext = false, m_passOverwrites = false;
    unsigned m_overwritePasses = 0;
    void GpuPhaseCollect(bool report);
    struct PhaseMark
    {
        uint64_t frame;
        uint32_t slot;
        int8_t phase, eye;
    };
    std::vector<PhaseMark> m_phaseMarks;
    double m_phaseMs[3][24] = {};
    unsigned m_phaseN[3][24] = {};
    uint64_t m_phaseFrames = 0;
    HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT iSwapChain, UINT iBackBuffer, D3DBACKBUFFER_TYPE Type, IDirect3DSurface9** ppBackBuffer) override;
    HRESULT STDMETHODCALLTYPE GetRasterStatus(UINT iSwapChain, D3DRASTER_STATUS* pRasterStatus) override;
    HRESULT STDMETHODCALLTYPE SetDialogBoxMode(BOOL bEnableDialogs) override;
    void STDMETHODCALLTYPE SetGammaRamp(UINT swapchain_idx, DWORD flags, const D3DGAMMARAMP *ramp) override;
    void STDMETHODCALLTYPE GetGammaRamp(UINT iSwapChain, D3DGAMMARAMP* pRamp) override;
    HRESULT STDMETHODCALLTYPE CreateTexture(UINT Width, UINT Height, UINT Levels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DTexture9** ppTexture, HANDLE* pSharedHandle) override;
    HRESULT STDMETHODCALLTYPE CreateVolumeTexture(UINT Width, UINT Height, UINT Depth, UINT Levels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DVolumeTexture9** ppVolumeTexture, HANDLE* pSharedHandle) override;
    HRESULT STDMETHODCALLTYPE CreateCubeTexture(UINT EdgeLength, UINT Levels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DCubeTexture9** ppCubeTexture, HANDLE* pSharedHandle) override;
    HRESULT STDMETHODCALLTYPE CreateVertexBuffer(UINT Length, DWORD Usage, DWORD FVF, D3DPOOL Pool, IDirect3DVertexBuffer9** ppVertexBuffer, HANDLE* pSharedHandle) override;
    HRESULT STDMETHODCALLTYPE CreateIndexBuffer(UINT Length, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DIndexBuffer9** ppIndexBuffer, HANDLE* pSharedHandle) override;
    HRESULT STDMETHODCALLTYPE CreateRenderTarget(UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, DWORD MultisampleQuality, BOOL Lockable, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle) override;
    HRESULT STDMETHODCALLTYPE CreateDepthStencilSurface(UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, DWORD MultisampleQuality, BOOL Discard, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle) override;
    HRESULT STDMETHODCALLTYPE UpdateSurface(IDirect3DSurface9 *src_surface, const RECT *src_rect, IDirect3DSurface9 *dst_surface, const POINT *dst_point) override;
    HRESULT STDMETHODCALLTYPE UpdateTexture(IDirect3DBaseTexture9* pSourceTexture, IDirect3DBaseTexture9* pDestinationTexture) override;
    HRESULT STDMETHODCALLTYPE GetRenderTargetData(IDirect3DSurface9* pRenderTarget, IDirect3DSurface9* pDestSurface) override;
    HRESULT STDMETHODCALLTYPE GetFrontBufferData(UINT iSwapChain, IDirect3DSurface9* pDestSurface) override;
    // Snapdragon GSR 1: src upscaled over all of dst (the scene upscale; vk_draw.cpp)
    bool UpscaleSgsr(IDirect3DSurface9 *src, IDirect3DSurface9 *dst, float edgeSharpness);
    // VR: a scope's view (src, whole) drawn as its lens's disc over dst (p: centre x y, radius x y in pixels; brightness,
    // the eye box's shadow offset x y, reticle on; vk_draw.cpp)
    bool ScopeOnLens(IDirect3DSurface9 *src, IDirect3DSurface9 *dst, const float p[10]);
    // Snapdragon GSR 2 (temporal): the scene's colour and depth (INTZ) upscaled over all of dst (vk_draw.cpp)
    bool UpscaleSgsr2(IDirect3DSurface9 *color, IDirect3DBaseTexture9 *depth, IDirect3DSurface9 *dst,
                      const ::BO1VkSgsr2Params &p);
    // foveated rendering: the scene's passes (viewW x viewH) shade coarser away from (cx, cy) (0..1 of the view):
    // full rate within inner, 2x2 to outer, 4x4 beyond (fractions of the view's height). slot: one rate image each
    // (the flat view, each eye); slot < 0: off
    void SetArmFade(bool on) { m_armFade = on; } // (VR arms: the next draws faded toward their cut edge)
    void SetFoveation(int slot, float cx, float cy, float inner, float outer, uint32_t viewW, uint32_t viewH);
    HRESULT STDMETHODCALLTYPE StretchRect(IDirect3DSurface9 *src_surface, const RECT *src_rect, IDirect3DSurface9 *dst_surface, const RECT *dst_rect, D3DTEXTUREFILTERTYPE filter) override;
    HRESULT STDMETHODCALLTYPE ColorFill(IDirect3DSurface9 *surface, const RECT *rect, D3DCOLOR color) override;
    HRESULT STDMETHODCALLTYPE CreateOffscreenPlainSurface(UINT Width, UINT Height, D3DFORMAT Format, D3DPOOL Pool, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle) override;
    HRESULT STDMETHODCALLTYPE SetRenderTarget(DWORD RenderTargetIndex, IDirect3DSurface9* pRenderTarget) override;
    HRESULT STDMETHODCALLTYPE GetRenderTarget(DWORD RenderTargetIndex, IDirect3DSurface9** ppRenderTarget) override;
    HRESULT STDMETHODCALLTYPE SetDepthStencilSurface(IDirect3DSurface9* pNewZStencil) override;
    HRESULT STDMETHODCALLTYPE GetDepthStencilSurface(IDirect3DSurface9** ppZStencilSurface) override;
    HRESULT STDMETHODCALLTYPE BeginScene() override;
    HRESULT STDMETHODCALLTYPE EndScene() override;
    HRESULT STDMETHODCALLTYPE Clear(DWORD rect_count, const D3DRECT *rects, DWORD flags, D3DCOLOR color, float z, DWORD stencil) override;
    HRESULT STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE state, const D3DMATRIX *matrix) override;
    HRESULT STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE State, D3DMATRIX* pMatrix) override;
    HRESULT STDMETHODCALLTYPE MultiplyTransform(D3DTRANSFORMSTATETYPE state, const D3DMATRIX *matrix) override;
    HRESULT STDMETHODCALLTYPE SetViewport(const D3DVIEWPORT9 *viewport) override;
    HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT9* pViewport) override;
    HRESULT STDMETHODCALLTYPE SetMaterial(const D3DMATERIAL9 *material) override;
    HRESULT STDMETHODCALLTYPE GetMaterial(D3DMATERIAL9* pMaterial) override;
    HRESULT STDMETHODCALLTYPE SetLight(DWORD index, const D3DLIGHT9 *light) override;
    HRESULT STDMETHODCALLTYPE GetLight(DWORD Index, D3DLIGHT9*) override;
    HRESULT STDMETHODCALLTYPE LightEnable(DWORD Index, BOOL Enable) override;
    HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD Index, BOOL* pEnable) override;
    HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD index, const float *plane) override;
    HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD Index, float* pPlane) override;
    HRESULT STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE State, DWORD Value) override;
    HRESULT STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE State, DWORD* pValue) override;
    HRESULT STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE Type, IDirect3DStateBlock9** ppSB) override;
    HRESULT STDMETHODCALLTYPE BeginStateBlock() override;
    HRESULT STDMETHODCALLTYPE EndStateBlock(IDirect3DStateBlock9** ppSB) override;
    HRESULT STDMETHODCALLTYPE SetClipStatus(const D3DCLIPSTATUS9 *clip_status) override;
    HRESULT STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS9* pClipStatus) override;
    HRESULT STDMETHODCALLTYPE GetTexture(DWORD Stage, IDirect3DBaseTexture9** ppTexture) override;
    HRESULT STDMETHODCALLTYPE SetTexture(DWORD Stage, IDirect3DBaseTexture9* pTexture) override;
    HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD Stage, D3DTEXTURESTAGESTATETYPE Type, DWORD* pValue) override;
    HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD Stage, D3DTEXTURESTAGESTATETYPE Type, DWORD Value) override;
    HRESULT STDMETHODCALLTYPE GetSamplerState(DWORD Sampler, D3DSAMPLERSTATETYPE Type, DWORD* pValue) override;
    HRESULT STDMETHODCALLTYPE SetSamplerState(DWORD Sampler, D3DSAMPLERSTATETYPE Type, DWORD Value) override;
    HRESULT STDMETHODCALLTYPE ValidateDevice(DWORD* pNumPasses) override;
    HRESULT STDMETHODCALLTYPE SetPaletteEntries(UINT palette_idx, const PALETTEENTRY *entries) override;
    HRESULT STDMETHODCALLTYPE GetPaletteEntries(UINT PaletteNumber,PALETTEENTRY* pEntries) override;
    HRESULT STDMETHODCALLTYPE SetCurrentTexturePalette(UINT PaletteNumber) override;
    HRESULT STDMETHODCALLTYPE GetCurrentTexturePalette(UINT *PaletteNumber) override;
    HRESULT STDMETHODCALLTYPE SetScissorRect(const RECT *rect) override;
    HRESULT STDMETHODCALLTYPE GetScissorRect(RECT* pRect) override;
    HRESULT STDMETHODCALLTYPE SetSoftwareVertexProcessing(BOOL bSoftware) override;
    BOOL STDMETHODCALLTYPE GetSoftwareVertexProcessing() override;
    HRESULT STDMETHODCALLTYPE SetNPatchMode(float nSegments) override;
    float STDMETHODCALLTYPE GetNPatchMode() override;
    HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE PrimitiveType, UINT StartVertex, UINT PrimitiveCount) override;
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE, INT BaseVertexIndex, UINT MinVertexIndex, UINT NumVertices, UINT startIndex, UINT primCount) override;
    HRESULT STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE primitive_type, UINT primitive_count, const void *data, UINT stride) override;
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE primitive_type, UINT min_vertex_idx, UINT vertex_count, UINT primitive_count, const void *index_data, D3DFORMAT index_format, const void *data, UINT stride) override;
    HRESULT STDMETHODCALLTYPE ProcessVertices(UINT SrcStartIndex, UINT DestIndex, UINT VertexCount, IDirect3DVertexBuffer9* pDestBuffer, IDirect3DVertexDeclaration9* pVertexDecl, DWORD Flags) override;
    HRESULT STDMETHODCALLTYPE CreateVertexDeclaration(const D3DVERTEXELEMENT9 *elements, IDirect3DVertexDeclaration9 **declaration) override;
    HRESULT STDMETHODCALLTYPE SetVertexDeclaration(IDirect3DVertexDeclaration9* pDecl) override;
    HRESULT STDMETHODCALLTYPE GetVertexDeclaration(IDirect3DVertexDeclaration9** ppDecl) override;
    HRESULT STDMETHODCALLTYPE SetFVF(DWORD FVF) override;
    HRESULT STDMETHODCALLTYPE GetFVF(DWORD* pFVF) override;
    HRESULT STDMETHODCALLTYPE CreateVertexShader(const DWORD *byte_code, IDirect3DVertexShader9 **shader) override;
    HRESULT STDMETHODCALLTYPE SetVertexShader(IDirect3DVertexShader9* pShader) override;
    HRESULT STDMETHODCALLTYPE GetVertexShader(IDirect3DVertexShader9** ppShader) override;
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantF(UINT reg_idx, const float *data, UINT count) override;
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantF(UINT StartRegister, float* pConstantData, UINT Vector4fCount) override;
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantI(UINT reg_idx, const int *data, UINT count) override;
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantI(UINT StartRegister, int* pConstantData, UINT Vector4iCount) override;
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantB(UINT reg_idx, const BOOL *data, UINT count) override;
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantB(UINT StartRegister, BOOL* pConstantData, UINT BoolCount) override;
    HRESULT STDMETHODCALLTYPE SetStreamSource(UINT StreamNumber, IDirect3DVertexBuffer9* pStreamData, UINT OffsetInBytes, UINT Stride) override;
    HRESULT STDMETHODCALLTYPE GetStreamSource(UINT StreamNumber, IDirect3DVertexBuffer9** ppStreamData, UINT* OffsetInBytes, UINT* pStride) override;
    HRESULT STDMETHODCALLTYPE SetStreamSourceFreq(UINT StreamNumber, UINT Divider) override;
    HRESULT STDMETHODCALLTYPE GetStreamSourceFreq(UINT StreamNumber, UINT* Divider) override;
    HRESULT STDMETHODCALLTYPE SetIndices(IDirect3DIndexBuffer9* pIndexData) override;
    HRESULT STDMETHODCALLTYPE GetIndices(IDirect3DIndexBuffer9** ppIndexData) override;
    HRESULT STDMETHODCALLTYPE CreatePixelShader(const DWORD *byte_code, IDirect3DPixelShader9 **shader) override;
    HRESULT STDMETHODCALLTYPE SetPixelShader(IDirect3DPixelShader9* pShader) override;
    HRESULT STDMETHODCALLTYPE GetPixelShader(IDirect3DPixelShader9** ppShader) override;
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantF(UINT reg_idx, const float *data, UINT count) override;
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantF(UINT StartRegister, float* pConstantData, UINT Vector4fCount) override;
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantI(UINT reg_idx, const int *data, UINT count) override;
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantI(UINT StartRegister, int* pConstantData, UINT Vector4iCount) override;
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantB(UINT reg_idx, const BOOL *data, UINT count) override;
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantB(UINT StartRegister, BOOL* pConstantData, UINT BoolCount) override;
    HRESULT STDMETHODCALLTYPE DrawRectPatch(UINT handle, const float *segment_count, const D3DRECTPATCH_INFO *patch_info) override;
    HRESULT STDMETHODCALLTYPE DrawTriPatch(UINT handle, const float *segment_count, const D3DTRIPATCH_INFO *patch_info) override;
    HRESULT STDMETHODCALLTYPE DeletePatch(UINT Handle) override;
    HRESULT STDMETHODCALLTYPE CreateQuery(D3DQUERYTYPE Type, IDirect3DQuery9** ppQuery) override;


    D3DPRESENT_PARAMETERS m_pp;

    // for the resource objects: the command buffers of the submission being recorded
    VkCommandBuffer UploadCmd(); // runs before this submission's draws (initial layouts, texture uploads)
    VkCommandBuffer MainCmd();   // the draws (ends an open rendering scope first when outside = true)
    void InitImageLayout(VkImage img, VkImageAspectFlags aspect, uint32_t levels, uint32_t layers);
    void UploadImage(Image &img, uint32_t level, uint32_t layer, const RECT &r, uint32_t z0, uint32_t depth,
                     const void *data, uint32_t rowPitch, uint32_t slicePitch);
    bool ReadbackImage(Image &img, uint32_t level, uint32_t layer, const RECT &r, void *dst, uint32_t dstPitch);
    void Flush(bool wait); // submits what is recorded (waits for the GPU if asked)
    void MarkUsed(Image *img) { if (img) img->lastUse = g_recording.load(); }
    uint64_t RecordingSubmission() { EnsureRecording(); return g_recording.load(); }
    bool InPassQueryable() const { return m_inPass; }

    // occlusion queries: a D3D query counts what is drawn between its begin and end, which can span several rendering
    // scopes; Vulkan's must begin and end inside one, so each scope gets a slot of its own and the counts are summed
    void QueryBegin(Query *q);
    void QueryEnd(Query *q);
    void QueryForget(Query *q);
    bool QueryResult(const std::vector<uint32_t> &slots, uint64_t &out);
    // timestamp queries (bo1_frameperf's GPU phases): written into their own pool
    bool TimestampsSupported();
    uint32_t WriteTimestamp();
    bool TimestampResult(uint32_t slot, uint64_t &ticks);
    uint64_t TimestampFrequency();
    VkQueryPool m_tspool = VK_NULL_HANDLE;
    uint32_t m_tsnext = 0;
    std::vector<uint64_t> m_tsUse;

    // r_asyncShaders and the warm-up progress (BO1Dxvk_* exports)
    void SetAsync(bool on) { m_async = on; }
    void CompileStatus(unsigned int *done, unsigned int *total);

  private:
    friend class SwapChain;
    friend class Query;
    friend class StateBlock;
    void CreateBackBuffer();
    void SetRenderTargetInternal(DWORD index, Surface *s);

    // recording
    struct Batch
    {
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer up = VK_NULL_HANDLE, main = VK_NULL_HANDLE;
        uint64_t value = 0;
        bool upUsed = false;
    };
    std::vector<Batch> m_batches;
    Batch *m_cur = nullptr;
    void EnsureRecording();
    void Submit(VkSemaphore wait, VkSemaphore signal);
    void Barrier(); // everything written so far is visible to everything after

    // rendering scope (dynamic rendering on the current targets)
    bool m_inPass = false;
    bool m_passDirty = true;
    bool m_passSrgb = false;
    VkExtent2D m_passExtent = {};
    VkFormat m_passColor[4] = {};
    VkFormat m_passDepth = VK_FORMAT_UNDEFINED;
    uint32_t m_passSamples = 1;
    bool BeginPass();
    void EndPass();
    struct FovSlot
    {
        VkImage img = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        Allocation mem;
        BufferAlloc staging[3];
        uint32_t viewW = 0, viewH = 0, tilesW = 0, tilesH = 0;
        float cx = -1.0f, cy = -1.0f, inner = 0.0f, outer = 0.0f;
        uint32_t uploads = 0;
    };
    FovSlot m_fov[3];
    int m_fovActive = -1;
    uint32_t m_fovPasses = 0;
    void DestroyFoveation();
    void QueryStartInPass();
    void QueryStopInPass();
    VkQueryPool m_qpool = VK_NULL_HANDLE;
    uint32_t m_qnext = 0;
    std::vector<uint64_t> m_qslotUse; // the submission each slot was last used in
    Query *m_query = nullptr;         // the occlusion query between its begin and end
    bool m_queryBegun = false;        // ... with a slot begun in the current rendering scope
    void ResolveDepthTo(Texture *dst);
    bool DrawDepthResolve(Image &src, Image &dst); // sample 0 of a multisampled depth buffer, by drawing it (vk_draw.cpp)
    // Snapdragon Game Super Resolution 1 (spatial): src (whole) upscaled over all of dst, edges sharpened (vk_draw.cpp)
    bool DrawSgsr(Image &src, Image &dst, float edgeSharpness);
    bool DrawScope(Image &src, Image &dst, const float p[10]);

    bool DrawCopy(Image &src, uint32_t srcLevel, const RECT &s, Image &dst, uint32_t dstLevel, uint32_t dstLayer,
                  const RECT &d, bool linear, bool srcSrgb = false);
    // VR: this frame's eyes into the headset's images (OpenXR), around the frame's submission (Present)
    bool XrCopyEyes();
    bool XrCopyScreen();
    bool XrCopyInto(Image &src, const bo1xr::EyeImage &ei, const char *what);
    void ClearRect(Surface *s, const RECT *r, const float rgba[4]);

    // swap chain
    VkSurfaceKHR m_surface = VK_NULL_HANDLE;
    VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;
    std::vector<VkImage> m_scImages;
    std::vector<std::shared_ptr<Image>> m_scImageObjs; // the same, as draw targets
    std::vector<VkSemaphore> m_scDone; // per swapchain image
    VkSemaphore m_acquire[4] = {};
    uint32_t m_acquireIdx = 0;
    VkExtent2D m_scExtent = {};
    VkFormat m_scFormat = VK_FORMAT_B8G8R8A8_UNORM;
    VkPresentModeKHR m_scMode = VK_PRESENT_MODE_FIFO_KHR;
    bool m_scDirty = true;
    // the window's surface went away (Android: the app was put in the background, the screen slept): the swap chain
    // and the surface are made again on the window's new surface (ResetSurface)
    std::atomic<bool> m_surfaceLost{ false };
    uint32_t m_surfaceGen = 0;
    // exclusive full screen (Windowed = FALSE): the display mode is changed as Direct3D 9 does, put back on
    // Alt+Tab / Reset to windowed / the device's end
    void ApplyDisplayMode();
    void RestoreDisplayMode();
  public:
    void LeaveExclusive() { RestoreDisplayMode(); }
  private:
    void FullscreenFocusCheck();
    uint64_t m_presentId = 0;
    bool m_waitPresents = false; // vsync off in a window, with VK_KHR_present_wait: see Present
    // presents run on their own thread (as DXVK's do): a present that blocks for the compositor no longer stops the
    // game from recording the next frame
    // the queue thread's work, in order: submissions and presents (DXVK's submission thread does the same)
    struct PresentJob
    {
        bool present = false;
        // submit
        VkCommandBuffer cbs[2] = {};
        uint32_t ncb = 0;
        VkSemaphore waitSem = VK_NULL_HANDLE, signalSem = VK_NULL_HANDLE;
        uint64_t value = 0;
        // present
        VkSwapchainKHR sc = VK_NULL_HANDLE;
        uint32_t idx = 0;
        VkSemaphore wait = VK_NULL_HANDLE;
        uint64_t id = 0;
    };
    int m_presentsQueued = 0;
    // the swap chain is used by the render thread (acquire) and the presenter (present): Vulkan wants one at a time
    std::mutex m_scMx;
    uint32_t m_scMaxAcquired = 1; // images the game may hold acquired and not yet presented (count - min + 1)
    std::thread m_presenter;
    std::mutex m_pmx;
    std::condition_variable m_pcv, m_pdone;
    std::deque<PresentJob> m_pjobs;
    int m_ppending = 0;
    bool m_pquit = false;
    std::atomic<bool> m_presentOutOfDate{ false };
    std::atomic<uint64_t> m_presentNsAcc{ 0 };
    void PresenterLoop();
    void PresentDrain();
  public:
    void QueueDrain() { PresentDrain(); } // the interop lock: everything handed over reaches the queue first
  private:
    wchar_t m_fsDisplay[32] = {};
    bool m_fsActive = false, m_fsSuspended = false;
    std::shared_ptr<Image> m_presentResolve; // a multisampled back buffer's single-sample copy (kept between frames)
    bool CreateSwapchain();
    void DestroySwapchain();
    void ResetSurface();

    // draws
    HRESULT Draw(D3DPRIMITIVETYPE type, UINT startVertex, UINT primCount, bool indexed, INT baseVertex, UINT startIndex,
                 UINT upStride, const void *upVerts, UINT upVertCount, const void *upIndices, D3DFORMAT upIndexFormat);
    HRESULT DrawImpl(D3DPRIMITIVETYPE type, UINT startVertex, UINT primCount, bool indexed, INT baseVertex,
                     UINT startIndex, UINT upStride, const void *upVerts, UINT upVertCount, const void *upIndices,
                     D3DFORMAT upIndexFormat);
    int m_drawDepth = 0;
    double m_acquireMs = 0.0, m_presentMs = 0.0;
    uint64_t m_submitNs = 0;
    unsigned m_slowPresents = 0;
    unsigned m_passes = 0, m_passBreaksTarget = 0, m_passBreaksSrgb = 0, m_barriers = 0;
    uint64_t m_drawNs = 0, m_presentWaitNs = 0; // frame stats: CPU time in draws, waiting for the GPU at Present
    Layout *GetLayout(Shader &vs, bool up, UINT upStride, bool fade = false);
    bool m_armFade = false; // (VR arms: the next draws faded toward their cut edge)
    std::shared_ptr<ShaderModule> VsModule(Shader &vs, const VertexVariant &v, bool points);
    std::shared_ptr<ShaderModule> PsModule(Shader &ps, const PixelVariant &v);
    VkSampler SamplerFor(int slot, bool compare);
    VkImageView TextureView(int slot, int want, bool *depth, D3DFORMAT *fmt, Image **used = nullptr);
    void SetDynamicState(D3DPRIMITIVETYPE type);
    void PushConstantsAndTextures(const ShaderInfo &vi, const ShaderInfo &pi, bool samplersOnly);

    // background compiles
    std::vector<std::thread> m_workers;
    std::mutex m_jobMx;
    std::condition_variable m_jobCv;
    std::deque<std::function<void()>> m_jobs;
    bool m_quit = false;
    std::atomic<bool> m_async{ true };
    std::atomic<unsigned int> m_jobsDone{ 0 }, m_jobsTotal{ 0 };
    void Enqueue(std::function<void()> job);
    void WorkerLoop();
    std::unordered_map<uint64_t, std::shared_ptr<Pipeline>> m_pipes;
    // the last draw's pipeline choice (DrawImpl's fast path): its raw inputs, layout and pipeline (both owned by the
    // maps above, never freed while the device lives)
    struct FastKey
    {
        const void *vs, *ps, *decl;
        uint64_t vsHash, psHash, declHash;
        uint32_t up, upStride, strides[16];
        uint32_t topo, depthSamplers, compareSamplers, x8, samples, writeMask;
        VkFormat colorFmt[4], depthFmt;
        uint32_t blendState[6];
    };
    FastKey m_fastKey = {};
    Layout *m_fastLe = nullptr;
    Pipeline *m_fastPipe = nullptr;
    bool m_fastValid = false;
    uint32_t m_uboRows[2] = {}; // float constant registers in the last vertex / pixel constant copies
    // the dynamic state this command buffer has (SetDynamicState records only what differs)
    struct DynState
    {
        VkViewport vp;
        VkRect2D sc;
        VkPrimitiveTopology topology;
        VkCullModeFlags cull;
        VkCompareOp depthCompare;
        uint32_t depthTest, depthWrite, stencil, biasOn;
        uint32_t front[4], back[4], stencilMasks[3];
        float bias[2];
        float blend[4];
    };
    DynState m_dyn = {};
    uint64_t m_prof[9] = {}; // [6] constant uploads, [7] texture descriptors, [8] the push call
    uint64_t m_profPushes = 0, m_profWrites = 0;
    uint64_t m_profUnused_ = 0; // draw profile (ProfTicks): lock, pipeline choice, dynamic state, constants+textures, vertices+draw, pass+bind
    uint64_t m_profDraws = 0;
    // per-draw profile: draws by colour target (or depth target when there is none) over the stats window
    struct TargetDraws
    {
        uint64_t draws = 0;
        uint32_t w = 0, h = 0, fmt = 0;
        bool depthOnly = false;
    };
    std::unordered_map<const void *, TargetDraws> m_profTargets;
    struct KindDraws
    {
        uint64_t draws = 0, prims = 0;
    };
    std::unordered_map<uint64_t, KindDraws> m_profKinds; // by target size, stride, streams, UP: what the draws are
    bool m_dynValid = false;
    uint64_t m_fastHits = 0;
    std::unordered_map<uint64_t, std::unique_ptr<Layout>> m_layouts;
    std::unordered_map<uint64_t, VkSampler> m_samplers;
    std::shared_ptr<Image> m_dummy2D, m_dummyCube, m_dummy3D, m_dummyDepth;
    uint64_t m_drawsSkipped = 0, m_draws = 0, m_lastStatsFrame = 0;
    // why draws were dropped (logged every 300 frames): no shader info, compiling, failed, no target, no stream / index
    // buffer, no pass
    uint64_t m_dropInfo = 0, m_dropCompiling = 0, m_dropFailed = 0, m_dropTarget = 0, m_dropStream = 0, m_dropPass = 0;
    uint64_t m_frame = 0;
    double m_frameMsSum = 0.0, m_frameMsMax = 0.0;
    unsigned m_hitches = 0;
  public:
    // occlusion query counters (frame stats): results read, reads not ready yet (the engine spins on those), flushes
    // they forced, submissions
    unsigned m_qReads = 0, m_qPrevReads = 0, m_qNotReady = 0, m_qFlushes = 0, m_submits = 0;
  private:
    unsigned m_savedJobs = 0; // m_jobsDone when the pipeline cache was last saved
    InteropDevice m_interop;
    VkPipeline m_boundPipe = VK_NULL_HANDLE;
    // vertex / index buffers bound in the command buffer being recorded: a draw that uses the same ones doesn't bind them
    // again (world draws mostly share buffers). Forgotten with the bound pipeline (a new command buffer, own passes)
    VkBuffer m_vbBound[16] = {};
    VkDeviceSize m_vbBoundOff[16] = {};
    VkBuffer m_ibBound = VK_NULL_HANDLE;
    VkIndexType m_ibBoundType = VK_INDEX_TYPE_UINT16;
    // a draw held back so the next one can join it: consecutive indexed draws with nothing recorded between them, the
    // same index buffer and base vertex, and indices that carry straight on, are one draw (the shadow maps' world
    // batches). Recorded before any other command (Cmd, MainCmd, the draw path's own binds and state)
    struct PendingDraw
    {
        bool on = false;
        VkBuffer ib = VK_NULL_HANDLE;
        VkIndexType type = VK_INDEX_TYPE_UINT16;
        uint32_t first = 0, count = 0;
        int32_t base = 0;
    } m_pend;
    uint64_t m_mergedDraws = 0;
    void FlushDraw()
    {
        if (!m_pend.on)
            return;
        m_pend.on = false;
        vkCmdDrawIndexed(m_cur->main, m_pend.count, 1, m_pend.first, m_pend.base, 0);
    }
    // the command buffer being recorded, with a held-back draw recorded first
    VkCommandBuffer Cmd()
    {
        FlushDraw();
        return m_cur->main;
    }
    void ForgetBufferBinds()
    {
        for (auto &b : m_vbBound)
            b = VK_NULL_HANDLE;
        m_ibBound = VK_NULL_HANDLE;
    }
    void BindVb(VkCommandBuffer cb, uint32_t st, VkBuffer buf, VkDeviceSize off)
    {
        if (st < 16 && m_vbBound[st] == buf && m_vbBoundOff[st] == off)
            return;
        FlushDraw();
        vkCmdBindVertexBuffers(cb, st, 1, &buf, &off);
        if (st < 16)
        {
            m_vbBound[st] = buf;
            m_vbBoundOff[st] = off;
        }
    }
    void BindIb(VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, VkIndexType type)
    {
        if (off == 0 && m_ibBound == buf && m_ibBoundType == type)
            return;
        FlushDraw();
        vkCmdBindIndexBuffer(cb, buf, off, type);
        m_ibBound = off == 0 ? buf : VK_NULL_HANDLE;
        m_ibBoundType = type;
    }

    std::atomic<ULONG> m_refs{ 1 };
    IDirect3D9 *m_d3d;
    HWND m_window;
    DWORD m_behavior;
    SwapChain *m_swapChain = nullptr;
    Surface *m_backBuffer = nullptr;
    Surface *m_autoDepth = nullptr;
    Surface *m_rt[4] = {};
    Surface *m_depth = nullptr;
    D3DVIEWPORT9 m_vp = {};
    RECT m_scissor = {};
    D3DGAMMARAMP m_gamma = {};
    std::array<DWORD, 256> m_rs;
    std::array<std::array<DWORD, 14>, 20> m_ss; // 16 pixel + 4 vertex samplers
    IDirect3DBaseTexture9 *m_tex[20] = {};
    struct Stream
    {
        IDirect3DVertexBuffer9 *vb;
        UINT offset, stride, freq;
    } m_streams[16] = {};
    IDirect3DIndexBuffer9 *m_ib = nullptr;
    IDirect3DVertexDeclaration9 *m_decl = nullptr;
    DWORD m_fvf = 0;
    IDirect3DVertexShader9 *m_vs = nullptr;
    IDirect3DPixelShader9 *m_ps = nullptr;
    float m_vsF[256][4] = {}, m_psF[224][4] = {};
    int m_vsI[16][4] = {}, m_psI[16][4] = {};
    BOOL m_vsB[16] = {}, m_psB[16] = {};
    bool m_dirtyVsF = true, m_dirtyPsF = true, m_dirtyVsIB = true, m_dirtyPsIB = true, m_dirtyDriver = true;
    uint32_t m_dirtyTex = 0xFFFFFu;
    int m_pushedWant[20] = {}; // the sampler type each slot was last pushed as (2D / cube / volume)
    // the last pushed descriptors: a push replaces the whole set, so every push carries everything the shaders read;
    // unchanged ones are pushed again from these (constants without a new copy)
    VkDescriptorBufferInfo m_lastUbo[5] = {}; // VS constF, VS int/bool, driver, PS constF, PS int/bool
    // the constants' memory: 4 MB chunks, each with its descriptor set (set 0) of five dynamic uniform buffers; a draw
    // binds the chunk's set with the offsets of its constants. A chunk is reused once the GPU is past its last use.
    struct UboChunk
    {
        BufferAlloc b;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkDeviceSize used = 0;
        uint64_t lastUse = 0;
    };
    std::vector<std::unique_ptr<UboChunk>> m_uboChunks;
    UboChunk *m_uboCur = nullptr;
    VkDescriptorPool m_uboPool = VK_NULL_HANDLE;
    uint32_t m_uboOff[5] = {};
    bool m_uboBound = false; // set 0 bound with m_uboOff in this command buffer
    bool UboReserve(VkDeviceSize worst); // false: no memory
    bool m_texPushed = false; // set 1 bound in this command buffer
    // set 1: a descriptor set per combination of textures and samplers the shaders read, made once and kept (by the
    // images' numbers, views and samplers); the pool is retired (after the GPU is done with it) when it fills up
    struct TexKey
    {
        uint32_t ps, vs;
        struct Entry
        {
            uint64_t uid;
            VkImageView view;
            VkSampler sampler;
        } e[20];
    };
    struct TexSet
    {
        TexKey key;
        VkDescriptorSet set;
    };
    std::unordered_multimap<uint64_t, TexSet> m_texSets;
    VkDescriptorPool m_texPool = VK_NULL_HANDLE;
    uint32_t m_texPoolUsed = 0;
    VkDescriptorSet BindTextureSet(const TexKey &key, const VkWriteDescriptorSet *writes, uint32_t n);
    VkDescriptorImageInfo m_lastTex[20] = {};
    Image *m_lastTexImg[20] = {};
    uint32_t m_pushedPs = 0, m_pushedVs = 0; // the sampler slots the last push carried
    DriverUniforms m_driver = {};

    // fixed function (SetFVF with no shaders: the ImGui overlay, the theater screen): what Direct3D 9 does for these
    // draws, through built-in shaders
    D3DMATRIX m_xf[3] = {}; // world, view, projection
    DWORD m_tss[8][33] = {};
    IDirect3DVertexShader9 *m_ffVs[2] = {};   // without / with a vertex colour
    IDirect3DPixelShader9 *m_ffPs[3] = {};    // colour only, texture only, texture x colour
    std::unordered_map<DWORD, IDirect3DVertexDeclaration9 *> m_ffDecls;
    HRESULT DrawFixedFunction(D3DPRIMITIVETYPE type, UINT startVertex, UINT primCount, bool indexed, INT baseVertex,
                              UINT startIndex, UINT upStride, const void *upVerts, UINT upVertCount,
                              const void *upIndices, D3DFORMAT upIndexFormat);
};
} // namespace bo1vk
