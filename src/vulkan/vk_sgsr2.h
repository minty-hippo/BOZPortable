#pragma once
// Snapdragon Game Super Resolution 2 (temporal) on the game's own Vulkan renderer: what the engine hands over each
// frame (rb_backend.cpp RB_UpscaleScene -> vk_d3d9.cpp BO1Vk_UpscaleSgsr2 -> vk_draw.cpp)
struct BO1VkSgsr2Params
{
    float toPrev[16];   // this frame's jittered clip space -> last frame's (unjittered), row-major (D3D row vectors)
    float jitterPx[2];  // this frame's sub-pixel offset, render pixels (texture space: y down)
    float jitterNdc[2]; // the same in the projection (NDC, y up)
    float fovH;         // tan(horizontal fov / 2)
    float minLerp;      // 0.3 once the camera has been still a few frames, else 0
    int reset;          // no usable history (a cut, a teleport, a new size)
};
