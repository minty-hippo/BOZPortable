// BOZportable: trimming the retail .iwd archives down to what the Zombies maps use (bo1_iwdtrim.cpp).
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace bo1trim
{
// The fastfiles whose references decide what is kept: every Zombies zone except the ones the game never loads in
// Zombies (the SP/MP "common" zones; common_zombie replaces them).
bool ScanThisFastfile(const std::string &stem);

// Reads the archives' directories, then the fastfiles, and keeps an archive entry when a fastfile names it (an image,
// a streamed sound, a localized voice line). Files that are not images or sounds (configs, weapon files) are always kept.
class Trimmer
{
public:
    Trimmer();
    ~Trimmer();
    // false (with err) when an archive's directory can't be read
    bool AddArchive(const std::filesystem::path &iwd, std::string &err);
    // progress gets the compressed bytes read so far of this fastfile
    bool ScanFastfile(const std::filesystem::path &ff, const std::function<void(uint64_t)> &progress, std::string &err);
    // writes `to` with the kept entries of `from` (added with AddArchive). keptEntries == 0: nothing written.
    bool Write(const std::filesystem::path &from, const std::filesystem::path &to, int &keptEntries, uint64_t &keptBytes,
               std::string &err);

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};
} // namespace bo1trim
