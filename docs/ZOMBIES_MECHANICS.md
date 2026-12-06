# BOZportable Zombies Gameplay & Engine Mechanics

## 1. Grenades & Round Transitions
- **Initial Spawn Grenades**: Players receive 2 frag grenades immediately on spawn in `ClientSpawn` (`src/game_mp/g_client_mp.cpp`) rather than waiting for the Round 1 HUD intro animation. Round 1 script setup avoids double-granting, while subsequent round starts increment grenades up to 4 (2 per round).
- **Between-Round Music**: Sound events for round transitions (`mus_*` / `zmb_*` aliases) are broadcast with `SVF_BROADCAST` (`0x8`) in `src/game_mp/g_scr_main_mp.cpp` so all local and remote clients hear round start/end stingers.

## 2. Downed State & Revive Icons
- **Revive Waypoint**: Downed teammates render the scaled `42x42` revive icon (`waypoint_revive`) without redundant plain text (`src/cgame_mp/cg_draw_mp.cpp`).
- **Round Death Cleanup**: When a downed player bleeds out or dies for the round (`pm_type == 5` / dead), the revive icon is cleared immediately.

## 3. Split-Screen, Dynamic Viewports & Drop-In / Drop-Out
- **Dynamic Split-Screen Viewports**: When fewer than the connected local players are alive (e.g., 2 of 4 living), active viewports expand to fill the screen (`2`-screen mode widens horizontal FOV in `src/cgame_mp/cg_camera.cpp`) and automatically restore when dead players respawn on the next round.
- **Controller Drop-In**: Unassigned controllers pressing `Start` display `"Press START again to join on the next round"` (`src/win32/win_sdl_gamepad.cpp`, `src/cgame_mp/cg_draw_mp.cpp`); a second `Start` press queues them to join on the next round.
- **Drop-Out & Pause Menu**: Any active player can pause (`CL_Pause_f` / `Esc` / `Start`), opening `pausedmenu` across active local viewports with player-scoped settings and a **Drop Out** option (`src/ui_mp/ui_main_mp.cpp`, `src/client_mp/cl_main_mp.cpp`).
- **Reliable Resume**: Whoever paused (`cl_pausedByPlayer`) can press `B` / `Circle` / `Esc` on the top-level `pausedmenu` to close all players' pause menus and unpause the match (`src/ui/ui_main.cpp`, `src/ui_mp/ui_main_mp.cpp`).

## 4. Experimental Vulkan Backend, Resolution Scale & Upscaling
- **Dvars** (`src/gfx_d3d/r_dvars.cpp`):
  - `r_backend`: `d3d9` | `vulkan`
  - `r_vk_renderScale`: `0.50` – `1.00` (resolution scale slider in `bo1z_launcher.py`, works with or without FSR/XeSS; GPU-downsamples via `D3DTEXF_LINEAR` `StretchRect` before Vulkan upload, reducing readback bandwidth by `scale^2`)
  - `r_vk_upscale`: `off` | `xess_aa` | `xess_quality` | `xess_balanced` | `xess_performance` | `fsr_easu` | `fsr_aa`
  - `r_vk_sharpness`: `0.0` – `1.0` (RCAS sharpening strength)
- **Pipeline** (`src/gfx_d3d/r_vulkan.cpp`):
  - Queries required Intel XeSS Vulkan instance/device extensions and features (`xessVKGetRequiredInstanceExtensions`, `xessVKGetRequiredDeviceExtensions`, `xessVKGetRequiredDeviceFeatures`).
  - Supports Intel XeSS (`xessVKExecute`) and AMD FidelityFX-style EASU+RCAS Vulkan compute (`InitFsrCompute`), or linear `vkCmdBlitImage` when `r_vk_upscale` is `off`.
