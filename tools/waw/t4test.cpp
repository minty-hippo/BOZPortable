// Walks World at War zones with the native reader (src/waw) and prints what it found, to check it against the game's
// own data: t4test <zone.ff>...  (-w: list each weapon with its models, sounds and icons)
#include "../../src/waw/t4_reader.h"
#include "../../src/waw/waw_weapon.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

// every field of a struct: numbers, strings and the names of what its pointers name (-d)
static void DumpFields(const t4::Zone &z, const t4::Node *n, const std::string &prefix)
{
    const t4::T4Type &T = n->T();
    for (int fi = 0; fi < T.fieldCount; ++fi)
    {
        const t4::T4Field &f = t4::FieldAt(T.firstField + fi);
        const t4::T4Type &ft = t4::TypeAt(f.type);
        const uint32_t es = f.ptr || f.ptrArray ? 4 : ft.size;
        const int cnt = f.isArray && es ? (int)(f.fsize / es) : 1;
        for (int i = 0; i < cnt && i < 256; ++i)
        {
            const std::string key = prefix + f.name + (f.isArray ? "[" + std::to_string(i) + "]" : "");
            if (f.ptr || f.ptrArray)
            {
                const t4::Ref *k = n->kid(f.name, i);
                if (!k)
                    continue;
                t4::Ref r = z.Deref(*k);
                if (r.kind == t4::Ref::Str)
                    printf("  %s=\"%s\"\n", key.c_str(), r.str);
                else if (r.kind == t4::Ref::Struct)
                    printf("  %s=@%s\n", key.c_str(), z.NameOf(r));
                continue;
            }
            if (ft.kind == 0 && ft.size)
            {
                const uint8_t *p = n->data + f.off + i * ft.size;
                if (ft.prim == 'F')
                {
                    float v;
                    memcpy(&v, p, 4);
                    printf("  %s=%g\n", key.c_str(), v);
                }
                else
                {
                    long long v = 0;
                    if (ft.size == 1) v = ft.prim == 'S' ? (int8_t)p[0] : p[0];
                    else if (ft.size == 2) { uint16_t x; memcpy(&x, p, 2); v = ft.prim == 'S' ? (int16_t)x : x; }
                    else if (ft.size == 4) { uint32_t x; memcpy(&x, p, 4); v = ft.prim == 'S' ? (int32_t)x : x; }
                    printf("  %s=%lld\n", key.c_str(), v);
                }
            }
            else if (ft.kind)
            {
                const t4::Ref *k = n->kid(f.name, i);
                if (k && k->kind == t4::Ref::Struct)
                {
                    if (!strcmp(ft.name, "SndAliasCustom"))
                        printf("  %s=@%s\n", key.c_str(), z.NameOf(*k));
                    else
                        DumpFields(z, k->node, key + ".");
                }
            }
        }
    }
}

int main(int argc, char **argv)
{
    bool weapons = false, dump = false, files = false;
    int bad = 0;
    for (int a = 1; a < argc; ++a)
    {
        if (!strcmp(argv[a], "-w"))
        {
            weapons = true;
            continue;
        }
        if (!strcmp(argv[a], "-f"))
        {
            weapons = files = true;
            continue;
        }
        if (!strcmp(argv[a], "-d"))
        {
            weapons = dump = true;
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
            if (files)
            {
                printf("weapon %s\n%s\n", waw::WeaponName(z, w).c_str(), waw::WeaponFile(z, w).c_str());
                continue;
            }
            printf("weapon %s\n", z.NameOf(self));
            if (dump)
            {
                DumpFields(z, w, "");
                continue;
            }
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
