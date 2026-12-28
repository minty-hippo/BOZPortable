// BOZportable VR (OpenXR on the native Vulkan renderer): the headset's session, its frames and its eye images
// (bo1_xr.cpp). With BO1_VR=1 (or a "vr" file in the game folder) and a runtime, the renderer's Vulkan instance and
// device are made through the runtime (XR_KHR_vulkan_enable2), a session starts on the device, and each frame the two
// eyes the game drew are copied into the runtime's images (vulkan/vk_device.cpp: Present).
#pragma once

#include <cstdint>
#include <mutex>
#include <vulkan/vulkan.h>

namespace bo1xr
{
// a view in the headset's local space (metres; x right, y up, -z forward), and its field of view (tangents)
struct View
{
    float pos[3];
    float rot[4]; // x y z w
    float tanLeft, tanRight, tanUp, tanDown;
};

// the runtime, the headset and the instance made (before the renderer's Vulkan): false without them
bool Init(const char *gameDir);
bool Enabled();
// the renderer's Vulkan, made through the runtime (it adds what it needs)
VkResult CreateVkInstance(const VkInstanceCreateInfo *ci, VkInstance *out);
VkPhysicalDevice PhysicalDevice(VkInstance inst);
VkResult CreateVkDevice(VkPhysicalDevice phys, const VkDeviceCreateInfo *ci, VkDevice *out);
// the renderer's lock on its queue: held while the runtime may use the queue too (begin / end frame, its images)
void SetQueueLock(std::mutex *m);
// the session on the renderer's device and queue
bool CreateSession(VkInstance inst, VkPhysicalDevice phys, VkDevice dev, uint32_t queueFamily, uint32_t queueIndex);
// the runtime's events (the session's state): once a frame, from the render thread
void PollEvents();
// the session runs: frames wanted
bool Running();
float FramePeriodMs(); // the display's time per frame (ms)
// the headset shows the game (the session visible or focused: it's worn, and the game is the one in front)
bool Visible();

// the game's thread: where the head and eyes will be when the frame being made now is shown
bool LocateViews(View eyes[2], View &head);
// the game centred on the head again (at the next LocateViews)
void Recenter();
// a menu up over the game: the flat screen shown in front of the eyes too (the game's thread sets it each frame)
void WantScreen(bool want);
bool WantsScreen();
// where the flat screen is (in the game's centred space: metres), turned (a quaternion), and its size
bool ScreenPose(float pos[3], float rot[4], float size[2]);
// the controllers (the game's thread, after LocateViews: at the same time), in the headset's local space
struct Controllers
{
    bool active[2];          // 0 left, 1 right
    View grip[2];            // (pos, rot)
    float vel[2][3];         // m/s
    float trigger[2], squeeze[2];
    float stick[2][2];       // x right, y up
    bool stickClick[2], a[2], b[2]; // a: A / X, b: B / Y
    bool bumper[2];          // the Steam Frame controllers' bumpers (R1 / L1)
    bool thumbTouch[2];      // the thumb resting on the stick or a face button
    bool menu;
    // each finger's curl as the runtime tracks it (XR_EXT_hand_tracking: a hand seen, or estimated from the
    // controller's own finger sensing), 0 straight .. 1 closed: index, middle, ring, little, thumb
    bool fingersValid[2];
    float finger[2][5];
};
bool ReadControllers(Controllers &out);
// a buzz in a hand's controller
void Haptic(int hand, float amplitude, float seconds);
// the game's thread: the eyes a frame was drawn from (what goes with its images to the runtime)
void PushRenderedViews(const View eyes[2]);

// the render thread, each frame: wait for the runtime's slot, begin; render: whether the runtime wants this frame's
// images
bool FrameBegin(bool &render);      // (only while the headset shows the game)
bool FrameBeginAny(bool &render);   // (any time: the keep-alive frames)
// the next image of an eye's swap chain (acquired, waited on); its size and format
struct EyeImage
{
    VkImage image;
    VkFormat format;
    uint32_t w, h;
};
bool AcquireEye(int eye, EyeImage &out);
// the flat screen's next image (loading screens, menus: frames without eyes)
bool AcquireScreen(EyeImage &out);
// the views the images were drawn from (the oldest pushed): false none
bool TakeRenderedViews(View eyes[2]);
// the eyes' images back to the runtime (their commands submitted and done), and the frame ended (with them, or none)
void FrameEnd(bool withImages, const View eyes[2]);
} // namespace bo1xr
