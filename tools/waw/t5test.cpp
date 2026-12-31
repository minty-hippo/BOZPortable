// Walks Black Ops zones with the T5 build of the reader (src/waw): t5test <zone.ff>... [-v: list the assets]
#include "../../src/waw/t5_reader.h"
#include <cstdio>
#include <cstring>

int main(int argc, char **argv)
{
    int bad = 0;
    bool verbose = false;
    for (int a = 1; a < argc; ++a)
    {
        if (!strcmp(argv[a], "-v"))
        {
            verbose = true;
            continue;
        }
        t5::Zone z;
        const bool ok = z.Load(argv[a]);
        printf("%s: %s, %zu assets, end %zu of %zu%s%s\n", argv[a], ok ? "ok" : "FAILED", z.assets.size(), z.p, z.n,
               ok ? "" : ": ", ok ? "" : z.error.c_str());
        bad += !ok;
        if (!ok)   // the last assets walked, to see which went wrong
            for (size_t i = z.assetPos.size() > 4 ? z.assetPos.size() - 4 : 0; i < z.assetPos.size(); ++i)
            {
                t5::Ref r;
                r.kind = t5::Ref::Struct;
                r.node = z.assets[i].node;
                printf("  #%zu type %d at %zu: %s\n", i, z.assets[i].type, z.assetPos[i], r.node ? z.NameOf(r) : "?");
            }
        if (verbose)
            for (size_t i = 0; i < z.assets.size(); ++i)
            {
                t5::Ref r;
                r.kind = t5::Ref::Struct;
                r.node = z.assets[i].node;
                printf("  %zu type %d at %zu %s\n", i, z.assets[i].type, i < z.assetPos.size() ? z.assetPos[i] : 0, r.node ? z.NameOf(r) : "(none)");
            }
    }
    return bad;
}
