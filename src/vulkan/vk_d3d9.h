// BOZportable native Vulkan renderer (Windows): Direct3D 9 implemented on Vulkan 1.3 in the game itself, no DXVK.
// r_backend "native" selects it (the launcher's Renderer: Vulkan (Native)); it falls back to DXVK / Direct3D 9 when the
// GPU lacks Vulkan 1.3 or push descriptors.
#pragma once

struct IDirect3D9;

IDirect3D9 *BO1Vk_Create9(); // null: no suitable Vulkan device
bool BO1Vk_Active();         // the native renderer is the one running
// leaving exclusive full screen: the desktop's display mode back now, before the window is placed for borderless /
// windowed (its monitor's size and the other monitors' positions are the desktop's again)
void BO1Vk_LeaveExclusive();
// the BO1Dxvk_* functions the engine asks the DXVK build for (r_asyncShaders, the compile progress), answered by the
// native renderer; null for others
void *BO1Vk_Proc(const char *name);
