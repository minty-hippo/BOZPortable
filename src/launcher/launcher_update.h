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
    std::vector<std::string> lines; // command output
};

void Init(const std::string &gameDir, const std::string &exePath, const std::string &repoUrl, void (*log)(const char *));
void Shutdown();
void Check();
void DownloadSource();
void UpdateAndBuild();
bool Busy();
Status Get();
void Restart(); // starts the (new) launcher; the caller then exits
} // namespace bo1l::update
