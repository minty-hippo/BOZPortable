// BOZportable: the waw mod's files (mods/waw: zone/waw_weapons.ff, images/*.iwi, sound/*), built from the player's own
// World at War install with the native converter. Used by the game (waw_engine.cpp) and tools/waw/wawbuild.cpp.
#pragma once
#include "waw_convert.h"
#include <functional>
#include <string>
#include <vector>

namespace waw
{
// bumped whenever the converter's output changes: a mod folder converted by an older one is converted again
constexpr int kBuildVersion = 2;

struct BuildInput
{
    std::string wawDir;   // World at War's install (zone/english/*.ff, main/iw_*.iwd)
    std::string outDir;   // the mod folder (zone, images and sound go in it)
    // the game's material of a techset (its state and layout); whether the game has an asset of its own (then the zone
    // names it); see Converter
    std::function<bool(const std::string &techset, const std::string &name, MaterialTemplate &out)> materialTemplate;
    std::function<bool(int t5type, const std::string &name)> gameHas;
    std::vector<std::string> weapons;            // port names (waw_<weapon>[_upgraded]); empty: all of kPortWeapons
    std::function<void(const std::string &)> log;   // progress and notes (optional)
    bool keepAll = false;                        // keep every asset World at War's zones hold (diagnostics; ~2.5x memory)
};

// the port's weapons (the mod's scripts give these)
const std::vector<std::string> &PortWeapons();
// World at War's install: has the zones the converter reads
bool IsWawInstall(const std::string &dir);

// the converted weapons' fingerprint: 16 hex digits of the zone's FNV-1a hash, "" when there is none. The converter is
// deterministic (the same World at War and Black Ops files make the same zone), so a lobby's players match by this
std::string ZoneHash(const std::string &modDir);
// the converter version that made the mod folder's weapons (kBuildVersion then; 0: not converted)
int ConvertedVersion(const std::string &modDir);

// builds the mod's files; false: why in error (nothing is left half written: the zone is written last)
bool Build(const BuildInput &in, std::string &error);
} // namespace waw
