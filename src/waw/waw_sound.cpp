// BOZportable: World at War's sound aliases as the port's mod sound aliases (see waw_sound.h).
#include "waw_sound.h"
#include <cctype>
#include <cstdio>
#include <cstring>

namespace waw
{
namespace
{
std::string Lower(std::string s)
{
    for (char &c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}
// World at War's types (its XAssetType)
constexpr int T4_SOUND = 9;
// a counted pointer's elements: one struct, or a list of them
template <class Fn> void Each(const t4::Ref &r, Fn fn)
{
    if (r.kind == t4::Ref::Struct && r.node)
        fn(r.node);
    else if (r.kind == t4::Ref::List && r.list)
        for (const t4::Ref &e : *r.list)
            if (e.kind == t4::Ref::Struct && e.node)
                fn(e.node);
}
} // namespace

void Sounds::AddSource(const t4::Zone *z)
{
    sources.push_back(z);
    indexed = false;
}

Sounds::Found Sounds::Find(const std::string &low)
{
    if (!indexed)
    {
        index.clear();
        for (const t4::Zone *z : sources)
            for (const t4::Asset &a : z->assets)
                if (a.type == T4_SOUND && a.node)
                {
                    t4::Ref r;
                    r.kind = t4::Ref::Struct;
                    r.node = a.node;
                    index.emplace(Lower(z->NameOf(r)), Found{z, a.node});   // emplace: the first zone's stays
                }
        indexed = true;
    }
    auto it = index.find(low);
    return it == index.end() ? Found{nullptr, nullptr} : it->second;
}

// an alias's sound, as a file under the mod's sound folder ("" if World at War streams it or has none)
std::string Sounds::FileOf(const t4::Zone &z, const t4::Node &alias)
{
    const t4::Ref sf = z.Get(&alias, "soundFile");
    if (sf.kind != t4::Ref::Struct || !sf.node)
        return "";
    if (sf.node->i("type") != 1)   // streamed from the disc: not in the zone
        return "";
    const t4::Ref u = z.Get(sf.node, "u");
    const t4::Ref ls = u.node ? z.Deref(z.Get(u.node, "loadSnd"), t4::TypeIndex("LoadedSound")) : t4::Ref{};
    if (ls.kind != t4::Ref::Struct || !ls.node)
        return "";
    std::string name = z.Str(ls.node, "name");
    if (!name.empty() && name[0] == ',')
        name.erase(0, 1);
    for (char &c : name)
        if (c == '\\')
            c = '/';
    const t4::Ref snd = z.Get(ls.node, "sound");
    const t4::Ref data = snd.node ? z.Get(snd.node, "data") : t4::Ref{};
    if (name.empty() || data.kind != t4::Ref::Data || !data.data || data.count < 12)
        return "";
    if (memcmp(data.data, "RIFF", 4) != 0 || memcmp(data.data + 8, "WAVE", 4) != 0)
    {
        // a few are xWMA ("XWMA"), which the mod sound bank can't decode
        notes.push_back("sound " + name + (memcmp(data.data + 8, "XWMA", 4) == 0 ? ": xWMA, not converted" : ": not a WAV file"));
        return "";
    }
    const std::string path = "waw/" + name;
    if (!fileIndex.count(path))
    {
        fileIndex[path] = files.size();
        files.push_back(File{path, data.data, data.count});
    }
    return path;
}

bool Sounds::Want(const std::string &name)
{
    std::string low = Lower(name);
    if (low.empty() || done.count(low))
        return index.count(low) > 0;
    done.insert(low);
    const Found f = Find(low);
    if (!f.n)
        return false;
    const t4::Zone &z = *f.z;
    Alias a;
    a.name = low;
    bool first = true;
    Each(z.Get(f.n, "head"), [&](const t4::Node *e) {
        const std::string file = FileOf(z, *e);
        if (!file.empty())
            a.files.push_back(file);
        if (!first)
            return;
        first = false;   // the list's first alias gives the numbers (snd_modbank keeps one set per alias)
        a.volMin = e->f("volMin");
        a.volMax = e->f("volMax");
        a.pitchMin = e->f("pitchMin");
        a.pitchMax = e->f("pitchMax");
        a.distMin = (int)e->f("distMin");
        a.distMax = (int)e->f("distMax");
        a.distReverbMax = (int)e->f("distReverbMax");
        a.loop = (e->i("flags") & 1) != 0;
        a.secondary = Lower(z.Str(e, "secondaryAliasName"));
    });
    if (a.files.empty())
    {
        notes.push_back("sound " + low + ": no sound in the zone (streamed)");
        return true;
    }
    // the Black Ops alias whose group, curves and limits it takes: a gun's shot, or its foley; the player's or the world's
    const bool plr = low.size() > 4 && low.compare(low.size() - 4, 4, "_plr") == 0;
    const bool fire = low.find("fire") != std::string::npos && low.find("dry") == std::string::npos;
    a.templateName = std::string(fire ? "wpn_m14_fire_" : "wpn_m14_raise_") + (plr ? "plr" : "npc");
    const std::string sec = a.secondary;
    aliases.push_back(a);
    if (!sec.empty() && !Want(sec))
        aliases.back().secondary.clear();   // World at War has none by that name: nothing to start with it
    return true;
}

std::string Sounds::AliasesText() const
{
    std::string s = "# World at War weapon sounds (converted from the player's own install)\n";
    char num[160];
    for (const Alias &a : aliases)
    {
        std::string files;
        for (const std::string &f : a.files)
            files += (files.empty() ? "" : "|") + f;
        bool secOk = false;
        for (const Alias &b : aliases)
            secOk |= !a.secondary.empty() && b.name == a.secondary;
        snprintf(num, sizeof(num), "%.3f\t%.3f\t%.3f\t%.3f\t%d\t%d\t%d\t%d", a.volMin, a.volMax, a.pitchMin, a.pitchMax,
                 a.distMin, a.distMax, a.distReverbMax, a.loop ? 1 : 0);
        s += a.name + "\t" + a.templateName + "\t" + files + "\t" + num + "\t" + (secOk ? a.secondary : "-") + "\n";
    }
    return s;
}
} // namespace waw
