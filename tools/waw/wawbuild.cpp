// Builds the port's World at War weapons zone with the native converter (src/waw):
//   wawbuild <out folder> <World at War folder> <template zone.ff> <game asset names.txt> <weapon>...
// writes <out>/zone/waw_weapons.ff, <out>/images/*.iwi and <out>/sound (waw_weapons.aliases and its WAVs). Weapons are World at War's names (zombie_ppsh,
// ptrs41_zombie...). The template zone gives the Black Ops techsets' state (until the game provides them itself).
#include "../../src/waw/waw_convert.h"
#include "../../src/waw/waw_image.h"
#include "../../src/waw/waw_sound.h"
#include "../../src/waw/waw_weapon.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>

int main(int argc, char **argv)
{
    if (argc < 6)
    {
        printf("wawbuild <out> <World at War folder> <template zone.ff> <game asset names.txt> <weapon>...\n");
        return 2;
    }
    const std::string out = argv[1], waw = argv[2];
    t5::Zone tz;
    if (!tz.Load(argv[3]))
    {
        printf("%s: %s\n", argv[3], tz.error.c_str());
        return 1;
    }
    std::set<std::string> gameNames;
    {
        std::ifstream in(argv[4]);
        for (std::string l; std::getline(in, l);)
            gameNames.insert(l);
    }
    // World at War's zones: patches first (they override), the zombie maps, common, the English strings
    std::vector<t4::Zone *> zones;
    waw::Converter conv;
    for (const char *z : {"nazi_zombie_factory_patch", "nazi_zombie_sumpf_patch", "nazi_zombie_asylum_patch", "patch",
                          "nazi_zombie_factory", "nazi_zombie_asylum", "nazi_zombie_sumpf", "nazi_zombie_prototype", "common",
                          "localized_nazi_zombie_factory", "localized_nazi_zombie_sumpf", "localized_nazi_zombie_asylum"})
    {
        t4::Zone *zz = new t4::Zone;
        const std::string p = waw + "/zone/english/" + z + ".ff";
        if (!zz->Load(p))
        {
            printf("skipping %s: %s\n", z, zz->error.c_str());
            delete zz;
            continue;
        }
        zones.push_back(zz);
        conv.AddSource(zz);
    }
    conv.materialTemplate = [&tz](const std::string &t, const std::string &n, waw::MaterialTemplate &o) { return waw::TemplateFromZone(tz, t, n, o); };
    conv.gameHas = [&gameNames](int, const std::string &n) {
        std::string low = n;
        for (char &c : low)
            c = (char)tolower((unsigned char)c);
        return gameNames.count(low) > 0;
    };
    conv.playerAnimType = [](const std::string &n) {
        static const char *names[] = {"none", "default", "other", "sniper", "m203", "hold", "briefcase", "reviver", "radio",
                                      "dualwield", "remotecontrol", "crossbow", "minigun", "beltfed", "g11", "rearclip",
                                      "rearclipsniper", "ballisticknife", "nopump", "hatchet", "grimreaper", "zipline"};
        for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); ++i)
            if (n == names[i])
                return i;
        return 1;
    };
    for (int a = 5; a < argc; ++a)
    {
        std::string w = argv[a];
        if (w.compare(0, 4, "waw_") == 0)   // a port name: the World at War weapon it comes from
            w = conv.T4WeaponFor(w);
        const int i = w.empty() ? -1 : conv.Weapon(w);
        if (i < 0)
        {
            printf("weapon %s: not converted\n", w.c_str());
            continue;
        }
        // its name on screen, and (the base weapon's) wall-buy hint the mod's scripts show: WAWPORT_HINT_<NAME>
        const t5::WNode *var = conv.assets[i].ref.node;
        const t5::WRef *dn = const_cast<t5::WNode *>(var)->kid((uint32_t)t5::FieldIndex(var->type, "szDisplayName") << 16);
        const std::string display = dn ? dn->str : "";
        if (!display.empty() && !conv.gameHas(waw::T5_LOCALIZE, display) && conv.Localize(display) < 0)
            printf("weapon %s: no string %s\n", w.c_str(), display.c_str());
        if (w.size() < 9 || w.compare(w.size() - 9, 9, "_upgraded"))
        {
            std::string base = waw::PortName(w).substr(4), up;
            for (char c : base)
                up += (char)toupper((unsigned char)c);
            std::string shown = display;
            const int li = conv.Localize(display);
            if (li >= 0)
                for (auto &k : conv.assets[li].ref.node->kids)
                    if (k.first == (uint32_t)t5::FieldIndex(conv.assets[li].ref.node->type, "value") << 16)
                        shown = k.second.str;
            if (!shown.empty() && shown[0] == '"')
                shown = shown.substr(1, shown.size() - 2);
            conv.Localize("WAWPORT_HINT_" + up, "Hold ^3[{+activate}]^7 to buy " + shown + " [Cost: &&1]");
        }
    }
    // the zone
    std::filesystem::create_directories(out + "/zone");
    std::filesystem::create_directories(out + "/images");
    t5::Zone w;
    std::vector<uint8_t> zone;
    if (!w.Write(conv.strings, conv.assets, zone))
    {
        printf("write: %s\n", w.error.c_str());
        return 1;
    }
    const std::vector<uint8_t> ff = t5::Zone::FastFile(zone, 0x1D9);
    std::ofstream(out + "/zone/waw_weapons.ff", std::ios::binary).write((const char *)ff.data(), (std::streamsize)ff.size());
    // the images it streams
    waw::IwdSet iwd;
    iwd.AddFolder(waw + "/main");
    int images = 0;
    for (const waw::ImageFile &im : conv.images)
    {
        std::vector<uint8_t> t4, t5;
        if (!iwd.Read("images/" + im.name + ".iwi", t4) || !waw::IwiT4ToT5(t4, t5))
        {
            printf("image %s: not converted\n", im.name.c_str());
            continue;
        }
        std::ofstream(out + "/images/" + im.name + ".iwi", std::ios::binary).write((const char *)t5.data(), (std::streamsize)t5.size());
        ++images;
    }
    // the sounds they name
    waw::Sounds snd;
    for (const t4::Zone *z : zones)
        snd.AddSource(z);
    for (const std::string &n : conv.soundNames)
        snd.Want(n);
    for (const waw::Sounds::File &f : snd.files)
    {
        const std::filesystem::path p = out + "/sound/" + f.path;
        std::filesystem::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary).write((const char *)f.data, (std::streamsize)f.size);
    }
    std::filesystem::create_directories(out + "/sound");
    std::ofstream(out + "/sound/waw_weapons.aliases", std::ios::binary) << snd.AliasesText();
    printf("sounds: %zu aliases, %zu files\n", snd.Count(), snd.files.size());
    for (const std::string &n : snd.notes)
        printf("note: %s\n", n.c_str());
    t5::Zone back;
    printf("zone: %zu assets, %zu script strings, %zu bytes (reads back: %s); %d images\n", conv.assets.size(), conv.strings.size(),
           ff.size(), back.Load(out + "/zone/waw_weapons.ff") ? "ok" : back.error.c_str(), images);
    for (const std::string &n : conv.notes)
        printf("note: %s\n", n.c_str());
    return 0;
}
