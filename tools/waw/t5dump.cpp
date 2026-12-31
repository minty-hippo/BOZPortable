// Prints an asset of a zone, member by member (pointers followed): t5dump <zone.ff> <type> <name> [depth]; built with -DNS=t4 for World at War zones
#ifndef NS
#define NS t5
#include "../../src/waw/t5_reader.h"
#else
#include "../../src/waw/t4_reader.h"
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>

static void Dump(const NS::Zone &z, const NS::Node *n, int depth, int maxDepth)
{
    const NS::T4Type &T = n->T();
    for (int i = 0; i < T.fieldCount; ++i)
    {
        const NS::T4Field &f = NS::FieldAt(T.firstField + i);
        const NS::T4Type &ft = NS::TypeAt(f.type);
        const uint32_t es = f.ptr || f.ptrArray ? 4 : ft.size;
        const uint32_t cnt = f.isArray && es ? f.fsize / es : 1;
        if (!f.ptr && !f.ptrArray && !ft.kind)
        {
            printf("%*s%s =", depth * 2, "", f.name);
            for (uint32_t e = 0; e < cnt && e < 24; ++e)
            {
                const uint8_t *p = n->data + f.off + e * es;
                if (ft.prim == 'F' && es == 4) { float v; memcpy(&v, p, 4); printf(" %g", v); }
                else { long long v = 0; memcpy(&v, p, es < 8 ? es : 8); if (ft.prim == 'S' && es < 8 && (p[es - 1] & 0x80)) v -= 1LL << (8 * es); printf(" %lld", v); }
            }
            printf(cnt > 24 ? " ...\n" : "\n");
            continue;
        }
        for (uint32_t e = 0; e < cnt; ++e)
        {
            const NS::Ref *k = n->kid(f.name, (int)e);
            if (!k)
                continue;
            NS::Ref r = z.Deref(*k, f.type);
            printf("%*s%s%s: ", depth * 2, "", f.name, cnt > 1 ? ("[" + std::to_string(e) + "]").c_str() : "");
            if (r.kind == NS::Ref::Str) printf("'%s'\n", r.str);
            else if (r.kind == NS::Ref::Data) printf("%u x %s\n", r.count, r.type == 0xFFFF ? "bytes" : NS::TypeAt(r.type).name);
            else if (r.kind == NS::Ref::Struct || r.kind == NS::Ref::List)
            {
                const bool asset = (f.ptr || f.ptrArray) && k->kind == NS::Ref::Alias;
                if (asset || depth >= maxDepth) { printf("%s%s\n", asset ? "-> " : "", z.NameOf(r)); continue; }
                if (r.kind == NS::Ref::List) { printf("%zu x %s\n", r.list->size(), ft.name); for (size_t j = 0; j < r.list->size() && j < 4; ++j) if ((*r.list)[j].kind == NS::Ref::Struct) Dump(z, (*r.list)[j].node, depth + 1, maxDepth); }
                else { printf("%s\n", ft.name); Dump(z, r.node, depth + 1, maxDepth); }
            }
            else printf("(unresolved)\n");
        }
    }
}

int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    NS::Zone z;
    if (!z.Load(argv[1])) { printf("%s\n", z.error.c_str()); return 1; }
    const int type = atoi(argv[2]);
    for (auto &a : z.assets)
    {
        if (a.type != type || !a.node) continue;
        NS::Ref r; r.kind = NS::Ref::Struct; r.node = a.node;
        if (strcasecmp(z.NameOf(r), argv[3])) continue;
        Dump(z, a.node, 0, argc > 4 ? atoi(argv[4]) : 3);
        return 0;
    }
    printf("not found\n");
    return 1;
}
