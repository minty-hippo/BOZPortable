// BOZportable: "Compress Sound" - the game's streamed sounds (MS-ADPCM in the .iwd archives) re-encoded as Opus,
// about a third of the size (bo1_opus.cpp). The game reads both (lin_audio.cpp, SND_ASSET_FORMAT 8).
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace bo1opus
{
struct Stats
{
    int converted = 0, kept = 0;   // sound entries re-encoded / left (already Opus, or not a stream)
    uint64_t bytesIn = 0, bytesOut = 0;
};

// Writes `to` (may be `from`) with `from`'s entries, its MS-ADPCM streamed sounds re-encoded as Opus. progress gets the
// bytes of `from` handled so far.
bool CompressArchive(const std::filesystem::path &from, const std::filesystem::path &to,
                     const std::function<void(uint64_t done, uint64_t total)> &progress, Stats &stats, std::string &err);

// the archive still has MS-ADPCM streamed sounds (reads only its directory and the first sound's header)
bool ArchiveHasAdpcm(const std::filesystem::path &iwd);

// test: compresses `iwd` into `outDir`, then decodes both versions of its first sounds and reports size, time and the
// signal-to-noise ratio of each
std::string SelfTest(const std::filesystem::path &iwd, const std::filesystem::path &outDir);
// SelfTest on the archive of `mainDir` with the most sound data, and on the localized one with the most
std::string SelfTestFolder(const std::filesystem::path &mainDir, const std::filesystem::path &outDir);
} // namespace bo1opus
