// BOZportable: the waw mod (mods/waw: World at War's zombie weapons) in the game. The mod's weapons are converted from
// the player's own World at War install (src/waw/waw_build.cpp) the first time a level loads with the mod on, after
// Black Ops' common zone and before the level's mod zones: the converted materials take their state from the game's own
// materials on the same techsets, and the zone names what the game already has instead of converting World at War's.
// A later converter (waw::kBuildVersion) converts again. World at War's install: waw_path, else Steam's libraries.
#include "waw_build.h"
#include "waw_engine.h"

#include <database/database.h>
#include <portable/bo1_installs.h>
#include <database/db_assetnames.h>
#include <database/db_registry.h>
#include <gfx_d3d/r_material.h>
#include <qcommon/common.h>
#include <universal/com_files.h>
#include <universal/com_memory.h>
#include <universal/dvar.h>

#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;


namespace
{
std::string Lower(std::string s)
{
    for (char &c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}

const dvar_s *WawPathDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterString("waw_path", "", 1u,
                                 "World at War's install folder, for the waw mod's converter (empty: found in Steam's libraries)");
    return d;
}

std::string BasePath()
{
    const dvar_s *d = Dvar_FindVar("fs_b");
    return d && d->current.string ? std::string((const char *)d->current.string) : std::string(".");
}

// whether fs_mods (or fs_game) has the waw mod
bool ModOn()
{
    std::string mods = fs_modsVar && fs_modsVar->current.string ? Lower((const char *)fs_modsVar->current.string) : "";
    const dvar_s *game = Dvar_FindVar("fs_game");
    if (game && game->current.string)
        mods += " " + Lower((const char *)game->current.string);
    for (char &c : mods)
        if (c == ',' || c == ';' || c == '\\' || c == '/')
            c = ' ';
    mods = " " + mods + " ";
    return mods.find(" waw ") != std::string::npos;
}

fs::path ModDir() { return fs::path(BasePath()) / "mods" / "waw"; }

bool Converted(int &version)
{
    std::error_code ec;
    version = 0;
    if (!fs::is_regular_file(ModDir() / "zone" / "waw_weapons.ff", ec))
        return false;
    std::ifstream f(ModDir() / "zone" / "waw_weapons.version");
    std::string word;
    f >> word >> version;
    return true;
}

std::string FindWaw()
{
    const char *set = (const char *)WawPathDvar()->current.string;
    if (set && *set)
        return waw::IsWawInstall(set) ? std::string(set) : std::string();
    const std::vector<fs::path> found = BO1_FindInstalls(
        {"Call of Duty World at War", "Call of Duty - World at War", "Call of Duty: World at War", "CoDWaW"},
        [](const fs::path &p) { return waw::IsWawInstall(p.string()); });
    return found.empty() ? std::string() : found[0].string();
}

// ---- what the converter takes from the game: its loaded assets
struct GameAssets
{
    std::unordered_set<std::string> names;       // "<type>:<lower-case name>"
    std::vector<Material *> materials;
};

void AddName(XAssetHeader header, void *data)
{
    auto *ctx = (std::pair<GameAssets *, int> *)data;
    const char *n = DB_GetXAssetHeaderName(ctx->second, &header);
    if (n && *n)
        ctx->first->names.insert(std::to_string(ctx->second) + ":" + Lower(n[0] == ',' ? n + 1 : n));
    if (ctx->second == ASSET_TYPE_MATERIAL && header.material)
        ctx->first->materials.push_back(header.material);
}

const char *TechsetName(const Material *m)
{
    const MaterialTechniqueSet *t = m->techniqueSet;
    return t && t->name ? (const char *)t->name : "";
}

// a template from a loaded material (the game keeps Black Ops' 32-bit layouts: the zone's bytes)
bool Template(const GameAssets &game, const std::string &techset, const std::string &want, waw::MaterialTemplate &out)
{
    const Material *pick = nullptr;
    for (const Material *m : game.materials)
    {
        if (techset != TechsetName(m))
            continue;
        const char *n = m->info.name ? (const char *)m->info.name : "";
        if (!pick || want == n)
            pick = m;
        if (want == n)
            break;
    }
    if (!pick)
        return false;
    out.material.assign((const uint8_t *)pick, (const uint8_t *)pick + sizeof(Material));
    out.textures.clear();
    for (int i = 0; i < pick->textureCount && pick->textureTable; ++i)
    {
        const MaterialTextureDef &t = pick->textureTable[i];
        waw::MaterialTemplate::Texture tx;
        tx.def.assign((const uint8_t *)&t, (const uint8_t *)&t + sizeof(MaterialTextureDef));
        const GfxImage *im = t.semantic != 11 ? (const GfxImage *)t.u.image : nullptr;   // 11: water (no image)
        tx.image = im && im->name ? (const char *)im->name : "";
        out.textures.push_back(tx);
    }
    out.constants.clear();
    if (pick->constantTable)
        out.constants.assign((const uint8_t *)(const MaterialConstantDef *)pick->constantTable,
                             (const uint8_t *)((const MaterialConstantDef *)pick->constantTable + pick->constantCount));
    out.stateBits.clear();
    if (pick->stateBitsTable)
        out.stateBits.assign((const uint8_t *)(const GfxStateBits *)pick->stateBitsTable,
                             (const uint8_t *)((const GfxStateBits *)pick->stateBitsTable + pick->stateBitsCount));
    return true;
}

bool Convert(const std::string &wawDir)
{
    // Black Ops' common zone (the weapons' materials and what the zone names) has to be in
    DB_SyncXAssets();
    GameAssets game;
    for (int t : {ASSET_TYPE_XANIMPARTS, ASSET_TYPE_XMODEL, ASSET_TYPE_MATERIAL, ASSET_TYPE_IMAGE, ASSET_TYPE_LOCALIZE_ENTRY,
                  ASSET_TYPE_WEAPON, ASSET_TYPE_FX, ASSET_TYPE_PHYSPRESET})
    {
        std::pair<GameAssets *, int> ctx(&game, t);
        DB_EnumXAssets((XAssetType)t, AddName, &ctx, false);
    }
    Com_Printf(16, "waw: converting World at War's weapons from %s (%zu materials to take techsets from)...\n", wawDir.c_str(),
               game.materials.size());
    const auto t0 = std::chrono::steady_clock::now();
    waw::BuildInput in;
    in.wawDir = wawDir;
    in.outDir = ModDir().string();
    in.materialTemplate = [&game](const std::string &t, const std::string &n, waw::MaterialTemplate &o) {
        return Template(game, t, n, o);
    };
    in.gameHas = [&game](int type, const std::string &n) { return game.names.count(std::to_string(type) + ":" + Lower(n)) > 0; };
    std::ofstream log(ModDir() / "convert.log", std::ios::trunc);
    in.log = [&log](const std::string &s) {
        log << s << "\n";
        if (s.compare(0, 5, "note:") != 0)
            Com_Printf(16, "waw: %s\n", s.c_str());
    };
    std::string error;
    const bool ok = waw::Build(in, error);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (!ok)
    {
        log << "error: " << error << "\n";
        Com_PrintWarning(16, "waw: World at War's weapons were not converted: %s\n", error.c_str());
        return false;
    }
    Com_Printf(16, "waw: converted in %.1f s (notes in mods/waw/convert.log)\n", secs);
    return true;
}
} // namespace

static bool LevelZone();

// tells the mod's script (maps/waw/_waw.gsc) whether the weapons' zone loads with this level
static bool Loaded(bool on)
{
    if (!Dvar_FindVar("waw_loaded"))
        _Dvar_RegisterString("waw_loaded", "0", 0, "whether the waw mod's weapons zone loads with this level (set by the game)");
    Dvar_SetStringByName("waw_loaded", (char *)(on ? "1" : "0"));
    return on;
}

// a network game (a lobby's guests, LAN or online): every player needs the very same converted weapons, so the mod
// is on there only when the launcher's lobby has checked that (waw_net 1, with the host's fingerprint in waw_expect)
static bool NetworkGame()
{
    const dvar_s *link = Dvar_FindVar("systemlink");
    return (onlinegame && onlinegame->current.enabled) || (link && link->current.enabled);
}

static std::string NetDvar(const char *name, const char *desc)
{
    const dvar_s *d = Dvar_FindVar(name);
    if (!d)
        d = _Dvar_RegisterString(name, "", 0, desc);
    return d && d->current.string ? std::string((const char *)d->current.string) : std::string();
}

static bool LobbyWaw()
{
    return NetDvar("waw_net", "1: this lobby match has World at War's weapons (set by the launcher)") == "1";
}

bool WAW_LevelZone()
{
    const bool on = Loaded(LevelZone());
    if (!ModOn() || !NetworkGame() || !LobbyWaw())
        return on;
    // a lobby match: this player's weapons have to be the host's, or the match would fall apart (the weapons' numbers
    // differ); leave it with a reason instead
    const std::string expect = NetDvar("waw_expect", "the lobby host's World at War weapons fingerprint (set by the launcher)");
    if (!on)
        Com_Error(ERR_DROP, "This match uses World at War's weapons, and yours couldn't be converted (see mods/waw/convert.log).");
    const std::string have = waw::ZoneHash(ModDir().string());
    if (!expect.empty() && have != expect)
    {
        Loaded(false);
        Com_Error(ERR_DROP, "Your World at War weapons don't match the host's (%s, the host's %s).", have.c_str(), expect.c_str());
    }
    return true;
}

static bool LevelZone()
{
    WawPathDvar();
    if (!ModOn())
        return false;
    if (NetworkGame() && !LobbyWaw())
    {
        Com_Printf(16, "waw: World at War's weapons are off in this network game (the lobby's host didn't turn them on)\n");
        return false;
    }
    static bool s_tried;   // one conversion a run: a failed one is not retried on every level
    int version = 0;
    const bool have = Converted(version);
    if ((have && version == waw::kBuildVersion) || s_tried)
        return have;
    s_tried = true;
#ifdef __ANDROID__
    // converting needs ~1.5 GB of memory and World at War's PC install: weapons converted on a PC and copied into the
    // mod folder are used, nothing is converted here
    Com_PrintWarning(16, "waw: World at War's weapons %s; convert them on a PC and copy mods/waw over\n",
                     have ? "were converted by an older version" : "are not converted");
    return have;
#endif
    const std::string wawDir = FindWaw();
    if (wawDir.empty())
    {
        Com_PrintWarning(16, "waw: World at War's install was not found (set waw_path to its folder)%s\n",
                         have ? "; keeping the weapons converted before" : "");
        return have;
    }
    if (!Convert(wawDir))
        return Converted(version);
    return true;
}
