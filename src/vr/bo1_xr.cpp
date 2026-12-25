// BOZportable VR: OpenXR, step one - what the headset's runtime offers. The OpenXR loader is the device's own
// (libopenxr_loader.so.1, loaded at run time: nothing to link, and a machine without one just has no VR). With a
// "vr_probe" file in the game folder (or BO1_VR_PROBE=1) the game asks the runtime at its start for its name, the
// headset, the views' recommended size, the refresh rates, eye tracking and the foveation extensions, writes all of it
// to vr_probe.txt in the game folder and the console log, and goes on as a flat game.
#include "bo1_xr.h"

#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <dlfcn.h>
#endif

#include <vulkan/vulkan.h>
#define XR_USE_GRAPHICS_API_VULKAN
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

extern void Com_Printf(int channel, const char *fmt, ...);

namespace
{
PFN_xrGetInstanceProcAddr s_gipa;
void *s_lib;
std::string s_report;

void Note(const char *fmt, ...)
{
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    s_report += b;
    s_report += '\n';
    Com_Printf(8, "[vr] %s\n", b);
}

bool LoadLoader()
{
    if (s_gipa)
        return true;
#if !defined(_WIN32)
    for (const char *name : { "libopenxr_loader.so.1", "libopenxr_loader.so" })
        if ((s_lib = dlopen(name, RTLD_NOW | RTLD_LOCAL)) != nullptr)
            break;
    if (!s_lib)
    {
        Note("no OpenXR loader on this machine (libopenxr_loader.so.1): no VR");
        return false;
    }
    s_gipa = (PFN_xrGetInstanceProcAddr)dlsym(s_lib, "xrGetInstanceProcAddr");
#endif
    if (!s_gipa)
        Note("the OpenXR loader has no xrGetInstanceProcAddr");
    return s_gipa != nullptr;
}

template <typename F> F Fn(XrInstance inst, const char *name)
{
    PFN_xrVoidFunction f = nullptr;
    if (s_gipa(inst, name, &f) != XR_SUCCESS)
        return nullptr;
    return reinterpret_cast<F>(f);
}

const char *const kWanted[] = {
    XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME,          // the game's Vulkan renderer drawing into the runtime's images
    XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME,    // eye tracking (Valve: the Steam Frame's)
    XR_FB_FOVEATION_EXTENSION_NAME,                // foveated rendering (Valve's recommended set)
    XR_FB_FOVEATION_CONFIGURATION_EXTENSION_NAME,
    XR_FB_FOVEATION_VULKAN_EXTENSION_NAME,
    XR_FB_SWAPCHAIN_UPDATE_STATE_EXTENSION_NAME,
    XR_META_FOVEATION_EYE_TRACKED_EXTENSION_NAME,
    XR_META_VULKAN_SWAPCHAIN_CREATE_INFO_EXTENSION_NAME,
    XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME,     // 72 / 90 / 120 / 144 Hz
};
} // namespace

namespace bo1xr
{
bool ProbeWanted(const char *gameDir)
{
    const char *env = getenv("BO1_VR_PROBE");
    if (env && *env && *env != '0')
        return true;
    if (!gameDir || !*gameDir)
        return false;
    FILE *f = fopen((std::string(gameDir) + "/vr_probe").c_str(), "rb");
    if (f)
        fclose(f);
    return f != nullptr;
}

void Probe(const char *gameDir)
{
    s_report.clear();
    Note("OpenXR probe (BOZportable built against OpenXR %u.%u.%u)", XR_VERSION_MAJOR(XR_CURRENT_API_VERSION),
         XR_VERSION_MINOR(XR_CURRENT_API_VERSION), XR_VERSION_PATCH(XR_CURRENT_API_VERSION));
    if (LoadLoader())
    {
        auto enumExt = Fn<PFN_xrEnumerateInstanceExtensionProperties>(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties");
        auto createInstance = Fn<PFN_xrCreateInstance>(XR_NULL_HANDLE, "xrCreateInstance");
        uint32_t n = 0;
        std::vector<XrExtensionProperties> exts;
        if (enumExt && enumExt(nullptr, 0, &n, nullptr) == XR_SUCCESS)
        {
            exts.resize(n, { XR_TYPE_EXTENSION_PROPERTIES });
            enumExt(nullptr, n, &n, exts.data());
        }
        Note("runtime extensions: %u", (unsigned)exts.size());
        std::string all;
        for (const auto &e : exts)
            all += std::string(" ") + e.extensionName;
        Note("  %s", all.c_str());
        std::vector<const char *> enable;
        for (const char *w : kWanted)
        {
            bool have = false;
            for (const auto &e : exts)
                have |= strcmp(e.extensionName, w) == 0;
            Note("  %s %s", have ? "yes" : "NO ", w);
            if (have)
                enable.push_back(w);
        }
        XrInstance inst = XR_NULL_HANDLE;
        XrInstanceCreateInfo ci = { XR_TYPE_INSTANCE_CREATE_INFO };
        snprintf(ci.applicationInfo.applicationName, sizeof(ci.applicationInfo.applicationName), "BOZportable");
        snprintf(ci.applicationInfo.engineName, sizeof(ci.applicationInfo.engineName), "BOZportable");
        ci.applicationInfo.applicationVersion = 1;
        ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
        ci.enabledExtensionCount = (uint32_t)enable.size();
        ci.enabledExtensionNames = enable.data();
        XrResult r = createInstance ? createInstance(&ci, &inst) : XR_ERROR_FUNCTION_UNSUPPORTED;
        if (r != XR_SUCCESS)
            Note("xrCreateInstance failed (%d): no runtime, or it is not running", (int)r);
        else
        {
            auto instProps = Fn<PFN_xrGetInstanceProperties>(inst, "xrGetInstanceProperties");
            XrInstanceProperties ip = { XR_TYPE_INSTANCE_PROPERTIES };
            if (instProps && instProps(inst, &ip) == XR_SUCCESS)
                Note("runtime: %s %u.%u.%u", ip.runtimeName, XR_VERSION_MAJOR(ip.runtimeVersion),
                     XR_VERSION_MINOR(ip.runtimeVersion), XR_VERSION_PATCH(ip.runtimeVersion));
            auto getSystem = Fn<PFN_xrGetSystem>(inst, "xrGetSystem");
            XrSystemGetInfo gi = { XR_TYPE_SYSTEM_GET_INFO };
            gi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
            XrSystemId sys = XR_NULL_SYSTEM_ID;
            r = getSystem ? getSystem(inst, &gi, &sys) : XR_ERROR_FUNCTION_UNSUPPORTED;
            if (r != XR_SUCCESS)
                Note("xrGetSystem failed (%d): no headset", (int)r);
            else
            {
                XrSystemEyeGazeInteractionPropertiesEXT eye = { XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT };
                XrSystemProperties sp = { XR_TYPE_SYSTEM_PROPERTIES };
                sp.next = &eye;
                if (auto sysProps = Fn<PFN_xrGetSystemProperties>(inst, "xrGetSystemProperties"))
                    if (sysProps(inst, sys, &sp) == XR_SUCCESS)
                        Note("headset: %s (vendor %u); swapchains up to %ux%u, %u layers; orientation tracking %s, "
                             "position tracking %s; eye gaze %s",
                             sp.systemName, sp.vendorId, sp.graphicsProperties.maxSwapchainImageWidth,
                             sp.graphicsProperties.maxSwapchainImageHeight, sp.graphicsProperties.maxLayerCount,
                             sp.trackingProperties.orientationTracking ? "yes" : "no",
                             sp.trackingProperties.positionTracking ? "yes" : "no",
                             eye.supportsEyeGazeInteraction ? "yes" : "no");
                if (auto views = Fn<PFN_xrEnumerateViewConfigurationViews>(inst, "xrEnumerateViewConfigurationViews"))
                {
                    uint32_t vn = 0;
                    views(inst, sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &vn, nullptr);
                    std::vector<XrViewConfigurationView> vv(vn, { XR_TYPE_VIEW_CONFIGURATION_VIEW });
                    if (vn && views(inst, sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, vn, &vn, vv.data()) == XR_SUCCESS)
                        for (uint32_t i = 0; i < vn; ++i)
                            Note("view %u: recommended %ux%u (max %ux%u), %u samples recommended", i,
                                 vv[i].recommendedImageRectWidth, vv[i].recommendedImageRectHeight,
                                 vv[i].maxImageRectWidth, vv[i].maxImageRectHeight, vv[i].recommendedSwapchainSampleCount);
                }
                if (auto blends = Fn<PFN_xrEnumerateEnvironmentBlendModes>(inst, "xrEnumerateEnvironmentBlendModes"))
                {
                    uint32_t bn = 0;
                    blends(inst, sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &bn, nullptr);
                    std::vector<XrEnvironmentBlendMode> bm(bn);
                    if (bn && blends(inst, sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, bn, &bn, bm.data()) == XR_SUCCESS)
                    {
                        std::string l;
                        for (auto b : bm)
                            l += b == XR_ENVIRONMENT_BLEND_MODE_OPAQUE ? " opaque" : b == XR_ENVIRONMENT_BLEND_MODE_ADDITIVE ? " additive" : " alpha";
                        Note("blend modes:%s", l.c_str());
                    }
                }
                if (auto req = Fn<PFN_xrGetVulkanGraphicsRequirements2KHR>(inst, "xrGetVulkanGraphicsRequirements2KHR"))
                {
                    XrGraphicsRequirementsVulkan2KHR gr = { XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR };
                    if (req(inst, sys, &gr) == XR_SUCCESS)
                        Note("Vulkan: from %u.%u up to %u.%u", XR_VERSION_MAJOR(gr.minApiVersionSupported),
                             XR_VERSION_MINOR(gr.minApiVersionSupported), XR_VERSION_MAJOR(gr.maxApiVersionSupported),
                             XR_VERSION_MINOR(gr.maxApiVersionSupported));
                }
                else
                    Note("Vulkan: XR_KHR_vulkan_enable2 not offered");
                // the refresh rates need a session (XR_FB_display_refresh_rate): listed when the session exists
            }
            if (auto destroy = Fn<PFN_xrDestroyInstance>(inst, "xrDestroyInstance"))
                destroy(inst);
        }
    }
    if (gameDir && *gameDir)
        if (FILE *f = fopen((std::string(gameDir) + "/vr_probe.txt").c_str(), "wb"))
        {
            fwrite(s_report.data(), 1, s_report.size(), f);
            fclose(f);
        }
}
} // namespace bo1xr

// ---------------------------------------------------------------------------------------------------------------------
// the session (bo1_xr_vk.h)
#include "bo1_xr_vk.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <thread>

namespace
{
struct Xr
{
    XrInstance inst = XR_NULL_HANDLE;
    XrSystemId sys = XR_NULL_SYSTEM_ID;
    XrSession session = XR_NULL_HANDLE;
    XrSpace local = XR_NULL_HANDLE, view = XR_NULL_HANDLE;
    XrSessionState state = XR_SESSION_STATE_UNKNOWN;
    bool running = false;
    XrSwapchain sc[2] = {};
    std::vector<VkImage> images[2];
    uint32_t w[2] = {}, h[2] = {};
    VkFormat format = VK_FORMAT_UNDEFINED;
    bool acquired[2] = {};
    XrTime displayTime = 0;
    std::atomic<int64_t> lastDisplayTime{ 0 }, period{ 11111111 };
    std::mutex viewsMx;
    std::deque<std::array<bo1xr::View, 2>> rendered;
    PFN_xrWaitFrame waitFrame;
    PFN_xrBeginFrame beginFrame;
    PFN_xrEndFrame endFrame;
    PFN_xrLocateViews locateViews;
    PFN_xrLocateSpace locateSpace;
    PFN_xrAcquireSwapchainImage acquire;
    PFN_xrWaitSwapchainImage waitImage;
    PFN_xrReleaseSwapchainImage release;
    PFN_xrPollEvent pollEvent;
    PFN_xrBeginSession beginSession;
    PFN_xrEndSession endSession;
};
Xr s_xr;
std::mutex *s_queueMx;
// one frame at a time: the render thread's (while the headset shows the game) or the keep-alive thread's (while it
// doesn't: a frame there can wait a long time, and the render thread can hold the game's locks)
std::mutex s_frameMx;
struct QueueLock
{
    QueueLock()
    {
        if (s_queueMx)
            s_queueMx->lock();
    }
    ~QueueLock()
    {
        if (s_queueMx)
            s_queueMx->unlock();
    }
};

bool Check(XrResult r, const char *what)
{
    if (XR_SUCCEEDED(r))
        return true;
    Com_Printf(8, "[xr] %s failed (%d)\n", what, (int)r);
    return false;
}
} // namespace

namespace bo1xr
{
bool Init(const char *gameDir)
{
    const char *env = getenv("BO1_VR");
    bool want = env && *env && *env != '0';
    if (!want && gameDir && *gameDir)
        if (FILE *f = fopen((std::string(gameDir) + "/vr").c_str(), "rb"))
        {
            fclose(f);
            want = true;
        }
    if (!want || !LoadLoader())
        return false;
    auto createInstance = Fn<PFN_xrCreateInstance>(XR_NULL_HANDLE, "xrCreateInstance");
    auto enumExt = Fn<PFN_xrEnumerateInstanceExtensionProperties>(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties");
    uint32_t n = 0;
    std::vector<XrExtensionProperties> exts;
    if (enumExt && enumExt(nullptr, 0, &n, nullptr) == XR_SUCCESS)
    {
        exts.resize(n, { XR_TYPE_EXTENSION_PROPERTIES });
        enumExt(nullptr, n, &n, exts.data());
    }
    auto has = [&](const char *name) {
        for (const auto &e : exts)
            if (!strcmp(e.extensionName, name))
                return true;
        return false;
    };
    if (!has(XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME))
    {
        Com_Printf(8, "[xr] the runtime has no XR_KHR_vulkan_enable2: no VR\n");
        return false;
    }
    std::vector<const char *> enable = { XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME };
    XrInstanceCreateInfo ci = { XR_TYPE_INSTANCE_CREATE_INFO };
    snprintf(ci.applicationInfo.applicationName, sizeof(ci.applicationInfo.applicationName), "BOZportable");
    snprintf(ci.applicationInfo.engineName, sizeof(ci.applicationInfo.engineName), "BOZportable");
    ci.applicationInfo.applicationVersion = 1;
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    ci.enabledExtensionCount = (uint32_t)enable.size();
    ci.enabledExtensionNames = enable.data();
    if (!createInstance || !Check(createInstance(&ci, &s_xr.inst), "xrCreateInstance"))
        return false;
    XrSystemGetInfo gi = { XR_TYPE_SYSTEM_GET_INFO };
    gi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (!Check(Fn<PFN_xrGetSystem>(s_xr.inst, "xrGetSystem")(s_xr.inst, &gi, &s_xr.sys), "xrGetSystem"))
        return false;
    // (required before the session)
    XrGraphicsRequirementsVulkan2KHR gr = { XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR };
    Fn<PFN_xrGetVulkanGraphicsRequirements2KHR>(s_xr.inst, "xrGetVulkanGraphicsRequirements2KHR")(s_xr.inst, s_xr.sys, &gr);
    auto views = Fn<PFN_xrEnumerateViewConfigurationViews>(s_xr.inst, "xrEnumerateViewConfigurationViews");
    uint32_t vn = 0;
    views(s_xr.inst, s_xr.sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &vn, nullptr);
    std::vector<XrViewConfigurationView> vv(vn, { XR_TYPE_VIEW_CONFIGURATION_VIEW });
    views(s_xr.inst, s_xr.sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, vn, &vn, vv.data());
    for (uint32_t i = 0; i < 2 && i < vn; ++i)
    {
        s_xr.w[i] = vv[i].recommendedImageRectWidth;
        s_xr.h[i] = vv[i].recommendedImageRectHeight;
    }
    s_xr.waitFrame = Fn<PFN_xrWaitFrame>(s_xr.inst, "xrWaitFrame");
    s_xr.beginFrame = Fn<PFN_xrBeginFrame>(s_xr.inst, "xrBeginFrame");
    s_xr.endFrame = Fn<PFN_xrEndFrame>(s_xr.inst, "xrEndFrame");
    s_xr.locateViews = Fn<PFN_xrLocateViews>(s_xr.inst, "xrLocateViews");
    s_xr.locateSpace = Fn<PFN_xrLocateSpace>(s_xr.inst, "xrLocateSpace");
    s_xr.acquire = Fn<PFN_xrAcquireSwapchainImage>(s_xr.inst, "xrAcquireSwapchainImage");
    s_xr.waitImage = Fn<PFN_xrWaitSwapchainImage>(s_xr.inst, "xrWaitSwapchainImage");
    s_xr.release = Fn<PFN_xrReleaseSwapchainImage>(s_xr.inst, "xrReleaseSwapchainImage");
    s_xr.pollEvent = Fn<PFN_xrPollEvent>(s_xr.inst, "xrPollEvent");
    s_xr.beginSession = Fn<PFN_xrBeginSession>(s_xr.inst, "xrBeginSession");
    s_xr.endSession = Fn<PFN_xrEndSession>(s_xr.inst, "xrEndSession");
    Com_Printf(8, "[xr] VR on: eyes %ux%u, Vulkan %u.%u to %u.%u\n", s_xr.w[0], s_xr.h[0],
               XR_VERSION_MAJOR(gr.minApiVersionSupported), XR_VERSION_MINOR(gr.minApiVersionSupported),
               XR_VERSION_MAJOR(gr.maxApiVersionSupported), XR_VERSION_MINOR(gr.maxApiVersionSupported));
    return true;
}

void SetQueueLock(std::mutex *m)
{
    s_queueMx = m;
}

bool Enabled()
{
    return s_xr.inst != XR_NULL_HANDLE && s_xr.sys != XR_NULL_SYSTEM_ID;
}

VkResult CreateVkInstance(const VkInstanceCreateInfo *ci, VkInstance *out)
{
    XrVulkanInstanceCreateInfoKHR xi = { XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR };
    xi.systemId = s_xr.sys;
    xi.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    xi.vulkanCreateInfo = ci;
    VkResult vr = VK_ERROR_INITIALIZATION_FAILED;
    auto f = Fn<PFN_xrCreateVulkanInstanceKHR>(s_xr.inst, "xrCreateVulkanInstanceKHR");
    if (!f || !Check(f(s_xr.inst, &xi, out, &vr), "xrCreateVulkanInstanceKHR"))
        return VK_ERROR_INITIALIZATION_FAILED;
    return vr;
}

VkPhysicalDevice PhysicalDevice(VkInstance inst)
{
    XrVulkanGraphicsDeviceGetInfoKHR gi = { XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR };
    gi.systemId = s_xr.sys;
    gi.vulkanInstance = inst;
    VkPhysicalDevice p = VK_NULL_HANDLE;
    auto f = Fn<PFN_xrGetVulkanGraphicsDevice2KHR>(s_xr.inst, "xrGetVulkanGraphicsDevice2KHR");
    if (f)
        Check(f(s_xr.inst, &gi, &p), "xrGetVulkanGraphicsDevice2KHR");
    return p;
}

VkResult CreateVkDevice(VkPhysicalDevice phys, const VkDeviceCreateInfo *ci, VkDevice *out)
{
    XrVulkanDeviceCreateInfoKHR xi = { XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR };
    xi.systemId = s_xr.sys;
    xi.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    xi.vulkanPhysicalDevice = phys;
    xi.vulkanCreateInfo = ci;
    VkResult vr = VK_ERROR_INITIALIZATION_FAILED;
    auto f = Fn<PFN_xrCreateVulkanDeviceKHR>(s_xr.inst, "xrCreateVulkanDeviceKHR");
    if (!f || !Check(f(s_xr.inst, &xi, out, &vr), "xrCreateVulkanDeviceKHR"))
        return VK_ERROR_INITIALIZATION_FAILED;
    return vr;
}

bool CreateSession(VkInstance inst, VkPhysicalDevice phys, VkDevice dev, uint32_t queueFamily, uint32_t queueIndex)
{
    if (!Enabled())
        return false;
    XrGraphicsBindingVulkan2KHR gb = { XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR };
    gb.instance = inst;
    gb.physicalDevice = phys;
    gb.device = dev;
    gb.queueFamilyIndex = queueFamily;
    gb.queueIndex = queueIndex;
    XrSessionCreateInfo si = { XR_TYPE_SESSION_CREATE_INFO };
    si.next = &gb;
    si.systemId = s_xr.sys;
    if (!Check(Fn<PFN_xrCreateSession>(s_xr.inst, "xrCreateSession")(s_xr.inst, &si, &s_xr.session), "xrCreateSession"))
        return false;
    auto makeSpace = Fn<PFN_xrCreateReferenceSpace>(s_xr.inst, "xrCreateReferenceSpace");
    XrReferenceSpaceCreateInfo rs = { XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
    rs.poseInReferenceSpace.orientation.w = 1.0f;
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    Check(makeSpace(s_xr.session, &rs, &s_xr.local), "xrCreateReferenceSpace (local)");
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    Check(makeSpace(s_xr.session, &rs, &s_xr.view), "xrCreateReferenceSpace (view)");
    // the eyes' swap chains: sRGB 8-bit (the game's picture is gamma-encoded: copied in through sRGB views, unchanged)
    auto enumFormats = Fn<PFN_xrEnumerateSwapchainFormats>(s_xr.inst, "xrEnumerateSwapchainFormats");
    uint32_t nf = 0;
    enumFormats(s_xr.session, 0, &nf, nullptr);
    std::vector<int64_t> fmts(nf);
    enumFormats(s_xr.session, nf, &nf, fmts.data());
    const int64_t prefer[] = { VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB };
    for (int64_t p : prefer)
        for (int64_t f : fmts)
            if (f == p && s_xr.format == VK_FORMAT_UNDEFINED)
                s_xr.format = (VkFormat)f;
    if (s_xr.format == VK_FORMAT_UNDEFINED && !fmts.empty())
        s_xr.format = (VkFormat)fmts[0];
    auto makeSc = Fn<PFN_xrCreateSwapchain>(s_xr.inst, "xrCreateSwapchain");
    auto enumImages = Fn<PFN_xrEnumerateSwapchainImages>(s_xr.inst, "xrEnumerateSwapchainImages");
    for (int e = 0; e < 2; ++e)
    {
        XrSwapchainCreateInfo sc = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
        sc.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        sc.format = s_xr.format;
        sc.sampleCount = 1;
        sc.width = s_xr.w[e];
        sc.height = s_xr.h[e];
        sc.faceCount = 1;
        sc.arraySize = 1;
        sc.mipCount = 1;
        if (!Check(makeSc(s_xr.session, &sc, &s_xr.sc[e]), "xrCreateSwapchain"))
            return false;
        uint32_t ni = 0;
        enumImages(s_xr.sc[e], 0, &ni, nullptr);
        std::vector<XrSwapchainImageVulkan2KHR> imgs(ni, { XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR });
        enumImages(s_xr.sc[e], ni, &ni, reinterpret_cast<XrSwapchainImageBaseHeader *>(imgs.data()));
        for (const auto &im : imgs)
            s_xr.images[e].push_back(im.image);
    }
    Com_Printf(8, "[xr] session: format %d, %u images an eye\n", (int)s_xr.format, (unsigned)s_xr.images[0].size());
    // the runtime's events, and its frames while the game isn't shown, on a thread of their own
    std::thread([] {
        for (;;)
        {
            PollEvents();
            if (s_xr.running && !Visible())
            {
                bool render = false;
                if (FrameBeginAny(render))
                    FrameEnd(false, nullptr);
            }
            else
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }).detach();
    return true;
}

void PollEvents()
{
    if (!s_xr.session)
        return;
    XrEventDataBuffer ev = { XR_TYPE_EVENT_DATA_BUFFER };
    while (s_xr.pollEvent(s_xr.inst, &ev) == XR_SUCCESS)
    {
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
        {
            const auto &sc = *reinterpret_cast<XrEventDataSessionStateChanged *>(&ev);
            s_xr.state = sc.state;
            Com_Printf(8, "[xr] session state %d\n", (int)sc.state);
            if (sc.state == XR_SESSION_STATE_READY && !s_xr.running)
            {
                XrSessionBeginInfo bi = { XR_TYPE_SESSION_BEGIN_INFO };
                bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                s_xr.running = Check(s_xr.beginSession(s_xr.session, &bi), "xrBeginSession");
            }
            else if (sc.state == XR_SESSION_STATE_STOPPING && s_xr.running)
            {
                s_xr.endSession(s_xr.session);
                s_xr.running = false;
            }
        }
        ev = { XR_TYPE_EVENT_DATA_BUFFER };
    }
}

bool Running()
{
    return s_xr.running;
}

bool Visible()
{
    return s_xr.running && (s_xr.state == XR_SESSION_STATE_VISIBLE || s_xr.state == XR_SESSION_STATE_FOCUSED);
}

namespace
{
void ToView(const XrPosef &p, const XrFovf *f, View &v)
{
    v.pos[0] = p.position.x;
    v.pos[1] = p.position.y;
    v.pos[2] = p.position.z;
    v.rot[0] = p.orientation.x;
    v.rot[1] = p.orientation.y;
    v.rot[2] = p.orientation.z;
    v.rot[3] = p.orientation.w;
    if (f)
    {
        v.tanLeft = tanf(f->angleLeft);
        v.tanRight = tanf(f->angleRight);
        v.tanUp = tanf(f->angleUp);
        v.tanDown = tanf(f->angleDown);
    }
}

void FromView(const View &v, XrPosef &p, XrFovf &f)
{
    p.position = { v.pos[0], v.pos[1], v.pos[2] };
    p.orientation = { v.rot[0], v.rot[1], v.rot[2], v.rot[3] };
    f.angleLeft = atanf(v.tanLeft);
    f.angleRight = atanf(v.tanRight);
    f.angleUp = atanf(v.tanUp);
    f.angleDown = atanf(v.tanDown);
}
} // namespace

bool LocateViews(View eyes[2], View &head)
{
    const int64_t last = s_xr.lastDisplayTime.load();
    if (!s_xr.running || !last)
        return false;
    // the frame being made now is shown about two of the runtime's frames after the last one it was told of
    const XrTime t = last + 2 * s_xr.period.load();
    XrViewLocateInfo li = { XR_TYPE_VIEW_LOCATE_INFO };
    li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    li.displayTime = t;
    li.space = s_xr.local;
    XrViewState vs = { XR_TYPE_VIEW_STATE };
    XrView xv[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
    uint32_t n = 0;
    if (s_xr.locateViews(s_xr.session, &li, &vs, 2, &n, xv) != XR_SUCCESS || n != 2 ||
        !(vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT))
        return false;
    XrSpaceLocation sl = { XR_TYPE_SPACE_LOCATION };
    if (s_xr.locateSpace(s_xr.view, s_xr.local, t, &sl) != XR_SUCCESS ||
        !(sl.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT))
        return false;
    for (int e = 0; e < 2; ++e)
        ToView(xv[e].pose, &xv[e].fov, eyes[e]);
    ToView(sl.pose, nullptr, head);
    return true;
}

void PushRenderedViews(const View eyes[2])
{
    std::lock_guard<std::mutex> lk(s_xr.viewsMx);
    s_xr.rendered.push_back({ eyes[0], eyes[1] });
    while (s_xr.rendered.size() > 4)
        s_xr.rendered.pop_front();
}

bool TakeRenderedViews(View eyes[2])
{
    std::lock_guard<std::mutex> lk(s_xr.viewsMx);
    if (s_xr.rendered.empty())
        return false;
    eyes[0] = s_xr.rendered.front()[0];
    eyes[1] = s_xr.rendered.front()[1];
    s_xr.rendered.pop_front();
    return true;
}

bool FrameBegin(bool &render)
{
    render = false;
    return Visible() && FrameBeginAny(render);
}

bool FrameBeginAny(bool &render)
{
    render = false;
    if (!s_xr.running)
        return false;
    s_frameMx.lock();
    struct Unlock
    {
        bool keep = false;
        ~Unlock()
        {
            if (!keep)
                s_frameMx.unlock();
        }
    } unlock;
    XrFrameState fs = { XR_TYPE_FRAME_STATE };
    static int s_n;
    const bool log = ++s_n <= 5;
    if (log)
        Com_Printf(8, "[xr] frame %d: waiting (state %d)\n", s_n, (int)s_xr.state);
    if (!Check(s_xr.waitFrame(s_xr.session, nullptr, &fs), "xrWaitFrame"))
        return false;
    if (log)
        Com_Printf(8, "[xr] frame %d: waited, shouldRender %d, period %lld\n", s_n, (int)fs.shouldRender,
                   (long long)fs.predictedDisplayPeriod);
    {
        QueueLock q;
        if (!Check(s_xr.beginFrame(s_xr.session, nullptr), "xrBeginFrame"))
            return false;
    }
    s_xr.displayTime = fs.predictedDisplayTime;
    s_xr.lastDisplayTime = fs.predictedDisplayTime;
    if (fs.predictedDisplayPeriod > 0)
        s_xr.period = fs.predictedDisplayPeriod;
    render = fs.shouldRender == XR_TRUE;
    unlock.keep = true; // (held to FrameEnd)
    return true;
}

bool AcquireEye(int eye, EyeImage &out)
{
    if (eye < 0 || eye > 1 || !s_xr.sc[eye])
        return false;
    uint32_t idx = 0;
    QueueLock q;
    if (!Check(s_xr.acquire(s_xr.sc[eye], nullptr, &idx), "xrAcquireSwapchainImage"))
        return false;
    s_xr.acquired[eye] = true;
    XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
    wi.timeout = XR_INFINITE_DURATION;
    if (!Check(s_xr.waitImage(s_xr.sc[eye], &wi), "xrWaitSwapchainImage"))
        return false;
    out.image = s_xr.images[eye][idx];
    out.format = s_xr.format;
    out.w = s_xr.w[eye];
    out.h = s_xr.h[eye];
    return true;
}

void FrameEnd(bool withImages, const View eyes[2])
{
    QueueLock q;
    for (int e = 0; e < 2; ++e)
        if (s_xr.acquired[e])
        {
            s_xr.release(s_xr.sc[e], nullptr);
            s_xr.acquired[e] = false;
        }
    XrCompositionLayerProjectionView pv[2] = { { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW },
                                               { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW } };
    XrCompositionLayerProjection layer = { XR_TYPE_COMPOSITION_LAYER_PROJECTION };
    const XrCompositionLayerBaseHeader *layers[1] = { reinterpret_cast<XrCompositionLayerBaseHeader *>(&layer) };
    XrFrameEndInfo ei = { XR_TYPE_FRAME_END_INFO };
    ei.displayTime = s_xr.displayTime;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    if (withImages && eyes)
    {
        for (int e = 0; e < 2; ++e)
        {
            FromView(eyes[e], pv[e].pose, pv[e].fov);
            pv[e].subImage.swapchain = s_xr.sc[e];
            pv[e].subImage.imageRect = { { 0, 0 }, { (int32_t)s_xr.w[e], (int32_t)s_xr.h[e] } };
        }
        layer.space = s_xr.local;
        layer.viewCount = 2;
        layer.views = pv;
        ei.layerCount = 1;
        ei.layers = layers;
    }
    Check(s_xr.endFrame(s_xr.session, &ei), "xrEndFrame");
    s_frameMx.unlock();
    static int s_n;
    ++s_n;
    if (s_n % 120 == 0 || s_n <= 5)
        Com_Printf(8, "[xr] frame %d: %s\n", s_n, withImages ? "eyes submitted" : "no images");
}
} // namespace bo1xr
