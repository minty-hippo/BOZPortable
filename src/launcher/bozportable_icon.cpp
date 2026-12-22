// BOZportable's icon on a window (the launcher's, and the game's on macOS / Linux): its title bar, taskbar and Dock
// icon. The Windows exe carries it too, as resource 1 (res/bozportable.rc), which the game's own window class loads.
#include <SDL3/SDL.h>

#include "bozportable_icon.h"

void BO1_SetBozWindowIcon(SDL_Window *window)
{
    if (!window)
        return;
    SDL_Surface *s = SDL_CreateSurfaceFrom(kBozIconSize, kBozIconSize, SDL_PIXELFORMAT_RGBA32, (void *)kBozIconRgba,
                                           kBozIconSize * 4);
    if (!s)
        return;
    SDL_SetWindowIcon(window, s);
    SDL_DestroySurface(s);
}
