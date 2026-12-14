// BOZportable: importing the retail Black Ops files (bo1_firstrun.cpp), for the launcher's Game Files screen.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bo1import
{
struct Status
{
    bool running = false, finished = false, ok = false;
    bool trimming = false; // StartTrim, not an import
    std::string source, current, error;
    int files = 0, totalFiles = 0, linked = 0;
    uint64_t doneBytes = 0, totalBytes = 0;
};

bool HasCoreFiles(const std::string &dir);       // the game folder (or a retail folder) has what the game needs
bool IsRetailFolder(const std::string &dir);
std::vector<std::string> FindInstalls();          // Steam installs of Call of Duty: Black Ops on this machine
void Start(const std::string &source, const std::string &dest); // import in the background
// rewrites the game folder's .iwd archives with only what the Zombies maps use (in the background)
void StartTrim(const std::string &dest);
uint64_t ArchiveBytes(const std::string &dir); // the size of the folder's .iwd archives
Status Get();
bool Busy();
void Shutdown();
} // namespace bo1import
