// BOZportable VR: OpenXR, step one - what the headset's runtime offers. The OpenXR loader is the device's own
// (libopenxr_loader.so.1, loaded at run time: nothing to link, and a machine without one just has no VR). With a
// "vr_probe" file in the game folder (or BO1_VR_PROBE=1) the game asks the runtime at its start for its name, the
// headset, the views' recommended size, the refresh rates, eye tracking and the foveation extensions, writes all of it
// to vr_probe.txt in the game folder and the console log, and goes on as a flat game.
#include "bo1_xr.h"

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
