// BOZportable: the waw mod's files from the player's World at War install (see waw_build.h).
#include "waw_build.h"
#include "waw_image.h"
#include "waw_sound.h"
#include "waw_weapon.h"
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>

namespace waw
{
namespace fs = std::filesystem;

const std::vector<std::string> &PortWeapons()
{
    static const std::vector<std::string> w = {
        "waw_ptrs41", "waw_ptrs41_upgraded", "waw_panzerschrek", "waw_panzerschrek_upgraded", "waw_m2_flamethrower",
        "waw_m2_flamethrower_upgraded", "waw_m1garand_gl", "waw_m1garand_gl_upgraded", "waw_m7_launcher",
        "waw_m7_launcher_upgraded", "waw_30cal", "waw_30cal_upgraded", "waw_mg42", "waw_mg42_upgraded", "waw_ppsh",
        "waw_ppsh_upgraded", "waw_colt", "waw_colt_upgraded", "waw_sw_357", "waw_sw_357_upgraded", "waw_mp40",
        "waw_mp40_upgraded", "waw_bar", "waw_bar_upgraded", "waw_m1garand", "waw_m1garand_upgraded", "waw_type100_smg",
        "waw_type100_smg_upgraded", "waw_fg42", "waw_fg42_upgraded", "waw_gewehr43", "waw_gewehr43_upgraded", "waw_stg44",
        "waw_stg44_upgraded", "waw_thompson", "waw_thompson_upgraded", "waw_shotgun", "waw_shotgun_upgraded",
        "waw_doublebarrel", "waw_doublebarrel_upgraded", "waw_kar98k", "waw_kar98k_upgraded", "waw_m1carbine",
        "waw_m1carbine_upgraded", "waw_springfield"};
    return w;
}

// World at War's zones the weapons come from: the patches first (they override), the zombie maps, common, the English
// strings
static const char *const kZones[] = {"nazi_zombie_factory_patch", "nazi_zombie_sumpf_patch", "nazi_zombie_asylum_patch",
                                     "patch", "nazi_zombie_factory", "nazi_zombie_asylum", "nazi_zombie_sumpf",
                                     "nazi_zombie_prototype", "common", "localized_nazi_zombie_factory",
                                     "localized_nazi_zombie_sumpf", "localized_nazi_zombie_asylum"};

bool IsWawInstall(const std::string &dir)
{
    std::error_code ec;
    return fs::is_regular_file(fs::path(dir) / "zone" / "english" / "nazi_zombie_factory.ff", ec) &&
           fs::is_regular_file(fs::path(dir) / "zone" / "english" / "common.ff", ec) && fs::is_directory(fs::path(dir) / "main", ec);
}

std::string ZoneHash(const std::string &modDir)
{
    std::ifstream f(fs::path(modDir) / "zone" / "waw_weapons.ff", std::ios::binary);
    if (!f)
        return "";
    uint64_t h = 0xcbf29ce484222325ull;
    std::vector<char> buf(1 << 16);
    bool any = false;
    while (f)
    {
        f.read(buf.data(), (std::streamsize)buf.size());
        const std::streamsize n = f.gcount();
        for (std::streamsize i = 0; i < n; ++i)
            h = (h ^ (uint8_t)buf[(size_t)i]) * 0x100000001b3ull;
        any |= n > 0;
    }
    if (!any)
        return "";
    char hex[17];
    snprintf(hex, sizeof(hex), "%016llx", (unsigned long long)h);
    return hex;
}

int ConvertedVersion(const std::string &modDir)
{
    std::error_code ec;
    if (!fs::is_regular_file(fs::path(modDir) / "zone" / "waw_weapons.ff", ec))
        return 0;
    std::ifstream f(fs::path(modDir) / "zone" / "waw_weapons.version");
    std::string word;
    int version = 0;
    f >> word >> version;
    return version;
}

// Black Ops' player animation types (its playeranimtypes list)
static int PlayerAnimType(const std::string &n)
{
    static const char *names[] = {"none", "default", "other", "sniper", "m203", "hold", "briefcase", "reviver", "radio",
                                  "dualwield", "remotecontrol", "crossbow", "minigun", "beltfed", "g11", "rearclip",
                                  "rearclipsniper", "ballisticknife", "nopump", "hatchet", "grimreaper", "zipline"};
    for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); ++i)
        if (n == names[i])
            return i;
    return 1;
}

static bool WriteFile(const fs::path &p, const void *data, size_t size)
{
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write((const char *)data, (std::streamsize)size);
    return (bool)f;
}

bool Build(const BuildInput &in, std::string &error)
{
    auto log = [&](const std::string &s) {
        if (in.log)
            in.log(s);
    };
    if (!IsWawInstall(in.wawDir))
    {
        error = "no World at War install at " + in.wawDir;
        return false;
    }
    std::vector<std::unique_ptr<t4::Zone>> zones;
    Converter conv;
    for (const char *z : kZones)
    {
        auto zz = std::make_unique<t4::Zone>();
        if (!in.keepAll)
        {
            // the maps' worlds, menus and fonts: walked past, not kept (most of a map zone; no weapon names them)
            zz->skipTypes = {11, 12, 13, 14, 15, 16, 17, 20, 21, 22};
            zz->compact = true;
        }
        const std::string p = in.wawDir + "/zone/english/" + z + ".ff";
        if (!zz->Load(p))
        {
            log(std::string("skipping ") + z + ": " + zz->error);
            continue;
        }
        conv.AddSource(zz.get());
        zones.push_back(std::move(zz));
    }
    if (zones.empty())
    {
        error = "none of World at War's zombie zones could be read";
        return false;
    }
    conv.materialTemplate = in.materialTemplate;
    conv.gameHas = in.gameHas;
    conv.playerAnimType = PlayerAnimType;
    int weapons = 0;
    for (std::string w : in.weapons.empty() ? PortWeapons() : in.weapons)
    {
        if (w.compare(0, 4, "waw_") == 0)   // a port name: the World at War weapon it comes from
            w = conv.T4WeaponFor(w);
        const int i = w.empty() ? -1 : conv.Weapon(w);
        if (i < 0)
        {
            log("weapon " + w + ": not converted");
            continue;
        }
        ++weapons;
        // its name on screen, and (the base weapon's) wall-buy hint the mod's scripts show: WAWPORT_HINT_<NAME>
        t5::WNode *var = conv.assets[i].ref.node;
        const t5::WRef *dn = var->kid((uint32_t)t5::FieldIndex(var->type, "szDisplayName") << 16);
        const std::string display = dn ? dn->str : "";
        if (!display.empty() && !(conv.gameHas && conv.gameHas(T5_LOCALIZE, display)) && conv.Localize(display) < 0)
            log("weapon " + w + ": no string " + display);
        if (w.size() < 9 || w.compare(w.size() - 9, 9, "_upgraded"))
        {
            std::string up;
            for (char c : PortName(w).substr(4))
                up += (char)toupper((unsigned char)c);
            std::string shown = display;
            const int li = conv.Localize(display);
            if (li >= 0)
                for (auto &k : conv.assets[li].ref.node->kids)
                    if (k.first == (uint32_t)t5::FieldIndex(conv.assets[li].ref.node->type, "value") << 16)
                        shown = k.second.str;
            if (shown.size() >= 2 && shown[0] == '"')
                shown = shown.substr(1, shown.size() - 2);
            conv.Localize("WAWPORT_HINT_" + up, "Hold ^3[{+activate}]^7 to buy " + shown + " [Cost: &&1]");
        }
    }
    if (!weapons)
    {
        error = "no weapon could be converted";
        return false;
    }
    // the zone (in memory: written last)
    t5::Zone writer;
    std::vector<uint8_t> zone;
    if (!writer.Write(conv.strings, conv.assets, zone))
    {
        error = "writing the zone: " + writer.error;
        return false;
    }
    const std::vector<uint8_t> ff = t5::Zone::FastFile(zone, 0x1D9);
    zone.clear();
    zone.shrink_to_fit();
    const fs::path out(in.outDir);
    // the images it streams
    IwdSet iwd;
    iwd.AddFolder(in.wawDir + "/main");
    int images = 0;
    for (const ImageFile &im : conv.images)
    {
        std::vector<uint8_t> t4i, t5i;
        if (!iwd.Read("images/" + im.name + ".iwi", t4i) || !IwiT4ToT5(t4i, t5i))
        {
            log("image " + im.name + ": not converted");
            continue;
        }
        if (!WriteFile(out / "images" / (im.name + ".iwi"), t5i.data(), t5i.size()))
        {
            error = "can't write " + (out / "images" / (im.name + ".iwi")).string();
            return false;
        }
        ++images;
    }
    // the sounds they name
    Sounds snd;
    for (const auto &z : zones)
        snd.AddSource(z.get());
    for (const std::string &n : conv.soundNames)
        snd.Want(n);
    for (const Sounds::File &f : snd.files)
        if (!WriteFile(out / "sound" / f.path, f.data, f.size))
        {
            error = "can't write " + (out / "sound" / f.path).string();
            return false;
        }
    const std::string aliases = snd.AliasesText();
    if (!WriteFile(out / "sound" / "waw_weapons.aliases", aliases.data(), aliases.size()))
    {
        error = "can't write the sound aliases";
        return false;
    }
    // the zone last, through a temporary name (a stopped conversion leaves no zone the game would load)
    const fs::path zp = out / "zone" / "waw_weapons.ff", tmp = out / "zone" / "waw_weapons.ff.tmp";
    if (!WriteFile(tmp, ff.data(), ff.size()))
    {
        error = "can't write " + tmp.string();
        return false;
    }
    std::error_code ec;
    fs::rename(tmp, zp, ec);
    if (ec)
    {
        fs::remove(zp, ec);
        fs::rename(tmp, zp, ec);
        if (ec)
        {
            error = "can't write " + zp.string();
            return false;
        }
    }
    const std::string stamp = "version " + std::to_string(kBuildVersion) + "\n";
    WriteFile(out / "zone" / "waw_weapons.version", stamp.data(), stamp.size());
    log("weapons " + std::to_string(weapons) + ", " + std::to_string(conv.assets.size()) + " assets, " +
        std::to_string(ff.size()) + " bytes; " + std::to_string(images) + " images; " + std::to_string(snd.Count()) +
        " sound aliases, " + std::to_string(snd.files.size()) + " sound files");
    for (const std::string &n : conv.notes)
        log("note: " + n);
    for (const std::string &n : snd.notes)
        log("note: " + n);
    return true;
}
} // namespace waw
