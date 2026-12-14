// BOZportable: the upscaler on DXVK's own Vulkan device (r_dxvk_upscale.cpp).
#pragma once

struct IDirect3DDevice9;
struct IDirect3DSurface9;

// upscales the scene (top-left sceneW x sceneH of the back buffer) over the whole back buffer on DXVK's Vulkan device;
// false: not running on DXVK (or set-up failed): the caller does a plain stretch
// sceneRect: the part of scene to use (null: all of it). wantXess: XeSS if it runs on DXVK's device, else FSR
bool R_DxvkUpscaleScene(IDirect3DDevice9 *dev, IDirect3DSurface9 *scene, const struct tagRECT *sceneRect,
                        IDirect3DSurface9 *backBuffer, unsigned int sceneW, unsigned int sceneH, unsigned int displayW,
                        unsigned int displayH, bool wantXess);
// the Direct3D textures it uses (a device reset): made again on the next frame
void R_DxvkUpscaleRelease();
// everything (the device goes away)
void R_DxvkUpscaleShutdown();
