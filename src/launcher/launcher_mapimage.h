// BOZportable launcher: the maps' loading-screen pictures, read from the game's own .iwd archives (launcher_mapimage.cpp).
#pragma once

#include <string>

struct SDL_Renderer;
struct SDL_Texture;

namespace bo1l::mapimage
{
// starts reading the pictures of the given maps (zone names, e.g. "zombie_theater") in the background
void Start(const std::string &gameDir);
// the picture of a map, or null while it loads (or when the game files don't have it). Call on the render thread.
SDL_Texture *Get(SDL_Renderer *renderer, const std::string &mapFf);
void Shutdown();
} // namespace bo1l::mapimage
