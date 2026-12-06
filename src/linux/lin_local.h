#pragma once

#include <SDL3/SDL.h>
#include <cstdint>

extern SDL_Window* g_sdlWindow;
extern bool        g_windowFocused;
extern bool        g_quitRequested;

// Lifecycle & DXVK-Native window bridge
bool  Lin_CreateWindow(const char* title, int width, int height, bool fullscreen);
void  Lin_DestroyWindow();
void* Lin_GetDXVKWindowHandle(); // Cast to HWND for D3DPRESENT_PARAMETERS::hDeviceWindow
void  Lin_GetDrawableSize(int* outWidth, int* outHeight);
void  Lin_GetDesktopResolution(int* outWidth, int* outHeight, float* outRefreshHz);

// Input & event pump
void  Lin_InitInput();
void  Lin_ShutdownInput();
void  Lin_PumpEvents();
void  Lin_SetMouseGrab(bool grabbed);
void  Lin_GetMouseDelta(int* outDx, int* outDy);

// Timing
#ifdef _WIN32
unsigned int __cdecl Sys_Milliseconds();
#else
int   Sys_Milliseconds();
#endif