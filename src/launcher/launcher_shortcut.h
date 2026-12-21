// BOZportable launcher: a desktop shortcut to the game with an icon made from the game's own pictures
// (launcher_shortcut.cpp). Nothing of the game ships with the launcher: the icon is built from the player's
// imported game files, on their machine.
#pragma once

#include <string>

namespace bo1l::shortcut
{
// the icons it can make, in the order the setting cycles them
int IconCount();
const char *IconLabel(int index);

// builds <launcherDir>/bo1zombies.ico from the chosen picture and puts "Black Ops Zombies Portable" on the desktop,
// starting exePath (the launcher). message says what happened, for the settings screen.
bool CreateDesktopShortcut(const std::string &gameDir, const std::string &launcherDir, const std::string &exePath,
                           int icon, std::string &message);

// the icon file it made, or "" when there is none yet
std::string IconPath(const std::string &launcherDir);

// Windows: give a window (HWND) that icon, when it exists
void ApplyWindowIcon(void *hwnd, const std::string &launcherDir);
} // namespace bo1l::shortcut
