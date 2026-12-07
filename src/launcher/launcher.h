// BOZportable launcher.
//
// Running the game with no map / connect on its command line opens this launcher instead of the retail front end.
// It is a light SDL3 + Dear ImGui window (no 3D menus, none of the original UI): profiles, settings, play (solo /
// local splitscreen / bots), and later the lobby and the updater. Starting a match runs the same executable again as
// a child process ("bo1_launcherchild 1") with the chosen settings; when that game ends the launcher comes back.
#pragma once

#include <string>
#include <vector>

// Called from WinMain / main before the engine starts. Returns true when the launcher handled this run (the process
// should exit with *exitCode); false to start the engine normally (a map, connect, headless or child run).
bool BO1_LauncherShouldRun(const char *commandLine);
int BO1_LauncherMain(const char *exePath, const char *gameDir);

namespace bo1l
{
// ---- settings / profiles (launcher_store.cpp) -----------------------------------------------------------------
enum class Scope
{
    Global,  // launcher.ini: graphics, display, audio
    Profile, // profiles/<name>.ini: controls, field of view
};
enum class Kind
{
    Toggle,
    Slider,
    Combo,
};
struct Setting
{
    const char *key;   // dvar name, or a pseudo key starting with '_' handled in code
    const char *label;
    const char *tab;   // Graphics / Display / Audio / Controls / Game / Launcher
    Scope scope;
    Kind kind;
    float minV, maxV, step;
    const char *fmt;                 // slider display format
    std::vector<std::string> values; // combo values written to the dvar
    std::vector<std::string> labels; // combo labels
    const char *def;                 // default value
    const char *after;               // extra cfg text written after the value ($v = value), or nullptr
    const char *help;                // one-line explanation, or nullptr
};

const std::vector<Setting> &Settings();
const Setting *FindSetting(const char *key);

struct Profile
{
    std::string name;
    std::vector<std::pair<std::string, std::string>> values; // key -> value (profile-scope settings)
    std::vector<std::string> binds;                          // "bind KEY "cmd"" lines read back from the game
};

struct Store
{
    std::string gameDir;
    std::string launcherDir; // <game>/launcher
    std::vector<std::pair<std::string, std::string>> global;
    std::vector<Profile> profiles;
    int activeProfile = 0;

    void Load(const std::string &gameDir);
    void Save() const;
    std::string Get(const char *key) const;           // active profile or global, by the setting's scope
    void Set(const char *key, const std::string &v);  // same
    std::string GetGlobal(const char *key, const char *def = "") const;
    void SetGlobal(const char *key, const std::string &v);
    Profile &Active();
    int AddProfile(const std::string &name);
    void RemoveProfile(int idx);
    bool RenameProfile(int idx, const std::string &name);

    // writes <game>/main/bo1_launch.cfg (seta lines for every setting, the profile's binds and name)
    bool WriteLaunchCfg(std::string *error) const;
    // after a match: pull the settings the player changed in game (players/config.cfg) back into the store
    void ReadBackGameConfig();
};

std::string SanitizeName(const std::string &name);
} // namespace bo1l
