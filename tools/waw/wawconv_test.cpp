// Converts World at War assets with the native converter (src/waw/waw_convert.cpp) and compares them with another
// conversion of the same assets in a Black Ops zone (OpenAssetTools' build of the weapons, for one):
//   wawconv_test <oat zone.ff> <world at war zone.ff>... [-t type] [-w out.ff]
#include "../../src/waw/waw_convert.h"
#include "../../src/waw/waw_image.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <set>

namespace
{
const t5::Zone *g_ref = nullptr;
const waw::Converter *g_conv = nullptr;
int g_diffs = 0, g_shown = 0, g_maxShown = 30;
const char *g_focus = nullptr;
std::set<std::string> g_skip;   // -x: names the game has of its own (lower case): the reference zone may hold those   // -f name: show only this asset's differences
std::set<std::string> g_diffFields;

// script-string members: compared by the string they name
bool IsScriptString(const char *type, const char *field)
{
    static const char *list[][2] = {{"XAnimParts", "names"}, {"XAnimNotifyInfo", "name"}, {"XModel", "localBoneNames"},
                                    {"WeaponVariantDef", "hideTags"}, {"WeaponDef", "notetrackSoundMapKeys"},
                                    {"WeaponDef", "notetrackSoundMapValues"}};
    for (auto &l : list)
        if (!strcmp(type, l[0]) && !strcmp(field, l[1]))
            return true;
    return false;
}
std::string RefString(uint16_t i) { return i < g_ref->scriptStrings.size() ? g_ref->scriptStrings[i] : "?"; }
std::string MineString(uint16_t i) { return i < g_conv->strings.size() ? g_conv->strings[i] : "?"; }

void Diff(const std::string &path, const std::string &what)
{
    ++g_diffs;
    std::string f = path.substr(path.find('.') == std::string::npos ? 0 : path.find('.'));
    for (size_t b; (b = f.find('[')) != std::string::npos;)
        f.erase(b, f.find(']', b) - b + 1);
    g_diffFields.insert(f);
    if ((!g_focus || path.find(g_focus) == 0) && g_shown++ < g_maxShown)
        printf("  differ %s: %s\n", path.c_str(), what.c_str());
}

void Compare(const t5::WRef &a, const t5::WRef &b, int type, const std::string &path, const char *ownerType, const char *field);

// a struct's bytes (pointer slots aside), then what its pointers hold
void CompareNode(const t5::WNode *a, const t5::WNode *b, const uint8_t *ab, const uint8_t *bb, int type, const std::string &path)
{
    const t5::T4Type &T = t5::TypeAt(type);
    for (int i = 0; i < T.fieldCount; ++i)
    {
        const t5::T4Field &f = t5::FieldAt(T.firstField + i);
        const t5::T4Type &ft = t5::TypeAt(f.type);
        const uint32_t es = f.ptr || f.ptrArray ? 4 : ft.size;
        const uint32_t cnt = f.isArray && es ? f.fsize / es : 1;
        for (uint32_t e = 0; e < cnt; ++e)
        {
            const std::string p = path + "." + f.name + (f.isArray ? "[" + std::to_string(e) + "]" : "");
            const uint32_t key = (uint32_t)i << 16 | e;
            if (f.ptr || f.ptrArray)
            {
                const t5::WRef *ka = a ? const_cast<t5::WNode *>(a)->kid(key) : nullptr;
                const t5::WRef *kb = b ? const_cast<t5::WNode *>(b)->kid(key) : nullptr;
                t5::WRef none;
                Compare(ka ? *ka : none, kb ? *kb : none, f.type, p, T.name, f.name);
                continue;
            }
            if (ft.kind)
            {
                const t5::WRef *ka = a ? const_cast<t5::WNode *>(a)->kid(key) : nullptr;
                const t5::WRef *kb = b ? const_cast<t5::WNode *>(b)->kid(key) : nullptr;
                if (ft.kind == 1 || (ka && kb))
                    CompareNode(ka ? ka->node : nullptr, kb ? kb->node : nullptr, ab + f.off + e * es, bb + f.off + e * es, f.type, p);
                else if (memcmp(ab + f.off + e * es, bb + f.off + e * es, es))
                    Diff(p, "union bytes");
                continue;
            }
            const uint8_t *x = ab + f.off + e * es, *y = bb + f.off + e * es;
            if (IsScriptString(T.name, f.name))
            {
                uint16_t sx, sy;
                memcpy(&sx, x, 2);
                memcpy(&sy, y, 2);
                if (MineString(sx) != RefString(sy))
                    Diff(p, MineString(sx) + " vs " + RefString(sy));
            }
            else if (memcmp(x, y, es))
            {
                char buf[128];
                if (ft.prim == 'F' && es == 4)
                {
                    float fx, fy;
                    memcpy(&fx, x, 4);
                    memcpy(&fy, y, 4);
                    snprintf(buf, sizeof(buf), "%g vs %g", fx, fy);
                }
                else
                {
                    long long vx = 0, vy = 0;
                    memcpy(&vx, x, es < 8 ? es : 8);
                    memcpy(&vy, y, es < 8 ? es : 8);
                    snprintf(buf, sizeof(buf), "%lld vs %lld", vx, vy);
                }
                Diff(p, buf);
            }
        }
    }
}

void Compare(const t5::WRef &a, const t5::WRef &b, int type, const std::string &path, const char *ownerType, const char *field)
{
    // a single struct and a one-element list are the same
    const t5::WRef &x = a.kind == t5::WRef::List && a.list.size() == 1 ? a.list[0] : a;
    const t5::WRef &y = b.kind == t5::WRef::List && b.list.size() == 1 ? b.list[0] : b;
    if (x.kind != y.kind)
    {
        // plain structs written as bytes on one side
        auto flat = [](const t5::WRef &r, std::vector<uint8_t> &o) {
            if (r.kind == t5::WRef::Data) { o = r.data; return true; }
            if (r.kind == t5::WRef::Struct && r.node) { o = r.node->bytes; return true; }
            if (r.kind != t5::WRef::List) return false;
            o.clear();
            for (auto &e : r.list)
            {
                if (e.kind != t5::WRef::Struct || !e.node) return false;
                o.insert(o.end(), e.node->bytes.begin(), e.node->bytes.end());
            }
            return true;
        };
        std::vector<uint8_t> fx, fy;
        if ((x.kind == t5::WRef::Data || y.kind == t5::WRef::Data) && flat(x, fx) && flat(y, fy))
        {
            t5::WRef dx, dy;
            dx.kind = dy.kind = t5::WRef::Data;
            dx.data = fx;
            dy.data = fy;
            Compare(dx, dy, type, path, ownerType, field);
            return;
        }
        Diff(path, "kind " + std::to_string(x.kind) + " vs " + std::to_string(y.kind));
        return;
    }
    switch (x.kind)
    {
    case t5::WRef::Str:
        if (x.str != y.str)
            Diff(path, "'" + x.str + "' vs '" + y.str + "'");
        break;
    case t5::WRef::Asset:
    {
        // the asset each names, by name
        auto nameOf = [](const t5::WAsset &as, bool mine) -> std::string {
            (void)mine;
            const t5::WNode *n = as.ref.node;
            for (auto &k : n->kids)
                if (k.second.kind == t5::WRef::Str)
                    return k.second.str;
                else if (k.second.kind == t5::WRef::Struct && k.second.node)
                    for (auto &kk : k.second.node->kids)
                        if (kk.second.kind == t5::WRef::Str)
                            return kk.second.str;
            return "?";
        };
        (void)nameOf;
        break;
    }
    case t5::WRef::Data:
        if (IsScriptString(ownerType, field))
        {
            for (size_t i = 0; i + 1 < x.data.size() && i + 1 < y.data.size(); i += 2)
            {
                uint16_t sx, sy;
                memcpy(&sx, &x.data[i], 2);
                memcpy(&sy, &y.data[i], 2);
                if (MineString(sx) != RefString(sy))
                {
                    Diff(path + "[" + std::to_string(i / 2) + "]", MineString(sx) + " vs " + RefString(sy));
                    break;
                }
            }
            if (x.data.size() != y.data.size())
                Diff(path, "size " + std::to_string(x.data.size()) + " vs " + std::to_string(y.data.size()));
        }
        else if (x.data != y.data)
        {
            size_t i = 0;
            while (i < x.data.size() && i < y.data.size() && x.data[i] == y.data[i])
                ++i;
            std::string w;
            for (size_t j = i & ~(size_t)3; j < (i & ~(size_t)3) + 16 && j + 4 <= x.data.size() && j + 4 <= y.data.size(); j += 4)
            {
                int32_t a4, b4;
                memcpy(&a4, &x.data[j], 4);
                memcpy(&b4, &y.data[j], 4);
                w += " " + std::to_string(a4) + "/" + std::to_string(b4);
            }
            Diff(path, "data (" + std::to_string(x.data.size()) + " vs " + std::to_string(y.data.size()) + " bytes, first difference at " + std::to_string(i) + ":" + w + ")");
        }
        break;
    case t5::WRef::Struct:
        CompareNode(x.node, y.node, x.node->bytes.data(), y.node->bytes.data(), type, path);
        break;
    case t5::WRef::List:
        if (x.list.size() != y.list.size())
        {
            std::string w;
            if (!strcmp(field, "notify"))
            {
                auto names = [&](const t5::WRef &l, bool mine) {
                    std::string o;
                    for (auto &e : l.list)
                        if (e.node)
                        {
                            uint16_t sidx;
                            float t;
                            memcpy(&sidx, e.node->bytes.data(), 2);
                            memcpy(&t, e.node->bytes.data() + 4, 4);
                            o += " " + (mine ? MineString(sidx) : RefString(sidx)) + "@" + std::to_string(t);
                        }
                    return o;
                };
                w = ":" + names(x, true) + " |" + names(y, false);
            }
            Diff(path, "count " + std::to_string(x.list.size()) + " vs " + std::to_string(y.list.size()) + w);
            break;
        }
        for (size_t i = 0; i < x.list.size(); ++i)
            Compare(x.list[i], y.list[i], type, path + "[" + std::to_string(i) + "]", ownerType, field);
        break;
    default:
        break;
    }
}
} // namespace

int main(int argc, char **argv)
{
    if (argc < 3)
        return 2;
    int only = waw::T5_XANIM;
    const char *writeTo = nullptr;
    const char *iwdFolder = nullptr, *refImages = nullptr;   // -iwi <World at War main> <reference images folder>
    t5::Zone ref;
    if (!ref.Load(argv[1]))
    {
        printf("%s: %s\n", argv[1], ref.error.c_str());
        return 1;
    }
    std::vector<t4::Zone *> zones;
    waw::Converter conv;
    for (int a = 2; a < argc; ++a)
    {
        if (!strcmp(argv[a], "-t") && a + 1 < argc)
        {
            only = atoi(argv[++a]);
            continue;
        }
        if (!strcmp(argv[a], "-x") && a + 1 < argc)
        {
            std::ifstream in(argv[++a]);
            for (std::string l; std::getline(in, l);)
                g_skip.insert(l);
            continue;
        }
        if (!strcmp(argv[a], "-f") && a + 1 < argc)
        {
            g_focus = argv[++a];
            g_maxShown = 80;
            continue;
        }
        if (!strcmp(argv[a], "-iwi") && a + 2 < argc)
        {
            iwdFolder = argv[++a];
            refImages = argv[++a];
            continue;
        }
        if (!strcmp(argv[a], "-w") && a + 1 < argc)
        {
            writeTo = argv[++a];
            continue;
        }
        t4::Zone *z = new t4::Zone;
        if (!z->Load(argv[a]))
        {
            printf("%s: %s\n", argv[a], z->error.c_str());
            return 1;
        }
        zones.push_back(z);
        conv.AddSource(z);
    }
    g_ref = &ref;
    g_conv = &conv;
    // materials' techset templates: the reference zone's materials on each techset
    conv.materialTemplate = [&ref](const std::string &techset, const std::string &want, waw::MaterialTemplate &out) {
        // a material of the wanted name if it is on the techset, else the first on it
        const t5::Node *pick = nullptr;
        for (const auto &as : ref.assets)
        {
            if (as.type != waw::T5_MATERIAL || !as.node)
                continue;
            t5::Ref r;
            r.kind = t5::Ref::Struct;
            r.node = as.node;
            if (ref.NameOf(ref.Get(as.node, "localTechniqueSet")) != techset)
                continue;
            if (!pick || want == ref.NameOf(r))
                pick = as.node;
        }
        for (const auto &as : ref.assets)
        {
            if (as.node != pick)
                continue;
            if (as.type != waw::T5_MATERIAL || !as.node)
                continue;
            const t5::Node *m = as.node;
            t5::Ref ts = ref.Get(m, "localTechniqueSet");
            std::string tn = ref.NameOf(ts);
            if (tn != techset)
                continue;
            out.material.assign(m->data, m->data + m->T().size);
            auto each = [&](const char *field, const std::function<void(const t5::Node *)> &fn) {
                t5::Ref r = ref.Get(m, field);
                if (r.kind == t5::Ref::Struct)
                    fn(r.node);
                else if (r.kind == t5::Ref::List)
                    for (const t5::Ref &e : *r.list)
                        if (e.kind == t5::Ref::Struct)
                            fn(e.node);
            };
            out.textures.clear();
            each("textureTable", [&](const t5::Node *t) {
                waw::MaterialTemplate::Texture tx;
                tx.def.assign(t->data, t->data + t->T().size);
                const t5::Ref *u = t->kid("u");
                if (u && u->node)
                    tx.image = ref.NameOf(ref.Get(u->node, "image"));
                out.textures.push_back(tx);
            });
            auto bytes = [&](const char *field, std::vector<uint8_t> &o) {
                o.clear();
                t5::Ref r = ref.Get(m, field);
                if (r.kind == t5::Ref::Data && r.data)
                    o.assign(r.data, r.data + (size_t)r.count * t5::TypeAt(r.type).size);
                else
                    each(field, [&](const t5::Node *n) { o.insert(o.end(), n->data, n->data + n->T().size); });
            };
            bytes("localConstantTable", out.constants);
            bytes("stateBitsTable", out.stateBits);
            return true;
        }
        return false;
    };
    int compared = 0, missing = 0;
    for (const auto &as : ref.assets)
    {
        if (as.type != only || !as.node)
            continue;
        t5::Ref r;
        r.kind = t5::Ref::Struct;
        r.node = as.node;
        const std::string name = ref.NameOf(r);
        if (name.empty() || name[0] == ',')
            continue;
        {
            std::string low = name;
            for (char &ch : low)
                ch = (char)tolower((unsigned char)ch);
            if (g_skip.count(low))
                continue;
        }
        int idx = -1;
        if (only == waw::T5_XANIM)
            idx = conv.Anim(name);
        else if (only == waw::T5_XMODEL)
            idx = conv.Model(name);
        else if (only == waw::T5_MATERIAL)
            idx = conv.Material(name);
        if (idx < 0)
        {
            ++missing;
            continue;
        }
        const int before = g_diffs;
        Compare(conv.assets[idx].ref, ref.ToWrite(r), as.node->type, name, "", "");
        ++compared;
        if (g_diffs != before && g_shown < g_maxShown && !g_focus)
            printf("%s: %d differences\n", name.c_str(), g_diffs - before);
    }
    printf("compared %d (not converted %d), %d differences in fields:", compared, missing, g_diffs);
    for (const auto &f : g_diffFields)
        printf(" %s", f.c_str());
    printf("\n");
    if (iwdFolder)
    {
        // the images the converted materials stream: World at War's files, converted, against the reference's
        waw::IwdSet iwd;
        iwd.AddFolder(iwdFolder);
        int same = 0, differ = 0, noSource = 0, noRef = 0;
        for (const waw::ImageFile &im : conv.images)
        {
            std::vector<uint8_t> t4, t5;
            if (!iwd.Read("images/" + im.name + ".iwi", t4))
            {
                if (noSource++ < 5)
                    printf("  no World at War file for image %s\n", im.name.c_str());
                continue;
            }
            if (!waw::IwiT4ToT5(t4, t5))
            {
                ++differ;
                printf("  image %s: not converted (format %d)\n", im.name.c_str(), t4.size() > 4 ? t4[4] : -1);
                continue;
            }
            std::ifstream in(std::string(refImages) + "/" + im.name + ".iwi", std::ios::binary);
            if (!in)
            {
                ++noRef;
                continue;
            }
            std::vector<uint8_t> ref((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (ref == t5)
                ++same;
            else
            {
                ++differ;
                if (differ < 6)
                    printf("  image %s differs (%zu vs %zu bytes)\n", im.name.c_str(), t5.size(), ref.size());
            }
        }
        printf("images: %zu in %zu archived files; %d the same, %d differ, %d without a source, %d without a reference\n",
               conv.images.size(), iwd.size(), same, differ, noSource, noRef);
    }
    for (size_t i = 0; i < conv.notes.size() && i < 10; ++i)
        printf("note: %s\n", conv.notes[i].c_str());
    if (writeTo)
    {
        t5::Zone w;
        std::vector<uint8_t> zone;
        if (!w.Write(conv.strings, conv.assets, zone))
        {
            printf("write: %s\n", w.error.c_str());
            return 1;
        }
        const std::vector<uint8_t> ff = t5::Zone::FastFile(zone, 0x1D9);
        std::ofstream(writeTo, std::ios::binary).write((const char *)ff.data(), (std::streamsize)ff.size());
        t5::Zone back;
        printf("wrote %s: %zu assets, reads back %s\n", writeTo, conv.assets.size(), back.Load(writeTo) ? "ok" : back.error.c_str());
    }
    return 0;
}
