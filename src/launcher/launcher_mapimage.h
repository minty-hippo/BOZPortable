// BOZportable launcher: the maps' loading-screen pictures, read from the game's own .iwd archives (launcher_mapimage.cpp).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct SDL_Renderer;
struct SDL_Texture;

namespace bo1l::mapimage
{
// starts reading the pictures of the given maps (zone names, e.g. "zombie_theater") in the background
void Start(const std::string &gameDir);
// the picture of a map, or null while it loads (or when the game files don't have it). Call on the render thread.
SDL_Texture *Get(SDL_Renderer *renderer, const std::string &mapFf);
void Shutdown();
// the renderer is going away (Android: the launcher moves to the second screen): forget the textures, keep the pictures
void DropTextures();
// one picture from the game's .iwd archives (images/<name>.iwi, DXT1/3/5) as RGBA; false when it is not there
bool ReadGameImage(const std::string &gameDir, const std::string &name, int &w, int &h, std::vector<uint8_t> &rgba);
} // namespace bo1l::mapimage
