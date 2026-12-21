#pragma once
#include <string>

namespace bo1l
{
// The launcher's background music: Five's elevator muzak, written to <game>/launcher/launcher_music.wav by the game
// (lin_audio.cpp BO1_ExportLauncherMusic) from the player's own files. Loops while the launcher is shown.
// Call every frame: enabled/volume come from the settings, paused while the game runs.
void Music_Update(const std::string &launcherDir, bool enabled, float volume, bool gameRunning);
void Music_Shutdown();
} // namespace bo1l
