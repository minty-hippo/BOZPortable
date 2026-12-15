// BOZportable launcher: update from GitHub (see launcher_update.cpp).
#pragma once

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
void Check();
void DownloadSource();
void UpdateAndBuild();
// installs / uninstalls what the build needs (Git, compiler, CMake, vcpkg / Command Line Tools, Homebrew)
void InstallBuildTools();
void UninstallBuildTools();
// exports a clean, profile/config/log-free portable copy (with game files) to Desktop
void ExportCleanPortable(const std::string &version);
// packages the latest log files into a .zip on Desktop
void PackageLatestLogs();
bool Busy();
Status Get();
void Restart(); // starts the (new) launcher; the caller then exits
} // namespace bo1l::update
