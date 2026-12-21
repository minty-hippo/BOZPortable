#pragma once
#include <string>

namespace bo1l
{
// The launcher's background music: Five's elevator muzak ("mus_elevator_muzak"), read from the player's own
// zone/.../zombie_pentagon.ff the first time (a background thread inflates the zone and decodes the sound) and kept as
// <game>/launcher/launcher_music.wav. Loops while the launcher is shown.
// Call every frame: enabled/volume come from the settings; it stops (queue dropped) while the game runs.
void Music_Update(const std::string &gameDir, const std::string &launcherDir, bool enabled, float volume,
                  bool gameRunning);
void Music_Shutdown();
} // namespace bo1l
