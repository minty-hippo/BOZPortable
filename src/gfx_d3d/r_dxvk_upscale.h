// BOZportable: the upscaler on DXVK's own Vulkan device (r_dxvk_upscale.cpp).
#pragma once

struct IDirect3DDevice9;
struct IDirect3DSurface9;
struct IDirect3DBaseTexture9;

// what a temporal upscale (XeSS building each frame from earlier ones) needs of this frame
struct R_DxvkTemporalInput
{
    const float *viewMatrix;       // 4x4, row-vector (v * M), as GfxViewParms
    const float *projectionMatrix; // 4x4, with this frame's sub-pixel jitter in [2][0] / [2][1]
    IDirect3DBaseTexture9 *depth;  // the scene's depth (INTZ copy, display-sized; the scene is its top-left)
    bool reset;                    // a camera cut: start the history again
};

// upscales the scene (top-left sceneW x sceneH of the back buffer) over the whole back buffer on DXVK's Vulkan device;
// false: not running on DXVK (or set-up failed): the caller does a plain stretch
// sceneRect: the part of scene to use (null: all of it). wantXess: XeSS if it runs on DXVK's device, else FSR
// temporal: this frame's camera and depth for XeSS's temporal upscale (null: a single-frame upscale)
bool R_DxvkUpscaleScene(IDirect3DDevice9 *dev, IDirect3DSurface9 *scene, const struct tagRECT *sceneRect,
                        IDirect3DSurface9 *backBuffer, unsigned int sceneW, unsigned int sceneH, unsigned int displayW,
                        unsigned int displayH, bool wantXess, const R_DxvkTemporalInput *temporal = nullptr);
// true while the last upscale built its frame from earlier ones (the scene is to be drawn with a jitter)
bool R_DxvkUpscaleIsTemporal();
// the Direct3D textures it uses (a device reset): made again on the next frame
void R_DxvkUpscaleRelease();
// everything (the device goes away)
void R_DxvkUpscaleShutdown();
