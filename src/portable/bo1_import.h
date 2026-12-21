// BOZportable: importing the retail Black Ops files (bo1_firstrun.cpp), for the launcher's Game Files screen.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace bo1import
{
struct Status
{
    bool running = false, finished = false, ok = false;
    bool trimming = false; // StartTrim, not an import
    bool compressing = false; // StartCompress
    uint64_t soundBytesIn = 0, soundBytesOut = 0; // StartCompress: the sounds before / after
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
// re-encodes the game folder's streamed sounds as Opus (bo1_opus.cpp), in place, in the background
void StartCompress(const std::string &dest);
bool NeedsCompress(const std::string &dir); // an archive still has the retail (MS-ADPCM) sounds
bool IsTrimmed(const std::string &dir);     // Trim Game Files has been done (its mark, or a trimmed import's size)
// the export: src's archives written into dst trimmed to what Zombies uses and with Opus sounds. report gets a label
// and the bytes done / total.
bool WriteCompactArchives(const std::string &srcGameDir, const std::string &dstGameDir,
                          const std::function<void(const std::string &, uint64_t, uint64_t)> &report, std::string &err);
Status Get();
bool Busy();
void Shutdown();
} // namespace bo1import
