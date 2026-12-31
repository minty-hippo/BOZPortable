// Walks Black Ops zones with the T5 build of the reader (src/waw): t5test <zone.ff>... [-v: list the assets]
#include "../../src/waw/t5_reader.h"
#include <cstdio>
#include <cstring>

#include <fstream>

// -rt <in.ff> <out.ff>: read a zone, write it again from what was read, and read the result back
static int RoundTrip(const char *in, const char *outPath)
{
    t5::Zone z;
    if (!z.Load(in))
    {
        printf("%s: %s\n", in, z.error.c_str());
        return 1;
    }
    uint32_t hdr[9];
    memcpy(hdr, z.d, sizeof(hdr));
    printf("read: blocks");
    for (int b = 0; b < 7; ++b)
        printf(" %u/%u", z.peak[b], hdr[2 + b]);
    printf(" (walk/header)\n");
    std::vector<t5::WAsset> list;
    for (const auto &a : z.assets)
    {
        t5::Ref r;
        r.kind = t5::Ref::Struct;
        r.node = a.node;
        list.push_back(t5::WAsset{a.type, z.ToWrite(r)});
    }
    t5::Zone w;
    std::vector<uint8_t> zone;
    if (!w.Write(z.scriptStrings, list, zone))
    {
        printf("write: %s\n", w.error.c_str());
        return 1;
    }
    const std::vector<uint8_t> ff = t5::Zone::FastFile(zone, 0x1D9);
    std::ofstream(outPath, std::ios::binary).write((const char *)ff.data(), (std::streamsize)ff.size());
    printf("wrote %zu bytes (%zu decompressed, %zu read)\n", ff.size(), zone.size(), z.n);
    t5::Zone back;
    const bool ok = back.Load(outPath);
    printf("read back: %s, %zu assets%s%s\n", ok ? "ok" : "FAILED", back.assets.size(), ok ? "" : ": ", ok ? "" : back.error.c_str());
    return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "-rt"))
        return RoundTrip(argv[2], argv[3]);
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
