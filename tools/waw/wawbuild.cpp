// Builds the waw mod's files with the native converter (src/waw/waw_build.cpp), outside the game:
//   wawbuild <out folder> <World at War folder> <template zone.ff> <game asset names.txt> [<weapon>...]
// writes <out>/zone/waw_weapons.ff, <out>/images/*.iwi and <out>/sound (waw_weapons.aliases and its WAVs). Weapons are
// port names (waw_ppsh) or World at War's (zombie_ppsh); none: all of them. The template zone stands in for the game's
// own materials (a Black Ops zone with materials on the techsets the weapons use); the names (one per line, lower case)
// for the assets the game has. WAW_KEEP_ALL=1 keeps all of World at War's assets in memory (diagnostics).
#include "../../src/waw/waw_build.h"
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <set>

int main(int argc, char **argv)
{
    if (argc < 5)
    {
        printf("wawbuild <out> <World at War folder> <template zone.ff> <game asset names.txt> [<weapon>...]\n");
        return 2;
    }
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
    waw::BuildInput in;
    in.outDir = argv[1];
    in.wawDir = argv[2];
    in.materialTemplate = [&tz](const std::string &t, const std::string &n, waw::MaterialTemplate &o) {
        return waw::TemplateFromZone(tz, t, n, o);
    };
    in.gameHas = [&gameNames](int, const std::string &n) {
        std::string low = n;
        for (char &c : low)
            c = (char)tolower((unsigned char)c);
        return gameNames.count(low) > 0;
    };
    for (int a = 5; a < argc; ++a)
        in.weapons.push_back(argv[a]);
    in.keepAll = getenv("WAW_KEEP_ALL") != nullptr;
    in.log = [](const std::string &s) { printf("%s\n", s.c_str()); };
    std::string error;
    if (!waw::Build(in, error))
    {
        printf("error: %s\n", error.c_str());
        return 1;
    }
    t5::Zone back;
    printf("zone reads back: %s\n", back.Load(in.outDir + "/zone/waw_weapons.ff") ? "ok" : back.error.c_str());
    return 0;
}
