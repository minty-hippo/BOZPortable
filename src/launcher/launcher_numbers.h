// BOZportable launcher: the flickering red numbers from the original game's main menu, as the launcher's background
// (launcher_numbers.cpp).
#pragma once

#include <string>

struct SDL_Renderer;
struct ImDrawList;
struct ImVec2;

namespace bo1l::numbers
{
// reads the digit texture from the game files (in the background); safe to call every frame
void Start(const std::string &gameDir);
// steps the effect to now and draws it over [min, max] of the draw list; false while the texture isn't there
bool Draw(SDL_Renderer *renderer, ImDrawList *dl, const ImVec2 &min, const ImVec2 &max, float scale);
void Shutdown();
// the renderer is going away (Android: the launcher moves to the second screen): its texture is made again later
void DropTextures();
} // namespace bo1l::numbers
