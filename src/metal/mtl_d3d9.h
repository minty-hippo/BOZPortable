// BOZportable: native Metal renderer for macOS (Direct3D 9 implemented on Metal).
//
// The engine draws through Direct3D 9. On macOS that normally goes DXVK (D3D9 -> Vulkan) -> MoltenVK (Vulkan ->
// Metal). This backend implements the Direct3D 9 interfaces the engine uses directly on Metal instead: one layer, no
// SPIR-V, Metal Shading Language generated from the game's SM2/SM3 shaders, and pipelines cached by state.
//
// Select it with BO1_RENDERER=metal (environment, bo1_env.txt, or the launcher's Renderer setting). Anything else
// keeps the DXVK path.
#pragma once

struct IDirect3D9;

extern "C" bool BO1Metal_Wanted();       // BO1_RENDERER=metal
extern "C" IDirect3D9 *BO1Metal_Create9(); // the Metal Direct3D 9 object (nullptr if no Metal device)

typedef void (*BO1MetalWarmProgressFn)(int done, int total);
extern "C" void BO1Metal_BeginWarmCollect();
extern "C" void BO1Metal_EndWarmCollect(BO1MetalWarmProgressFn progressFn);
extern "C" void BO1Metal_FlushPipelineCache();

struct IDirect3DSurface9;
// MetalFX spatial upscale of a (scene) surface into all of another (the back buffer); false: do a plain stretch
extern "C" bool BO1Metal_UpscaleFX(IDirect3DSurface9 *src, IDirect3DSurface9 *dst, float sharpness);
// r_asyncShaders: shaders and pipelines the frame lacks are compiled in the background (their draws wait a moment)
extern "C" void BO1Metal_SetAsyncCompile(int enable);
// background compiles started / finished so far (counts only grow)
extern "C" int BO1Metal_GetCompileStatus(unsigned int *done, unsigned int *total);
