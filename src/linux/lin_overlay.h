#pragma once

#ifdef _WIN64
#include <windows.h>
#else
#include <SDL3/SDL.h>
#endif

struct IDirect3DDevice9;

#ifdef _WIN64
void Lin_OverlayInit(HWND hwnd, IDirect3DDevice9* device);
LRESULT Lin_OverlayWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam, bool* outHandled);
#else
void Lin_OverlayInit(SDL_Window* window, IDirect3DDevice9* device);
bool Lin_OverlayProcessEvent(const SDL_Event* ev);
#endif
void Lin_OverlayShutdown();

void Lin_OverlayPreReset();
void Lin_OverlayPostReset();

void Lin_OverlayRender(IDirect3DDevice9* device);

bool Lin_OverlayIsOpen();
void Lin_OverlaySetOpen(bool open);
void Lin_OverlayOpenTab(const char* tabName);
void Lin_OverlayRequestQuitPrompt();
// Thread-safe console command queue; Lin_OverlayFlushCommands() must run on the main thread each frame.
void Lin_QueueCommand(const char* text);
void Lin_OverlayFlushCommands();