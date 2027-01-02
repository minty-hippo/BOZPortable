// BOZportable launcher: update from GitHub (see launcher_update.cpp).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bo1l::update
{
enum class State
{
    Idle,
    Checking,
    NoSource,
    UpToDate,
    UpdateAvailable,
    Working,
    Done,
    Failed,
};

struct Status
{
    State state = State::Idle;
    std::string message;
    std::string sourceDir;
    bool haveSource = false;
    std::string localCommit, remoteCommit, changes;
    int behind = 0;
    std::string branch; // the channel's branch these numbers are for
    float progress = 0.0f; // 0..1 for active / completed operations
    std::string progressLabel;
    std::vector<std::string> lines; // command output
};

void Init(const std::string &gameDir, const std::string &exePath, const std::string &repoUrl, void (*log)(const char *));
// the branch updates come from: "main" (tested builds) or "experimental" (the newest changes, less tested)
void SetChannel(const std::string &branch);
std::string Channel();
void Shutdown();
// updates come as prebuilt packages (Linux arm64: the Steam Frame), not a source checkout built here
bool Prebuilt();
void Check();
void DownloadSource();
void UpdateAndBuild();
// installs / uninstalls what the build needs (Git, compiler, CMake, vcpkg / Command Line Tools, Homebrew)
void InstallBuildTools();
void UninstallBuildTools();
// exports a clean, profile/config/log-free portable copy (with game files) to Desktop
// destParent: the Desktop when empty; includeWaw: the waw mod's converted World at War weapons go along (mods/waw's
// zone, images and sound; its scripts always do), for the player's own other devices
void ExportCleanPortable(const std::string &version, const std::string &destParent = std::string(), bool includeWaw = true);
// packages the latest log files into a .zip on Desktop
void PackageLatestLogs();
// what the build tools take on disk (the Updates page): scanned in the background, then read with BuildTools()
struct ToolInfo
{
    std::string name;
    std::string path;
    uint64_t bytes = 0;
    bool ours = false;  // set up by this launcher (Uninstall Build Tools removes it)
    bool cache = false; // only a cache (Free Disk Space removes it; the next build makes it again)
};
void ScanBuildTools();
bool ScanningBuildTools();
std::vector<ToolInfo> BuildTools();
// deletes the build caches (vcpkg's downloads / work folders, the game's compiled objects): the next update rebuilds
void CleanBuildCache();
bool Busy();
Status Get();
void Restart(); // starts the (new) launcher; the caller then exits
} // namespace bo1l::update
