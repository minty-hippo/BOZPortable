// BOZportable VR: OpenXR, step one - what the headset's runtime offers. The OpenXR loader is the device's own
// (libopenxr_loader.so.1, loaded at run time: nothing to link, and a machine without one just has no VR). With a
// "vr_probe" file in the game folder (or BO1_VR_PROBE=1) the game asks the runtime at its start for its name, the
// headset, the views' recommended size, the refresh rates, eye tracking and the foveation extensions, writes all of it
// to vr_probe.txt in the game folder and the console log, and goes on as a flat game.
#include "bo1_xr.h"

namespace bo1vr
{
void SetGaze(bool valid, float tanX, float tanY); // (bo1_vr.cpp: where foveation keeps full detail)
float ResolutionScale(); // (bo1_vr.cpp: vr_resolution)
}

#include <array>
#include <algorithm>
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
    "XR_VALVE_frame_controller_interaction",       // the Steam Frame controllers' own profile (their bumpers)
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
    // the controllers
    XrActionSet set = XR_NULL_HANDLE;
    XrAction gripPose = XR_NULL_HANDLE, trigger = XR_NULL_HANDLE, squeeze = XR_NULL_HANDLE, stick = XR_NULL_HANDLE,
             stickClick = XR_NULL_HANDLE, thumbTouch = XR_NULL_HANDLE, a = XR_NULL_HANDLE, b = XR_NULL_HANDLE, menu = XR_NULL_HANDLE,
             haptic = XR_NULL_HANDLE;
    XrPath hand[2] = {};
    XrSpace gripSpace[2] = {};
    bool refreshExt = false;
    bool frameExt = false; // XR_VALVE_frame_controller_interaction
    XrAction bumper = XR_NULL_HANDLE;
    // the eyes (XR_EXT_eye_gaze_interaction): their gaze, as a pose
    bool gazeExt = false;
    // the hands' joints (XR_EXT_hand_tracking)
    bool handExt = false;
    XrHandTrackerEXT handTracker[2] = {};
    PFN_xrLocateHandJointsEXT locateJoints = nullptr;
    XrAction gaze = XR_NULL_HANDLE;
    XrSpace gazeSpace = XR_NULL_HANDLE;
    // the flat picture (loading screens, menus) on a screen in front of the player while there are no eyes
    XrSwapchain quad = XR_NULL_HANDLE;
    std::vector<VkImage> quadImages;
    uint32_t quadW = 1920, quadH = 1080; // (16:9: the game's menus and loading screens as made, not squared)
    bool quadAcquired = false;
    std::atomic<int64_t> lastLocateTime{ 0 };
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
    if (has(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME))
    {
        enable.push_back(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
        s_xr.refreshExt = true;
    }
    if (has(XR_EXT_HAND_TRACKING_EXTENSION_NAME))
    {
        enable.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME); // (each finger posed as it's held)
        s_xr.handExt = true;
    }
    if (has("XR_VALVE_frame_controller_interaction"))
    {
        enable.push_back("XR_VALVE_frame_controller_interaction"); // (the Frame controllers' own bindings: bumpers)
        s_xr.frameExt = true;
    }
    if (has(XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME))
    {
        enable.push_back(XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME); // (eye-tracked foveation)
        s_xr.gazeExt = true;
    }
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
    if (s_xr.handExt)
    {
        XrSystemHandTrackingPropertiesEXT ht = { XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT };
        XrSystemProperties sp = { XR_TYPE_SYSTEM_PROPERTIES };
        sp.next = &ht;
        if (auto props = Fn<PFN_xrGetSystemProperties>(s_xr.inst, "xrGetSystemProperties"))
            props(s_xr.inst, s_xr.sys, &sp);
        s_xr.handExt = ht.supportsHandTracking != XR_FALSE;
        Com_Printf(8, "[xr] hand tracking: %s\n", s_xr.handExt ? "yes (each finger posed as tracked)" : "no");
    }
    if (s_xr.gazeExt)
    {
        // the eyes tracked (the extension can be there with no eye tracker in the headset)
        XrSystemEyeGazeInteractionPropertiesEXT eye = { XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT };
        XrSystemProperties sp = { XR_TYPE_SYSTEM_PROPERTIES };
        sp.next = &eye;
        if (auto props = Fn<PFN_xrGetSystemProperties>(s_xr.inst, "xrGetSystemProperties"))
            props(s_xr.inst, s_xr.sys, &sp);
        s_xr.gazeExt = eye.supportsEyeGazeInteraction != XR_FALSE;
        Com_Printf(8, "[xr] eye tracking: %s\n", s_xr.gazeExt ? "yes (eye-tracked foveation available: r_foveation 2)" : "no");
    }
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
        // the runtime's recommended size, scaled (vr_resolution: sharper, or lighter); in steps of 16, within its max
        const float sc = bo1vr::ResolutionScale();
        auto scaled = [&](uint32_t r, uint32_t mx) {
            uint32_t v = (uint32_t)(r * sc / 16.0f + 0.5f) * 16u;
            return std::max(256u, std::min(v, mx ? mx : v));
        };
        s_xr.w[i] = scaled(vv[i].recommendedImageRectWidth, vv[i].maxImageRectWidth);
        s_xr.h[i] = scaled(vv[i].recommendedImageRectHeight, vv[i].maxImageRectHeight);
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
    Com_Printf(8, "[xr] eyes drawn at %ux%u (%.0f%% of the recommended %ux%u)\n", s_xr.w[0], s_xr.h[0],
               bo1vr::ResolutionScale() * 100.0f, vv.empty() ? 0u : vv[0].recommendedImageRectWidth,
               vv.empty() ? 0u : vv[0].recommendedImageRectHeight);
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

namespace
{
XrPath Path(const char *s)
{
    XrPath p = XR_NULL_PATH;
    Fn<PFN_xrStringToPath>(s_xr.inst, "xrStringToPath")(s_xr.inst, s, &p);
    return p;
}

// the controllers' actions: both hands' grip pose, trigger, grip, stick (and its click), the two face buttons, menu,
// and the buzz; bindings suggested for the controllers SteamVR knows (it maps the Steam Frame's onto them)
void MakeActions()
{
    s_xr.hand[0] = Path("/user/hand/left");
    s_xr.hand[1] = Path("/user/hand/right");
    XrActionSetCreateInfo si = { XR_TYPE_ACTION_SET_CREATE_INFO };
    snprintf(si.actionSetName, sizeof(si.actionSetName), "gameplay");
    snprintf(si.localizedActionSetName, sizeof(si.localizedActionSetName), "Gameplay");
    if (!Check(Fn<PFN_xrCreateActionSet>(s_xr.inst, "xrCreateActionSet")(s_xr.inst, &si, &s_xr.set), "xrCreateActionSet"))
        return;
    auto makeAction = [](const char *name, const char *loc, XrActionType type, XrAction &out) {
        XrActionCreateInfo ai = { XR_TYPE_ACTION_CREATE_INFO };
        snprintf(ai.actionName, sizeof(ai.actionName), "%s", name);
        snprintf(ai.localizedActionName, sizeof(ai.localizedActionName), "%s", loc);
        ai.actionType = type;
        ai.countSubactionPaths = 2;
        ai.subactionPaths = s_xr.hand;
        Check(Fn<PFN_xrCreateAction>(s_xr.inst, "xrCreateAction")(s_xr.set, &ai, &out), name);
    };
    makeAction("grip_pose", "Hand pose", XR_ACTION_TYPE_POSE_INPUT, s_xr.gripPose);
    makeAction("trigger", "Trigger", XR_ACTION_TYPE_FLOAT_INPUT, s_xr.trigger);
    makeAction("squeeze", "Grip", XR_ACTION_TYPE_FLOAT_INPUT, s_xr.squeeze);
    makeAction("stick", "Thumbstick", XR_ACTION_TYPE_VECTOR2F_INPUT, s_xr.stick);
    makeAction("stick_click", "Thumbstick click", XR_ACTION_TYPE_BOOLEAN_INPUT, s_xr.stickClick);
    makeAction("thumb_touch", "Thumb resting", XR_ACTION_TYPE_BOOLEAN_INPUT, s_xr.thumbTouch);
    makeAction("button_a", "A / X", XR_ACTION_TYPE_BOOLEAN_INPUT, s_xr.a);
    makeAction("button_b", "B / Y", XR_ACTION_TYPE_BOOLEAN_INPUT, s_xr.b);
    makeAction("menu", "Menu", XR_ACTION_TYPE_BOOLEAN_INPUT, s_xr.menu);
    makeAction("bumper", "Bumper", XR_ACTION_TYPE_BOOLEAN_INPUT, s_xr.bumper);
    makeAction("haptic", "Vibration", XR_ACTION_TYPE_VIBRATION_OUTPUT, s_xr.haptic);
    auto suggest = Fn<PFN_xrSuggestInteractionProfileBindings>(s_xr.inst, "xrSuggestInteractionProfileBindings");
    struct B
    {
        XrAction *action;
        const char *path;
    };
    auto profile = [&](const char *prof, std::initializer_list<B> list) {
        std::vector<XrActionSuggestedBinding> v;
        for (const B &b : list)
            v.push_back({ *b.action, Path(b.path) });
        XrInteractionProfileSuggestedBinding sb = { XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
        sb.interactionProfile = Path(prof);
        sb.countSuggestedBindings = (uint32_t)v.size();
        sb.suggestedBindings = v.data();
        const XrResult r = suggest(s_xr.inst, &sb);
        Com_Printf(8, "[xr] bindings for %s: %s (%d)\n", prof, XR_SUCCEEDED(r) ? "taken" : "refused", (int)r);
    };
    // the Steam Frame's own (with its extension: its bumpers too), and the Touch and Index controllers' (both hands
    // alike but the face buttons and menu)
    if (s_xr.frameExt)
        profile("/interaction_profiles/valve/frame_controller",
                { { &s_xr.gripPose, "/user/hand/left/input/grip/pose" },
                  { &s_xr.gripPose, "/user/hand/right/input/grip/pose" },
                  { &s_xr.trigger, "/user/hand/left/input/trigger/value" },
                  { &s_xr.trigger, "/user/hand/right/input/trigger/value" },
                  { &s_xr.squeeze, "/user/hand/left/input/squeeze/value" },
                  { &s_xr.squeeze, "/user/hand/right/input/squeeze/value" },
                  { &s_xr.stick, "/user/hand/left/input/thumbstick" },
                  { &s_xr.stick, "/user/hand/right/input/thumbstick" },
                  { &s_xr.stickClick, "/user/hand/left/input/thumbstick/click" },
                  { &s_xr.stickClick, "/user/hand/right/input/thumbstick/click" },
                  { &s_xr.thumbTouch, "/user/hand/left/input/thumbstick/touch" },
                  { &s_xr.thumbTouch, "/user/hand/right/input/thumbstick/touch" },
                  // (the left has a d-pad where the right has its face buttons: its bottom as X, its top as Y; the
                  // right's three top buttons all as B, as the runtime maps Touch's)
                  { &s_xr.thumbTouch, "/user/hand/left/input/dpad_down/touch" },
                  { &s_xr.thumbTouch, "/user/hand/left/input/dpad_up/touch" },
                  { &s_xr.thumbTouch, "/user/hand/right/input/a/touch" },
                  { &s_xr.thumbTouch, "/user/hand/right/input/b/touch" },
                  { &s_xr.a, "/user/hand/left/input/dpad_down/click" },
                  { &s_xr.a, "/user/hand/right/input/a/click" },
                  { &s_xr.b, "/user/hand/left/input/dpad_up/click" },
                  { &s_xr.b, "/user/hand/left/input/dpad_left/click" },
                  { &s_xr.b, "/user/hand/left/input/dpad_right/click" },
                  { &s_xr.b, "/user/hand/right/input/b/click" },
                  { &s_xr.b, "/user/hand/right/input/x/click" },
                  { &s_xr.b, "/user/hand/right/input/y/click" },
                  { &s_xr.bumper, "/user/hand/left/input/bumper/click" },
                  { &s_xr.bumper, "/user/hand/right/input/bumper/click" },
                  { &s_xr.menu, "/user/hand/left/input/view/click" },
                  { &s_xr.menu, "/user/hand/right/input/menu/click" },
                  { &s_xr.haptic, "/user/hand/left/output/haptic" },
                  { &s_xr.haptic, "/user/hand/right/output/haptic" } });
    for (const char *prof : { "/interaction_profiles/oculus/touch_controller" })
        profile(prof, { { &s_xr.gripPose, "/user/hand/left/input/grip/pose" },
                        { &s_xr.gripPose, "/user/hand/right/input/grip/pose" },
                        { &s_xr.trigger, "/user/hand/left/input/trigger/value" },
                        { &s_xr.trigger, "/user/hand/right/input/trigger/value" },
                        { &s_xr.squeeze, "/user/hand/left/input/squeeze/value" },
                        { &s_xr.squeeze, "/user/hand/right/input/squeeze/value" },
                        { &s_xr.stick, "/user/hand/left/input/thumbstick" },
                        { &s_xr.stick, "/user/hand/right/input/thumbstick" },
                        { &s_xr.stickClick, "/user/hand/left/input/thumbstick/click" },
                        { &s_xr.stickClick, "/user/hand/right/input/thumbstick/click" },
                        { &s_xr.thumbTouch, "/user/hand/left/input/thumbstick/touch" },
                        { &s_xr.thumbTouch, "/user/hand/right/input/thumbstick/touch" },
                        { &s_xr.thumbTouch, "/user/hand/left/input/x/touch" },
                        { &s_xr.thumbTouch, "/user/hand/right/input/a/touch" },
                        { &s_xr.thumbTouch, "/user/hand/left/input/y/touch" },
                        { &s_xr.thumbTouch, "/user/hand/right/input/b/touch" },
                        { &s_xr.a, "/user/hand/left/input/x/click" },
                        { &s_xr.a, "/user/hand/right/input/a/click" },
                        { &s_xr.b, "/user/hand/left/input/y/click" },
                        { &s_xr.b, "/user/hand/right/input/b/click" },
                        { &s_xr.menu, "/user/hand/left/input/menu/click" },
                        { &s_xr.haptic, "/user/hand/left/output/haptic" },
                        { &s_xr.haptic, "/user/hand/right/output/haptic" } });
    profile("/interaction_profiles/valve/index_controller",
            { { &s_xr.gripPose, "/user/hand/left/input/grip/pose" },
              { &s_xr.gripPose, "/user/hand/right/input/grip/pose" },
              { &s_xr.trigger, "/user/hand/left/input/trigger/value" },
              { &s_xr.trigger, "/user/hand/right/input/trigger/value" },
              { &s_xr.squeeze, "/user/hand/left/input/squeeze/value" },
              { &s_xr.squeeze, "/user/hand/right/input/squeeze/value" },
              { &s_xr.stick, "/user/hand/left/input/thumbstick" },
              { &s_xr.stick, "/user/hand/right/input/thumbstick" },
              { &s_xr.stickClick, "/user/hand/left/input/thumbstick/click" },
              { &s_xr.stickClick, "/user/hand/right/input/thumbstick/click" },
              { &s_xr.thumbTouch, "/user/hand/left/input/thumbstick/touch" },
              { &s_xr.thumbTouch, "/user/hand/right/input/thumbstick/touch" },
              { &s_xr.thumbTouch, "/user/hand/left/input/a/touch" },
              { &s_xr.thumbTouch, "/user/hand/right/input/a/touch" },
              { &s_xr.thumbTouch, "/user/hand/left/input/b/touch" },
              { &s_xr.thumbTouch, "/user/hand/right/input/b/touch" },
              { &s_xr.a, "/user/hand/left/input/a/click" },
              { &s_xr.a, "/user/hand/right/input/a/click" },
              { &s_xr.b, "/user/hand/left/input/b/click" },
              { &s_xr.b, "/user/hand/right/input/b/click" },
              { &s_xr.haptic, "/user/hand/left/output/haptic" },
              { &s_xr.haptic, "/user/hand/right/output/haptic" } });
    for (int h = 0; h < 2; ++h)
    {
        XrActionSpaceCreateInfo ci = { XR_TYPE_ACTION_SPACE_CREATE_INFO };
        ci.action = s_xr.gripPose;
        ci.subactionPath = s_xr.hand[h];
        ci.poseInActionSpace.orientation.w = 1.0f;
        Check(Fn<PFN_xrCreateActionSpace>(s_xr.inst, "xrCreateActionSpace")(s_xr.session, &ci, &s_xr.gripSpace[h]),
              "xrCreateActionSpace");
    }
    if (s_xr.gazeExt)
    {
        XrActionCreateInfo ai = { XR_TYPE_ACTION_CREATE_INFO };
        snprintf(ai.actionName, sizeof(ai.actionName), "eye_gaze");
        snprintf(ai.localizedActionName, sizeof(ai.localizedActionName), "Eye gaze");
        ai.actionType = XR_ACTION_TYPE_POSE_INPUT;
        if (Check(Fn<PFN_xrCreateAction>(s_xr.inst, "xrCreateAction")(s_xr.set, &ai, &s_xr.gaze), "eye_gaze"))
        {
            XrPath prof = XR_NULL_PATH, path = XR_NULL_PATH;
            auto toPath = Fn<PFN_xrStringToPath>(s_xr.inst, "xrStringToPath");
            toPath(s_xr.inst, "/interaction_profiles/ext/eye_gaze_interaction", &prof);
            toPath(s_xr.inst, "/user/eyes_ext/input/gaze_ext/pose", &path);
            XrActionSuggestedBinding b = { s_xr.gaze, path };
            XrInteractionProfileSuggestedBinding sb = { XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
            sb.interactionProfile = prof;
            sb.countSuggestedBindings = 1;
            sb.suggestedBindings = &b;
            Check(suggest(s_xr.inst, &sb), "xrSuggestInteractionProfileBindings (eye gaze)");
            XrActionSpaceCreateInfo ci = { XR_TYPE_ACTION_SPACE_CREATE_INFO };
            ci.action = s_xr.gaze;
            ci.poseInActionSpace.orientation.w = 1.0f;
            Check(Fn<PFN_xrCreateActionSpace>(s_xr.inst, "xrCreateActionSpace")(s_xr.session, &ci, &s_xr.gazeSpace),
                  "xrCreateActionSpace (eye gaze)");
        }
    }
    XrSessionActionSetsAttachInfo at = { XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO };
    at.countActionSets = 1;
    at.actionSets = &s_xr.set;
    Check(Fn<PFN_xrAttachSessionActionSets>(s_xr.inst, "xrAttachSessionActionSets")(s_xr.session, &at),
          "xrAttachSessionActionSets");
}
} // namespace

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
    MakeActions();
    if (s_xr.handExt)
    {
        auto create = Fn<PFN_xrCreateHandTrackerEXT>(s_xr.inst, "xrCreateHandTrackerEXT");
        s_xr.locateJoints = Fn<PFN_xrLocateHandJointsEXT>(s_xr.inst, "xrLocateHandJointsEXT");
        for (int h = 0; h < 2 && create && s_xr.locateJoints; ++h)
        {
            XrHandTrackerCreateInfoEXT hc = { XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT };
            hc.hand = h ? XR_HAND_RIGHT_EXT : XR_HAND_LEFT_EXT;
            hc.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
            if (!Check(create(s_xr.session, &hc, &s_xr.handTracker[h]), "xrCreateHandTrackerEXT"))
                s_xr.handTracker[h] = XR_NULL_HANDLE;
        }
    }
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
    {
        XrSwapchainCreateInfo sc = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
        sc.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        sc.format = s_xr.format;
        sc.sampleCount = 1;
        sc.width = s_xr.quadW;
        sc.height = s_xr.quadH;
        sc.faceCount = sc.arraySize = sc.mipCount = 1;
        if (Check(makeSc(s_xr.session, &sc, &s_xr.quad), "xrCreateSwapchain (screen)"))
        {
            uint32_t ni = 0;
            enumImages(s_xr.quad, 0, &ni, nullptr);
            std::vector<XrSwapchainImageVulkan2KHR> imgs(ni, { XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR });
            enumImages(s_xr.quad, ni, &ni, reinterpret_cast<XrSwapchainImageBaseHeader *>(imgs.data()));
            for (const auto &im : imgs)
                s_xr.quadImages.push_back(im.image);
        }
    }
    // the display's rate: BO1_VR_HZ, else 90
    if (s_xr.refreshExt)
    {
        auto enumRates = Fn<PFN_xrEnumerateDisplayRefreshRatesFB>(s_xr.inst, "xrEnumerateDisplayRefreshRatesFB");
        auto setRate = Fn<PFN_xrRequestDisplayRefreshRateFB>(s_xr.inst, "xrRequestDisplayRefreshRateFB");
        uint32_t nr = 0;
        if (enumRates && setRate && enumRates(s_xr.session, 0, &nr, nullptr) == XR_SUCCESS && nr)
        {
            std::vector<float> rates(nr);
            enumRates(s_xr.session, nr, &nr, rates.data());
            const char *env = getenv("BO1_VR_HZ");
            const float want = env && *env ? (float)atof(env) : 90.0f;
            float best = rates[0];
            std::string list;
            for (float r : rates)
            {
                list += " " + std::to_string((int)(r + 0.5f));
                if (fabsf(r - want) < fabsf(best - want))
                    best = r;
            }
            const XrResult r = setRate(s_xr.session, best);
            Com_Printf(8, "[xr] refresh rates:%s; asked for %.0f Hz: %d\n", list.c_str(), best, (int)r);
        }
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
        else if (ev.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING)
        {
            // (the runtime recentred or relocated its space: the game centres on the head again)
            Com_Printf(8, "[xr] the local space is changing: recentring\n");
            Recenter();
        }
        ev = { XR_TYPE_EVENT_DATA_BUFFER };
    }
}

// the display's time per frame, ms (90 Hz's until the runtime says)
float FramePeriodMs()
{
    const int64_t p = s_xr.period.load();
    return p > 0 ? (float)(p / 1e6) : 1000.0f / 90.0f;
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
// the game's centre in the runtime's local space: where the head was when the session began (or was last recentred).
// The runtime's local space can keep its origin from where the headset was set up (another room, another floor): the
// head then starts metres from it and the game's view goes with it, through the floor or walls. Every pose the game
// reads has this taken off, and every pose it hands back (the eyes' views, the flat screen) has it put back on.
float s_center[3];
bool s_centerSet;
// the flat screen (menus, loading): placed in front of the head as it first shows, where it stays until it goes
XrPosef s_lastHeadRaw = { { 0, 0, 0, 1 }, { 0, 0, 0 } };
XrPosef s_screenPose = { { 0, 0, 0, 1 }, { 0, 0, -2 } };
float s_screenSize[2] = { 1.8f, 1.0f };
bool s_screenPlaced, s_screenWas;
std::atomic<bool> s_wantScreen{ false };
std::atomic<bool> s_recenter{ false };
int64_t s_farSince;

void ToView(const XrPosef &p, const XrFovf *f, View &v)
{
    v.pos[0] = p.position.x - s_center[0];
    v.pos[1] = p.position.y - s_center[1];
    v.pos[2] = p.position.z - s_center[2];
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
    p.position = { v.pos[0] + s_center[0], v.pos[1] + s_center[1], v.pos[2] + s_center[2] };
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
    s_xr.lastLocateTime = t;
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
    {
        // recentring: at the start, when asked (vr_recenter, the runtime's own recentre), and when the head has been
        // more than 1.2 m above or below the centre for a second (no crouch or jump does that: the space moved)
        const float *hp = &sl.pose.position.x;
        const float dy = hp[1] - s_center[1];
        bool now = !s_centerSet || s_recenter.exchange(false);
        if (!now && (dy > 1.2f || dy < -1.2f))
        {
            if (!s_farSince)
                s_farSince = t;
            else if (t - s_farSince > 1000000000LL)
                now = true;
        }
        else
            s_farSince = 0;
        if (now && (sl.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT))
        {
            Com_Printf(8, "[xr] centred on the head: %.2f %.2f %.2f (was %.2f %.2f %.2f)\n", hp[0], hp[1], hp[2],
                       s_center[0], s_center[1], s_center[2]);
            s_center[0] = hp[0];
            s_center[1] = hp[1];
            s_center[2] = hp[2];
            s_centerSet = true;
            s_farSince = 0;
        }
    }
    for (int e = 0; e < 2; ++e)
        ToView(xv[e].pose, &xv[e].fov, eyes[e]);
    ToView(sl.pose, nullptr, head);
    s_lastHeadRaw = sl.pose;
    return true;
}

void Recenter()
{
    s_recenter = true;
}

void WantScreen(bool want)
{
    s_wantScreen = want;
}

bool WantsScreen()
{
    return s_wantScreen;
}

bool ScreenPose(float pos[3], float rot[4], float size[2])
{
    if (!s_screenPlaced)
        return false;
    pos[0] = s_screenPose.position.x - s_center[0];
    pos[1] = s_screenPose.position.y - s_center[1];
    pos[2] = s_screenPose.position.z - s_center[2];
    rot[0] = s_screenPose.orientation.x;
    rot[1] = s_screenPose.orientation.y;
    rot[2] = s_screenPose.orientation.z;
    rot[3] = s_screenPose.orientation.w;
    size[0] = s_screenSize[0];
    size[1] = s_screenSize[1];
    return true;
}

bool ReadControllers(Controllers &out)
{
    memset(&out, 0, sizeof(out));
    const XrTime t = s_xr.lastLocateTime.load();
    if (!s_xr.running || !s_xr.set || !t)
        return false;
    static auto sync = Fn<PFN_xrSyncActions>(s_xr.inst, "xrSyncActions");
    static auto getFloat = Fn<PFN_xrGetActionStateFloat>(s_xr.inst, "xrGetActionStateFloat");
    static auto getBool = Fn<PFN_xrGetActionStateBoolean>(s_xr.inst, "xrGetActionStateBoolean");
    static auto getVec = Fn<PFN_xrGetActionStateVector2f>(s_xr.inst, "xrGetActionStateVector2f");
    XrActiveActionSet as = { s_xr.set, XR_NULL_PATH };
    XrActionsSyncInfo si = { XR_TYPE_ACTIONS_SYNC_INFO };
    si.countActiveActionSets = 1;
    si.activeActionSets = &as;
    if (sync(s_xr.session, &si) != XR_SUCCESS) // (not focused: nothing)
        return false;
    for (int h = 0; h < 2; ++h)
    {
        XrActionStateGetInfo gi = { XR_TYPE_ACTION_STATE_GET_INFO };
        gi.subactionPath = s_xr.hand[h];
        XrActionStateFloat f = { XR_TYPE_ACTION_STATE_FLOAT };
        gi.action = s_xr.trigger;
        if (getFloat(s_xr.session, &gi, &f) == XR_SUCCESS)
            out.trigger[h] = f.currentState;
        gi.action = s_xr.squeeze;
        f = { XR_TYPE_ACTION_STATE_FLOAT };
        if (getFloat(s_xr.session, &gi, &f) == XR_SUCCESS)
            out.squeeze[h] = f.currentState;
        XrActionStateVector2f v = { XR_TYPE_ACTION_STATE_VECTOR2F };
        gi.action = s_xr.stick;
        if (getVec(s_xr.session, &gi, &v) == XR_SUCCESS)
        {
            out.stick[h][0] = v.currentState.x;
            out.stick[h][1] = v.currentState.y;
        }
        auto boolOf = [&](XrAction a) {
            XrActionStateBoolean b = { XR_TYPE_ACTION_STATE_BOOLEAN };
            gi.action = a;
            return getBool(s_xr.session, &gi, &b) == XR_SUCCESS && b.currentState;
        };
        out.stickClick[h] = boolOf(s_xr.stickClick);
        out.thumbTouch[h] = boolOf(s_xr.thumbTouch);
        out.a[h] = boolOf(s_xr.a);
        out.b[h] = boolOf(s_xr.b);
        out.bumper[h] = s_xr.bumper && boolOf(s_xr.bumper);
        out.menu = out.menu || boolOf(s_xr.menu);
        XrSpaceVelocity vel = { XR_TYPE_SPACE_VELOCITY };
        XrSpaceLocation sl = { XR_TYPE_SPACE_LOCATION };
        sl.next = &vel;
        if (s_xr.locateSpace(s_xr.gripSpace[h], s_xr.local, t, &sl) == XR_SUCCESS &&
            (sl.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) &&
            (sl.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT))
        {
            out.active[h] = true;
            ToView(sl.pose, nullptr, out.grip[h]);
            if (vel.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT)
            {
                out.vel[h][0] = vel.linearVelocity.x;
                out.vel[h][1] = vel.linearVelocity.y;
                out.vel[h][2] = vel.linearVelocity.z;
            }
        }
    }
    // each finger's curl from the hand's joints: the bends along it (between its bones), summed, as a share of a
    // fully closed finger's
    for (int h = 0; h < 2; ++h)
    {
        out.fingersValid[h] = false;
        if (!s_xr.locateJoints || s_xr.handTracker[h] == XR_NULL_HANDLE)
            continue;
        XrHandJointLocationEXT j[XR_HAND_JOINT_COUNT_EXT];
        XrHandJointLocationsEXT jl = { XR_TYPE_HAND_JOINT_LOCATIONS_EXT };
        jl.jointCount = XR_HAND_JOINT_COUNT_EXT;
        jl.jointLocations = j;
        XrHandJointsLocateInfoEXT li = { XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT };
        li.baseSpace = s_xr.local;
        li.time = t;
        if (s_xr.locateJoints(s_xr.handTracker[h], &li, &jl) != XR_SUCCESS || !jl.isActive)
            continue;
        // (the finger's joints, palm to tip; the thumb has no intermediate)
        static const int kChains[5][5] = {
            { XR_HAND_JOINT_INDEX_METACARPAL_EXT, XR_HAND_JOINT_INDEX_PROXIMAL_EXT, XR_HAND_JOINT_INDEX_INTERMEDIATE_EXT,
              XR_HAND_JOINT_INDEX_DISTAL_EXT, XR_HAND_JOINT_INDEX_TIP_EXT },
            { XR_HAND_JOINT_MIDDLE_METACARPAL_EXT, XR_HAND_JOINT_MIDDLE_PROXIMAL_EXT, XR_HAND_JOINT_MIDDLE_INTERMEDIATE_EXT,
              XR_HAND_JOINT_MIDDLE_DISTAL_EXT, XR_HAND_JOINT_MIDDLE_TIP_EXT },
            { XR_HAND_JOINT_RING_METACARPAL_EXT, XR_HAND_JOINT_RING_PROXIMAL_EXT, XR_HAND_JOINT_RING_INTERMEDIATE_EXT,
              XR_HAND_JOINT_RING_DISTAL_EXT, XR_HAND_JOINT_RING_TIP_EXT },
            { XR_HAND_JOINT_LITTLE_METACARPAL_EXT, XR_HAND_JOINT_LITTLE_PROXIMAL_EXT, XR_HAND_JOINT_LITTLE_INTERMEDIATE_EXT,
              XR_HAND_JOINT_LITTLE_DISTAL_EXT, XR_HAND_JOINT_LITTLE_TIP_EXT },
            { XR_HAND_JOINT_THUMB_METACARPAL_EXT, XR_HAND_JOINT_THUMB_PROXIMAL_EXT, XR_HAND_JOINT_THUMB_DISTAL_EXT,
              XR_HAND_JOINT_THUMB_TIP_EXT, -1 },
        };
        bool ok = true;
        for (int f = 0; f < 5 && ok; ++f)
        {
            float bend = 0.0f, prev[3] = {};
            int n = 0;
            for (int k = 0; k + 1 < 5 && kChains[f][k + 1] >= 0; ++k)
            {
                const XrHandJointLocationEXT &a = j[kChains[f][k]], &b = j[kChains[f][k + 1]];
                if (!(a.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) ||
                    !(b.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT))
                {
                    ok = false;
                    break;
                }
                float d[3] = { b.pose.position.x - a.pose.position.x, b.pose.position.y - a.pose.position.y,
                               b.pose.position.z - a.pose.position.z };
                const float l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                if (l < 1e-4f)
                    continue;
                for (float &c : d)
                    c /= l;
                if (n++)
                    bend += acosf(std::max(-1.0f, std::min(1.0f, prev[0] * d[0] + prev[1] * d[1] + prev[2] * d[2])));
                memcpy(prev, d, sizeof(prev));
            }
            // (a closed finger bends about 230 degrees along its three joints, a thumb about 120 along its two)
            out.finger[h][f] = std::max(0.0f, std::min(1.0f, bend / (f == 4 ? 2.1f : 4.0f)));
        }
        out.fingersValid[h] = ok;
    }
    // the eyes' gaze, in the head's frame (as the views' tangents): where foveation keeps full detail
    bool gazeOk = false;
    if (s_xr.gazeSpace != XR_NULL_HANDLE)
    {
        XrSpaceLocation gl = { XR_TYPE_SPACE_LOCATION };
        if (s_xr.locateSpace(s_xr.gazeSpace, s_xr.view, t, &gl) == XR_SUCCESS &&
            (gl.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) &&
            (gl.locationFlags & XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT))
        {
            // the gaze's -z, turned by its orientation
            const XrQuaternionf &q = gl.pose.orientation;
            const float dx = -2.0f * (q.x * q.z + q.w * q.y);
            const float dy = -2.0f * (q.y * q.z - q.w * q.x);
            const float dz = -(1.0f - 2.0f * (q.x * q.x + q.y * q.y));
            if (dz < -0.2f)
            {
                bo1vr::SetGaze(true, dx / -dz, dy / -dz);
                gazeOk = true;
            }
        }
    }
    if (!gazeOk)
        bo1vr::SetGaze(false, 0.0f, 0.0f);
    return true;
}

void Haptic(int hand, float amplitude, float seconds)
{
    if (!s_xr.running || !s_xr.haptic || hand < 0 || hand > 1 || amplitude <= 0.0f)
        return;
    static auto apply = Fn<PFN_xrApplyHapticFeedback>(s_xr.inst, "xrApplyHapticFeedback");
    XrHapticActionInfo hi = { XR_TYPE_HAPTIC_ACTION_INFO };
    hi.action = s_xr.haptic;
    hi.subactionPath = s_xr.hand[hand];
    XrHapticVibration v = { XR_TYPE_HAPTIC_VIBRATION };
    v.amplitude = amplitude > 1.0f ? 1.0f : amplitude;
    v.duration = (XrDuration)(seconds * 1e9);
    v.frequency = XR_FREQUENCY_UNSPECIFIED;
    apply(s_xr.session, &hi, reinterpret_cast<XrHapticBaseHeader *>(&v));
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

bool AcquireScreen(EyeImage &out)
{
    if (!s_xr.quad || s_xr.quadImages.empty())
        return false;
    uint32_t idx = 0;
    QueueLock q;
    if (!Check(s_xr.acquire(s_xr.quad, nullptr, &idx), "xrAcquireSwapchainImage (screen)"))
        return false;
    s_xr.quadAcquired = true;
    XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
    wi.timeout = XR_INFINITE_DURATION;
    if (!Check(s_xr.waitImage(s_xr.quad, &wi), "xrWaitSwapchainImage (screen)"))
        return false;
    out.image = s_xr.quadImages[idx];
    out.format = s_xr.format;
    out.w = s_xr.quadW;
    out.h = s_xr.quadH;
    return true;
}

void FrameEnd(bool withImages, const View eyes[2])
{
    QueueLock q;
    // the flat screen: two metres ahead of where the session began, at eye height, 1.8 m across
    XrCompositionLayerQuad quadLayer = { XR_TYPE_COMPOSITION_LAYER_QUAD };
    const bool screen = s_xr.quadAcquired;
    if (screen)
    {
        s_xr.release(s_xr.quad, nullptr);
        s_xr.quadAcquired = false;
        quadLayer.space = s_xr.local;
        quadLayer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        quadLayer.subImage.swapchain = s_xr.quad;
        quadLayer.subImage.imageRect = { { 0, 0 }, { (int32_t)s_xr.quadW, (int32_t)s_xr.quadH } };
        if (!s_screenWas)
        {
            // as it first shows: 1.6 m ahead of the head, level, turned to face it (its yaw only)
            const XrQuaternionf &q = s_lastHeadRaw.orientation;
            // (the head's forward, -z, flattened)
            float fx = -(2.0f * (q.x * q.z + q.w * q.y)), fz = -(1.0f - 2.0f * (q.x * q.x + q.y * q.y));
            const float l = sqrtf(fx * fx + fz * fz);
            if (l > 1e-3f)
            {
                fx /= l;
                fz /= l;
            }
            else
            {
                fx = 0.0f;
                fz = -1.0f;
            }
            const float yaw = atan2f(-fx, -fz);
            s_screenPose.orientation = { 0.0f, sinf(yaw * 0.5f), 0.0f, cosf(yaw * 0.5f) };
            s_screenPose.position = { s_lastHeadRaw.position.x + fx * 1.6f, s_lastHeadRaw.position.y - 0.1f,
                                      s_lastHeadRaw.position.z + fz * 1.6f };
            s_screenSize[0] = 1.6f;
            s_screenSize[1] = 1.6f * (float)s_xr.quadH / (float)s_xr.quadW;
            s_screenPlaced = true;
        }
        quadLayer.pose = s_screenPose;
        quadLayer.size = { s_screenSize[0], s_screenSize[1] };
    }
    s_screenWas = screen;
    for (int e = 0; e < 2; ++e)
        if (s_xr.acquired[e])
        {
            s_xr.release(s_xr.sc[e], nullptr);
            s_xr.acquired[e] = false;
        }
    XrCompositionLayerProjectionView pv[2] = { { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW },
                                               { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW } };
    XrCompositionLayerProjection layer = { XR_TYPE_COMPOSITION_LAYER_PROJECTION };
    const XrCompositionLayerBaseHeader *layers[2] = { reinterpret_cast<XrCompositionLayerBaseHeader *>(&layer),
                                                      reinterpret_cast<XrCompositionLayerBaseHeader *>(&quadLayer) };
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
        ei.layerCount = screen ? 2 : 1; // (a menu over the game: the flat screen in front of it)
        ei.layers = layers;
    }
    else if (screen)
    {
        layers[0] = reinterpret_cast<XrCompositionLayerBaseHeader *>(&quadLayer);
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
