// Walks World at War zones with the native reader (src/waw) and prints what it found, to check it against the game's
// own data: t4test <zone.ff>...  (-w: list each weapon with its models, sounds and icons)
#include "../../src/waw/t4_reader.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

int main(int argc, char **argv)
{
    bool weapons = false;
    int bad = 0;
    for (int a = 1; a < argc; ++a)
    {
        if (!strcmp(argv[a], "-w"))
        {
            weapons = true;
            continue;
        }
        auto t0 = std::chrono::steady_clock::now();
        t4::Zone z;
        const bool ok = z.Load(argv[a]);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        printf("%s: %s, %zu assets, end %zu of %zu, %.0f ms%s%s\n", argv[a], ok ? "ok" : "FAILED", z.assets.size(), z.p, z.n, ms,
               ok ? "" : ": ", ok ? "" : z.error.c_str());
        if (!ok)
        {
            ++bad;
            continue;
        }
        if (!weapons)
            continue;
        for (const auto &as : z.assets)
        {
            if (as.type != 24 || !as.node)
                continue;
            const t4::Node *w = as.node;
            t4::Ref self;
            self.kind = t4::Ref::Struct;
            self.node = const_cast<t4::Node *>(w);
            printf("weapon %s\n", z.NameOf(self));
            // the names OpenAssetTools' weapon files use, to compare with its dumps
            for (int i = 0; i < 16; ++i)
            {
                const std::string n = i ? std::to_string(i + 1) : "";
                if (const t4::Ref *k = w->kid("gunXModel", i))
                    printf("  gunModel%s=%s\n", n.c_str(), z.NameOf(*k));
                if (const t4::Ref *k = w->kid("worldModel", i))
                    printf("  worldModel%s=%s\n", n.c_str(), z.NameOf(*k));
            }
            if (const t4::Ref *k = w->kid("handXModel"))
                printf("  handModel=%s\n", z.NameOf(*k));
            for (const char *f : {"fireSound", "fireSoundPlayer", "reloadSound", "raiseSound", "pickupSound", "emptyFireSound",
                                  "hudIcon", "killIcon", "viewFlashEffect", "worldFlashEffect"})
                if (const t4::Ref *k = w->kid(f))
                    printf("  %s=%s\n", f, z.NameOf(*k));
            int anims = 0;
            for (int i = 0; i < 64; ++i)
                if (const t4::Ref *k = w->kid("szXAnims", i))
                {
                    ++anims;
                    printf("  anim%d=%s\n", i, z.NameOf(*k));
                }
            printf("  anims %d\n", anims);
        }
    }
    return bad;
}
