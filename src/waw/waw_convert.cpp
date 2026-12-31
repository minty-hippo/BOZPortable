// BOZportable: World at War assets as Black Ops ones (waw_convert.h).
#include "waw_convert.h"
#include "waw_weapon.h"
#include "t4_rules.h"
#include <cctype>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace waw
{
namespace
{
// a field of a Black Ops struct: its index (for graph keys), or -1
int F5(int type, const char *field) { return t5::FieldIndex(type, field); }
uint32_t Key(int field, int elem = 0) { return (uint32_t)field << 16 | (uint32_t)elem; }

t5::WRef StrRef(const std::string &s)
{
    t5::WRef r;
    r.kind = t5::WRef::Str;
    r.str = s;
    return r;
}
t5::WRef DataRef(const uint8_t *b, size_t n)
{
    t5::WRef r;
    r.kind = t5::WRef::Data;
    r.data.assign(b, b + n);
    return r;
}
t5::WRef NodeRef(t5::WNode *n)
{
    t5::WRef r;
    r.kind = t5::WRef::Struct;
    r.node = n;
    return r;
}
// whether a World at War struct holds pointers (its embedded structs' included)
bool HasPointers(int type)
{
    static std::map<int, bool> memo;
    auto it = memo.find(type);
    if (it != memo.end())
        return it->second;
    memo[type] = false;
    const t4::T4Type &T = t4::TypeAt(type);
    bool p = false;
    for (int i = 0; i < T.fieldCount && !p; ++i)
    {
        const t4::T4Field &f = t4::FieldAt(T.firstField + i);
        p = f.ptr || f.ptrArray || (t4::TypeAt(f.type).kind && HasPointers(f.type));
    }
    return memo[type] = p;
}

// a World at War pointer's data as bytes (numbers, or a part read by hand)
bool T4Bytes(const t4::Ref &r0, std::vector<uint8_t> &out)
{
    t4::Ref r = r0;
    // structs of plain numbers (vertices, triangles, matrices, tree nodes): their bytes, one after another
    auto plain = [](const t4::Node *n) { return n && !HasPointers(n->type); };
    if (r.kind == t4::Ref::Struct && plain(r.node))
    {
        out.assign(r.node->data, r.node->data + r.node->T().size);
        return true;
    }
    if (r.kind == t4::Ref::List && r.list && !r.list->empty() && (*r.list)[0].kind == t4::Ref::Struct)
    {
        out.clear();
        for (const t4::Ref &e : *r.list)
        {
            if (e.kind != t4::Ref::Struct || !plain(e.node))
                return false;
            out.insert(out.end(), e.node->data, e.node->data + e.node->T().size);
        }
        return true;
    }
    if (r.kind == t4::Ref::List && r.list && r.list->size() == 1)
        r = (*r.list)[0];
    if (r.kind != t4::Ref::Data || !r.data)
        return false;
    const size_t n = (size_t)r.count * (r.type == 0xFFFF ? 1 : t4::TypeAt(r.type).size);
    out.assign(r.data, r.data + n);
    return true;
}

// copy the members two structs share by name (numbers and embedded structs; pointers are the converter's)
void CopyBytes(const uint8_t *src, int t4type, uint8_t *dst, int t5type)
{
    const t5::T4Type &B = t5::TypeAt(t5type);
    const t4::T4Type &A = t4::TypeAt(t4type);
    if (B.kind == 0 || A.kind == 0)
    {
        memcpy(dst, src, A.size < B.size ? A.size : B.size);
        return;
    }
    for (int i = 0; i < B.fieldCount; ++i)
    {
        const t5::T4Field &fb = t5::FieldAt(B.firstField + i);
        if (fb.ptr || fb.ptrArray)
            continue;
        const int ai = t4::FieldIndex(t4type, fb.name);
        if (ai < 0)
            continue;
        const t4::T4Field &fa = t4::FieldAt(A.firstField + ai);
        if (fa.ptr || fa.ptrArray)
            continue;
        const t4::T4Type &ta = t4::TypeAt(fa.type);
        const t5::T4Type &tb = t5::TypeAt(fb.type);
        if (!ta.size || !tb.size)
            continue;
        const uint32_t na = fa.isArray ? fa.fsize / ta.size : 1, nb = fb.isArray ? fb.fsize / tb.size : 1;
        const uint32_t n = na < nb ? na : nb;
        for (uint32_t e = 0; e < n; ++e)
        {
            const uint8_t *s = src + fa.off + e * ta.size;
            uint8_t *d = dst + fb.off + e * tb.size;
            if (ta.kind && tb.kind)
                CopyBytes(s, fa.type, d, fb.type);
            else if (!ta.kind && !tb.kind)
            {
                memset(d, 0, tb.size);
                memcpy(d, s, ta.size < tb.size ? ta.size : tb.size);
                if (ta.prim == 'S' && tb.size > ta.size && (s[ta.size - 1] & 0x80))
                    memset(d + ta.size, 0xFF, tb.size - ta.size);   // sign-extend
            }
        }
    }
}
// ---- vertices: World at War packs a normal as three bytes, (b - 127) / 127; Black Ops adds a scale in the fourth
// byte, chosen the way the engine's Vec3PackUnitVec does (universal/com_pack.cpp)
float Vec3Normalize(float *v)
{
    const float len = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (len != 0.0f)
        for (int i = 0; i < 3; ++i)
            v[i] /= len;
    return len;
}
uint32_t PackUnitVec(const float *unitVec)
{
    float n[3] = {unitVec[0], unitVec[1], unitVec[2]};
    Vec3Normalize(n);
    uint8_t t[4] = {0, 0, 0, 0};
    uint32_t out = 0;
    float bestDir = 3.4e38f, bestLen = 3.4e38f;
    do
    {
        const double enc = 32385.0 / ((double)t[3] + 192.0);
        for (int i = 0; i < 3; ++i)
            t[i] = (uint8_t)(int)(n[i] * enc + 127.5);
        const double dec = ((double)t[3] + 192.0) / 32385.0;
        float d[3];
        for (int i = 0; i < 3; ++i)
            d[i] = (float)(((double)t[i] - 127.0) * dec);
        const float lenError = fabsf((float)(Vec3Normalize(d) - 1.0));
        if (lenError < 0.001f)
        {
            const float dirError = fabsf(d[0] * n[0] + d[1] * n[1] + d[2] * n[2] - 1.0f);
            if (dirError < bestDir || (dirError == bestDir && lenError < bestLen))
            {
                bestDir = dirError;
                bestLen = lenError;
                memcpy(&out, t, 4);
                if (lenError + dirError == 0.0f)
                    return out;
            }
        }
        ++t[3];
    } while (t[3]);
    return out;
}
uint32_t RepackUnitVec(uint32_t t4)
{
    uint8_t b[4];
    memcpy(b, &t4, 4);
    const float v[3] = {(b[0] - 127.0f) / 127.0f, (b[1] - 127.0f) / 127.0f, (b[2] - 127.0f) / 127.0f};
    return PackUnitVec(v);
}
// GfxPackedVertex: xyz, binormal sign (World at War's is +-2, Black Ops' +-1), colour, texture coords, normal, tangent
void ConvertVertices(std::vector<uint8_t> &v)
{
    for (size_t at = 0; at + 32 <= v.size(); at += 32)
    {
        float sign;
        memcpy(&sign, &v[at + 12], 4);
        sign = sign < 0 ? -1.0f : 1.0f;
        memcpy(&v[at + 12], &sign, 4);
        for (size_t o : {24, 28})
        {
            uint32_t p;
            memcpy(&p, &v[at + o], 4);
            p = RepackUnitVec(p);
            memcpy(&v[at + o], &p, 4);
        }
    }
}
} // namespace

bool Same(const std::string &a, const char *b);
void Converter::AddSource(const t4::Zone *z) { sources.push_back(z); }

// asset names compare without case (World at War's weapons name "viewmodel_m1garand_ADS_up", its zone "..._ads_up")
bool Same(const std::string &a, const char *b)
{
    size_t i = 0;
    for (; i < a.size() && b[i]; ++i)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i]))
            return false;
    return i == a.size() && !b[i];
}

uint16_t Converter::String(const std::string &s)
{
    if (s.empty())
        return 0;
    auto it = stringIndex.find(s);
    if (it != stringIndex.end())
        return it->second;
    const uint16_t i = (uint16_t)strings.size();
    strings.push_back(s);
    stringIndex[s] = i;
    return i;
}

t5::WNode *Converter::New(const char *type, size_t bytes)
{
    pool.emplace_back();
    t5::WNode *n = &pool.back();
    n->type = (uint16_t)t5::TypeIndex(type);
    n->bytes.assign(bytes ? bytes : t5::TypeAt(n->type).size, 0);
    return n;
}

Converter::Found Converter::Find(int t4type, const std::string &name)
{
    for (const t4::Zone *z : sources)
        for (const auto &a : z->assets)
        {
            if (a.type != t4type || !a.node)
                continue;
            t4::Ref r;
            r.kind = t4::Ref::Struct;
            r.node = a.node;
            if (Same(name, z->NameOf(r)))
                return Found{z, a.node};
        }
    return Found{nullptr, nullptr};
}

int Converter::Add(int t5type, t5::WNode *n, const std::string &name)
{
    const int i = (int)assets.size();
    assets.push_back(t5::WAsset{t5type, NodeRef(n)});
    made[{t5type, name}] = i;
    return i;
}

void Converter::CopySame(const t4::Node &from, t5::WNode &to, uint32_t toBase, int toType)
{
    CopyBytes(from.data, from.type, to.bytes.data() + toBase, toType);
}

int Converter::Stub(int t5type, const std::string &name)
{
    auto it = made.find({t5type, "," + name});
    if (it != made.end())
        return it->second;
    static const std::map<int, const char *> structOf = {{T5_TECHSET, "MaterialTechniqueSet"}, {T5_FX, "FxEffectDef"},
        {T5_MATERIAL, "Material"}, {T5_IMAGE, "GfxImage"}, {T5_XMODEL, "XModel"}, {T5_XANIM, "XAnimParts"},
        {T5_PHYSPRESET, "PhysPreset"}};
    t5::WNode *n = New(structOf.at(t5type));
    // the name: a material's is in its info
    const int nameField = F5(n->type, t5type == T5_MATERIAL ? "info" : "name");
    if (t5type == T5_MATERIAL)
    {
        t5::WNode *info = New("MaterialInfo", 1);
        info->bytes.clear();
        info->kids.emplace_back(Key(F5(info->type, "name")), StrRef("," + name));
        n->kids.emplace_back(Key(nameField), NodeRef(info));
    }
    else
        n->kids.emplace_back(Key(nameField), StrRef("," + name));
    return Add(t5type, n, "," + name);
}

// ---- animations: the same parts in both games; script strings and the newer members aside
int Converter::Anim(const std::string &name)
{
    auto it = made.find({T5_XANIM, name});
    if (it != made.end())
        return it->second;
    const Found f = Find(T4_XANIM, name);
    if (!f.n)
    {
        notes.push_back("no animation " + name);
        return -1;
    }
    const t4::Zone &z = *f.z;
    const t4::Node &a = *f.n;
    t5::WNode *n = New("XAnimParts");
    CopySame(a, *n, 0, n->type);
    const int T = n->type;
    n->kids.emplace_back(Key(F5(T, "name")), StrRef(name));
    // bone names: script strings (World at War's indices to its zone's list; ours to the zone being built)
    std::vector<uint8_t> b;
    if (T4Bytes(z.Get(&a, "names"), b))
    {
        for (size_t i = 0; i + 1 < b.size(); i += 2)
        {
            uint16_t s;
            memcpy(&s, &b[i], 2);
            s = String(s < z.scriptStrings.size() ? z.scriptStrings[s] : "");
            memcpy(&b[i], &s, 2);
        }
        n->kids.emplace_back(Key(F5(T, "names")), DataRef(b.data(), b.size()));
    }
    // notetracks
    {
        t4::Ref nt = z.Get(&a, "notify");
        if (nt.kind == t4::Ref::Struct || nt.kind == t4::Ref::List)
        {
            t5::WRef list;
            list.kind = t5::WRef::List;
            auto one = [&](const t4::Node *src) {
                t5::WNode *w = New("XAnimNotifyInfo");
                CopySame(*src, *w, 0, w->type);
                const std::string nn = (size_t)src->i("name") < z.scriptStrings.size() ? z.scriptStrings[src->i("name")] : "";
                if (!nn.empty())
                    soundNames.insert(nn);   // a notetrack may name a sound alias (the converter keeps those it finds)
                const uint16_t s = String(nn);
                memcpy(w->bytes.data() + t5::FieldAt(t5::TypeAt(w->type).firstField + F5(w->type, "name")).off, &s, 2);
                list.list.push_back(NodeRef(w));
            };
            if (nt.kind == t4::Ref::Struct)
                one(nt.node);
            else
                for (const t4::Ref &e : *nt.list)
                    if (e.kind == t4::Ref::Struct)
                        one(e.node);
            n->kids.emplace_back(Key(F5(T, "notify")), list.list.size() == 1 ? list.list[0] : list);
        }
    }
    // the delta (root motion) parts: read by hand in both games, the same bytes
    {
        t4::Ref dp = z.Get(&a, "deltaPart");
        if (dp.kind == t4::Ref::List && dp.list && dp.list->size() == 1)
            dp = (*dp.list)[0];
        if (dp.kind == t4::Ref::Struct)
        {
            t5::WNode *w = New("XAnimDeltaPart");
            for (const char *part : {"trans", "quat"})
                if (T4Bytes(z.Get(dp.node, part), b))
                    w->kids.emplace_back(Key(F5(w->type, part)), DataRef(b.data(), b.size()));
            n->kids.emplace_back(Key(F5(T, "deltaPart")), NodeRef(w));
        }
    }
    for (const char *d : {"dataByte", "dataShort", "dataInt", "randomDataShort", "randomDataByte", "randomDataInt"})
        if (T4Bytes(z.Get(&a, d), b))
            n->kids.emplace_back(Key(F5(T, d)), DataRef(b.data(), b.size()));
    // frame indices: a union, 8- or 16-bit by frame count
    {
        const t4::Ref *ix = a.kid("indices");
        if (ix && ix->kind == t4::Ref::Struct)
        {
            t5::WNode *w = New("XAnimIndices", 1);
            w->bytes.clear();   // embedded
            for (const char *m : {"_1", "_2"})
                if (T4Bytes(z.Get(ix->node, m), b))
                    w->kids.emplace_back(Key(F5(w->type, m)), DataRef(b.data(), b.size()));
            n->kids.emplace_back(Key(F5(T, "indices")), NodeRef(w));
        }
    }
    return Add(T5_XANIM, n, name);
}

bool Converter::CopyData(const t4::Zone &z, const t4::Node &from, const char *f4, t5::WNode &to, const char *f5, int elem)
{
    std::vector<uint8_t> b;
    const t4::Ref got = z.Get(&from, f4, elem);
    if (!T4Bytes(got, b))
        return false;
    // a shared array (named, not repeated, in World at War's zone) resolves to its first element: the rest follow it
    const int fi = t4::FieldIndex(from.type, f4);
    const t4::Rule *rule = fi >= 0 ? t4::RuleFor(from.type, fi) : nullptr;
    if (rule && rule->count && got.kind == t4::Ref::Struct && got.node)
    {
        const size_t want = (size_t)rule->count(from) * got.node->T().size;
        if (want > b.size())
            b.assign(got.node->data, got.node->data + want);
    }
    to.kids.emplace_back(Key(F5(to.type, f5), elem), DataRef(b.data(), b.size()));
    return true;
}

// World at War's techsets -> the Black Ops ones its materials become (the "hero" variants: viewmodels and weapons)
const char *T5Techset(const std::string &t4)
{
    static const std::map<std::string, const char *> m = {
        {"mc_l_sm_r0c0s0", "mc_l_sm_r0c0s0_hero"}, {"mc_l_sm_b0c0s0", "mc_l_sm_b0c0s0"}, {"mc_l_sm_r0c0", "mc_l_sm_r0c0_hero"},
        {"mc_l_sm_b0c0", "mc_l_sm_b0c0"}, {"2d", "2d"}, {"mc_l_sm_r0c0n0s0", "mc_l_sm_r0c0n0s0_hero"},
        {"mc_l_sm_b0c0n0s0", "mc_l_sm_b0c0n0s0_hero"}, {"mc_l_sm_t0c0", "mc_l_sm_t0c0"}, {"mc_l_sm_t0c0s0", "mc_l_sm_t0c0n0s0"},
        {"mc_l_sm_r0c0s0_nocast", "mc_l_sm_r0c0s0_hero"}, {"mc_l_sm_r0c0d0n0s0", "mc_l_sm_r0c0d0n0s0x0"},
        {"mc_l_sm_r0c0d0n0", "mc_l_sm_r0c0n0s0_hero"}, {"mc_l_sm_r0c0s0_clothcharr", "mc_l_sm_r0c0s0_hero"}};
    auto it = m.find(t4);
    return it == m.end() ? nullptr : it->second;
}

int Converter::Material(const std::string &name, const t4::Zone *zp, const t4::Node *mp)
{
    auto it = made.find({T5_MATERIAL, name});
    if (it != made.end())
        return it->second;
    if (!mp)
    {
        const Found f = Find(T4_MATERIAL, name);
        zp = f.z;
        mp = f.n;
    }
    // World at War's models and weapons hold their materials inline
    for (size_t si = 0; !mp && si < sources.size(); ++si)
        sources[si]->ForEachNode(t4::TypeIndex("Material"), [&](const t4::Node *n) {
            t4::Ref r;
            r.kind = t4::Ref::Struct;
            r.node = const_cast<t4::Node *>(n);
            if (!mp && n->kid("techniqueSet") && Same(name, sources[si]->NameOf(r)))   // (not a reference-only copy)
            {
                zp = sources[si];
                mp = n;
            }
        });
    if (!mp || !materialTemplate)
        return Stub(T5_MATERIAL, name);   // the game's own (or none: the game shows its default)
    const t4::Zone &z = *zp;
    const t4::Node &m = *mp;
    const t4::Ref *tk = m.kid("techniqueSet");
    const char *t4tech = tk ? z.NameOf(z.Deref(*tk, t4::TypeIndex("MaterialTechniqueSet"))) : "";
    const char *t5tech = T5Techset(t4tech);
    MaterialTemplate tm;
    if (!t5tech && *t4tech && materialTemplate(t4tech, name, tm))
        t5tech = t4tech;   // a techset Black Ops has by the same name (effects)
    else if (!t5tech || !materialTemplate(t5tech, name, tm))
    {
        notes.push_back("material " + name + ": no Black Ops techset for " + t4tech +
                        (tk ? " (pointer " + std::to_string(tk->kind) + ":" + std::to_string(tk->alias) + ")" : " (no pointer)"));
        if (!(t5tech = T5Techset("mc_l_sm_r0c0s0")) || !materialTemplate(t5tech, name, tm))
            return Stub(T5_MATERIAL, name);
    }
    // World at War's textures and constants, by name hash (the same names and hash in both games)
    std::map<uint32_t, const t4::Node *> texOf;
    std::map<uint32_t, const uint8_t *> constOf;
    {
        auto each = [&](const char *field, const std::function<void(const t4::Node *)> &fn) {
            t4::Ref r = z.Get(&m, field);
            if (r.kind == t4::Ref::Struct)
                fn(r.node);
            else if (r.kind == t4::Ref::List)
                for (const t4::Ref &e : *r.list)
                    if (e.kind == t4::Ref::Struct)
                        fn(e.node);
        };
        each("textureTable", [&](const t4::Node *t) { texOf[(uint32_t)t->i("nameHash")] = t; });
        each("constantTable", [&](const t4::Node *c) { constOf[(uint32_t)c->i("nameHash")] = c->data; });
    }
    // what it names first: its images
    std::vector<int> imgs;
    for (const MaterialTemplate::Texture &t : tm.textures)
    {
        uint32_t hash;
        memcpy(&hash, t.def.data(), 4);
        auto ti = texOf.find(hash);
        int idx = -1;
        if (ti != texOf.end())
        {
            const t4::Ref *u = ti->second->kid("u");
            t4::Ref im = u && u->node ? z.Get(u->node, "image") : t4::Ref{};
            if (im.kind == t4::Ref::Struct)
                idx = Image(z, *im.node);
        }
        if (idx < 0 && !t.image.empty())
            idx = Stub(T5_IMAGE, t.image[0] == ',' ? t.image.substr(1) : t.image);   // the techset's default (the game's)
        imgs.push_back(idx);
    }
    const int tech = Stub(T5_TECHSET, t5tech);

    t5::WNode *n = New("Material");
    const int T = n->type;
    CopySame(m, *n, 0, T);   // info (name, flags, sort key, surface types), counts
    auto off = [&](const char *f) { return t5::FieldAt(t5::TypeAt(T).firstField + F5(T, f)).off; };
    // the techset's: state bits for each technique, the state table, flags
    memcpy(&n->bytes[off("stateBitsEntry")], &tm.material[off("stateBitsEntry")], off("localTechniqueSet") - off("stateBitsEntry"));
    n->bytes[off("textureCount")] = (uint8_t)tm.textures.size();
    n->bytes[off("constantCount")] = (uint8_t)(tm.constants.size() / 32);
    n->bytes[off("stateBitsCount")] = (uint8_t)(tm.stateBits.size() / 8);
    {
        t5::WNode *info = New("MaterialInfo", 1);
        info->bytes.clear();
        info->kids.emplace_back(Key(F5(info->type, "name")), StrRef(name));
        n->kids.emplace_back(Key(F5(T, "info")), NodeRef(info));
    }
    {
        t5::WRef r;
        r.kind = t5::WRef::Asset;
        r.asset = tech;
        n->kids.emplace_back(Key(F5(T, "localTechniqueSet")), r);
    }
    if (!tm.textures.empty())
    {
        t5::WRef list;
        list.kind = t5::WRef::List;
        for (size_t i = 0; i < tm.textures.size(); ++i)
        {
            t5::WNode *d = New("MaterialTextureDef");
            memcpy(d->bytes.data(), tm.textures[i].def.data(), d->bytes.size() < tm.textures[i].def.size() ? d->bytes.size() : tm.textures[i].def.size());
            uint32_t hash;
            memcpy(&hash, d->bytes.data(), 4);
            auto ti = texOf.find(hash);
            if (ti != texOf.end())
                d->bytes[6] = ti->second->data[6];   // World at War's sampler (filter, mips, clamp)
            if (imgs[i] >= 0)
            {
                t5::WNode *u = New("MaterialTextureDefInfo", 1);
                u->bytes.clear();
                t5::WRef r;
                r.kind = t5::WRef::Asset;
                r.asset = imgs[i];
                u->kids.emplace_back(Key(F5(u->type, "image")), r);
                d->kids.emplace_back(Key(F5(d->type, "u")), NodeRef(u));
            }
            list.list.push_back(NodeRef(d));
        }
        n->kids.emplace_back(Key(F5(T, "textureTable")), list.list.size() == 1 ? list.list[0] : list);
    }
    if (!tm.constants.empty())
    {
        std::vector<uint8_t> c = tm.constants;
        for (size_t i = 0; i + 32 <= c.size(); i += 32)
        {
            uint32_t hash;
            memcpy(&hash, &c[i], 4);
            auto ci = constOf.find(hash);
            if (ci != constOf.end())
                memcpy(&c[i + 16], ci->second + 16, 16);   // World at War's value
        }
        n->kids.emplace_back(Key(F5(T, "localConstantTable")), DataRef(c.data(), c.size()));
    }
    if (!tm.stateBits.empty())
        n->kids.emplace_back(Key(F5(T, "stateBitsTable")), DataRef(tm.stateBits.data(), tm.stateBits.size()));
    return Add(T5_MATERIAL, n, name);
}

// ---- images: the zone holds each as a name and size; its pixels stream from the mod's images folder (an .iwi the
// caller writes), as OpenAssetTools' zone does
int Converter::Image(const t4::Zone &z, const t4::Node &im)
{
    t4::Ref self;
    self.kind = t4::Ref::Struct;
    self.node = const_cast<t4::Node *>(&im);
    const std::string name = z.NameOf(self);
    if (name.empty())
        return -1;
    if (name[0] == '$')
        return Stub(T5_IMAGE, name);   // the engine's own ($white, $identitynormalmap...)
    auto it = made.find({T5_IMAGE, name});
    if (it != made.end())
        return it->second;
    t5::WNode *n = New("GfxImage");
    const int T = n->type;
    CopySame(im, *n, 0, T);   // width, height, depth, picmip flags
    auto off = [&](const char *f) { return t5::FieldAt(t5::TypeAt(T).firstField + F5(T, f)).off; };
    n->bytes[off("mapType")] = 0;
    n->bytes[off("semantic")] = 0;
    n->bytes[off("category")] = 0;
    n->bytes[off("delayLoadPixels")] = 1;
    n->kids.emplace_back(Key(F5(T, "name")), StrRef(name));
    {
        // an empty load definition: no pixels in the zone
        t5::WNode *tex = New("GfxTexture", 1);
        tex->bytes.clear();
        t5::WNode *ld = New("GfxImageLoadDef");
        ld->bytes.resize(t5::FieldAt(t5::TypeAt(ld->type).firstField + F5(ld->type, "data")).off);
        tex->kids.emplace_back(Key(F5(tex->type, "loadDef")), NodeRef(ld));
        n->kids.emplace_back(Key(F5(T, "texture")), NodeRef(tex));
    }
    images.push_back(ImageFile{name, &z, &im});
    return Add(T5_IMAGE, n, name);
}

// ---- models: the same vertex and triangle data; Black Ops adds a fifth part-bits word, tension data and collmaps
t5::WNode *Converter::Surface(const t4::Zone &z, const t4::Node &s)
{
    t5::WNode *w = New("XSurface");
    CopySame(s, *w, 0, w->type);
    const int T = w->type;
    auto set8 = [&](const char *f5, int64_t v) { w->bytes[t5::FieldAt(t5::TypeAt(T).firstField + F5(T, f5)).off] = (uint8_t)v; };
    set8("vertListCount", s.i("vertListCount"));
    {
        // World at War's layout names the surface's two base indices the other way round
        auto off = [&](const char *f5) { return t5::FieldAt(t5::TypeAt(T).firstField + F5(T, f5)).off; };
        const uint16_t tri = (uint16_t)s.i("baseVertIndex"), vert = (uint16_t)s.i("baseTriIndex");
        memcpy(w->bytes.data() + off("baseTriIndex"), &tri, 2);
        memcpy(w->bytes.data() + off("baseVertIndex"), &vert, 2);
        w->bytes[off("tileMode")] = 0;
        const uint16_t flags = s.i("deformed") ? 0x82 : 0;
        memcpy(w->bytes.data() + off("flags"), &flags, 2);
    }
    // vertex info: counts and blend weights (Black Ops' tension data stays out: no cloth)
    {
        const t4::Ref *vi = s.kid("vertInfo");
        t5::WNode *v = New("XSurfaceVertexInfo", 1);
        v->bytes.clear();
        if (vi && vi->kind == t4::Ref::Struct)
            CopyData(z, *vi->node, "vertsBlend", *v, "vertsBlend");
        w->kids.emplace_back(Key(F5(T, "vertInfo")), NodeRef(v));
    }
    if (CopyData(z, s, "verts0", *w, "verts0"))
        ConvertVertices(w->kids.back().second.data);
    // rigid vertex lists, each with its collision tree
    {
        t4::Ref vl = z.Get(&s, "vertList");
        t5::WRef list;
        list.kind = t5::WRef::List;
        auto one = [&](const t4::Node *src) {
            t5::WNode *e = New("XRigidVertList");
            CopySame(*src, *e, 0, e->type);
            t4::Ref ct = z.Get(src, "collisionTree");
            if (ct.kind == t4::Ref::List && ct.list && ct.list->size() == 1)
                ct = (*ct.list)[0];
            if (ct.kind == t4::Ref::Struct)
            {
                t5::WNode *c = New("XSurfaceCollisionTree");
                CopySame(*ct.node, *c, 0, c->type);
                CopyData(z, *ct.node, "nodes", *c, "nodes");
                CopyData(z, *ct.node, "leafs", *c, "leafs");
                e->kids.emplace_back(Key(F5(e->type, "collisionTree")), NodeRef(c));
            }
            list.list.push_back(NodeRef(e));
        };
        if (vl.kind == t4::Ref::Struct)
            one(vl.node);
        else if (vl.kind == t4::Ref::List)
            for (const t4::Ref &e : *vl.list)
                if (e.kind == t4::Ref::Struct)
                    one(e.node);
        if (!list.list.empty())
            w->kids.emplace_back(Key(F5(T, "vertList")), list.list.size() == 1 ? list.list[0] : list);
    }
    CopyData(z, s, "triIndices", *w, "triIndices");
    return w;
}

int Converter::Model(const std::string &name)
{
    auto it = made.find({T5_XMODEL, name});
    if (it != made.end())
        return it->second;
    const Found f = Find(T4_XMODEL, name);
    if (!f.n)
    {
        notes.push_back("no model " + name);
        return -1;
    }
    const t4::Zone &z = *f.z;
    const t4::Node &m = *f.n;
    t5::WNode *n = New("XModel");
    CopySame(m, *n, 0, n->type);
    const int T = n->type;
    // what it names comes first in the zone: its materials
    std::vector<int> mats;
    {
        t4::Ref mh = z.Get(&m, "materialHandles");
        auto addMat = [&](const t4::Ref &e) {
            const char *mn = z.NameOf(e);
            t4::Ref d = z.Deref(e, t4::TypeIndex("Material"));
            mats.push_back(*mn ? Material(mn, &z, d.kind == t4::Ref::Struct ? d.node : nullptr) : -1);
        };
        if (mh.kind == t4::Ref::List)
            for (const t4::Ref &e : *mh.list)
                addMat(e);
        else if (mh.kind != t4::Ref::None)
            addMat(mh);
    }
    n->kids.emplace_back(Key(F5(T, "name")), StrRef(name));
    // bones: names (script strings), parents, rest pose, classification, base matrices, bounds
    std::vector<uint8_t> b;
    if (T4Bytes(z.Get(&m, "boneNames"), b))
    {
        for (size_t i = 0; i + 1 < b.size(); i += 2)
        {
            uint16_t s;
            memcpy(&s, &b[i], 2);
            s = String(s < z.scriptStrings.size() ? z.scriptStrings[s] : "");
            memcpy(&b[i], &s, 2);
        }
        n->kids.emplace_back(Key(F5(T, "localBoneNames")), DataRef(b.data(), b.size()));
    }
    CopyData(z, m, "parentList", *n, "localParentList");
    CopyData(z, m, "quats", *n, "localQuats");
    CopyData(z, m, "trans", *n, "localTrans");
    CopyData(z, m, "partClassification", *n, "partClassification");
    CopyData(z, m, "baseMat", *n, "baseMat");
    // surfaces
    {
        t4::Ref sf = z.Get(&m, "surfs");
        t5::WRef list;
        list.kind = t5::WRef::List;
        if (sf.kind == t4::Ref::Struct)
            list.list.push_back(NodeRef(Surface(z, *sf.node)));
        else if (sf.kind == t4::Ref::List)
            for (const t4::Ref &e : *sf.list)
                if (e.kind == t4::Ref::Struct)
                    list.list.push_back(NodeRef(Surface(z, *e.node)));
        if (!list.list.empty())
            n->kids.emplace_back(Key(F5(T, "surfs")), list.list.size() == 1 ? list.list[0] : list);
    }
    {
        t5::WRef list;
        list.kind = t5::WRef::List;
        for (int i : mats)
        {
            t5::WRef r;
            if (i >= 0)
            {
                r.kind = t5::WRef::Asset;
                r.asset = i;
            }
            list.list.push_back(r);
        }
        if (!list.list.empty())
            n->kids.emplace_back(Key(F5(T, "materialHandles")), list);
    }
    // collision surfaces, each with its triangles
    {
        t4::Ref cs = z.Get(&m, "collSurfs");
        t5::WRef list;
        list.kind = t5::WRef::List;
        auto one = [&](const t4::Node *src) {
            t5::WNode *e = New("XModelCollSurf_s");
            CopySame(*src, *e, 0, e->type);
            CopyData(z, *src, "collTris", *e, "collTris");
            list.list.push_back(NodeRef(e));
        };
        if (cs.kind == t4::Ref::Struct)
            one(cs.node);
        else if (cs.kind == t4::Ref::List)
            for (const t4::Ref &e : *cs.list)
                if (e.kind == t4::Ref::Struct)
                    one(e.node);
        if (!list.list.empty())
            n->kids.emplace_back(Key(F5(T, "collSurfs")), list.list.size() == 1 ? list.list[0] : list);
    }
    // bone bounds: Black Ops' have a collmap index after them (none)
    {
        t4::Ref bi = z.Get(&m, "boneInfo");
        t5::WRef list;
        list.kind = t5::WRef::List;
        auto one = [&](const t4::Node *src) {
            t5::WNode *e = New("XBoneInfo");
            CopySame(*src, *e, 0, e->type);
            list.list.push_back(NodeRef(e));
        };
        if (bi.kind == t4::Ref::Struct)
            one(bi.node);
        else if (bi.kind == t4::Ref::List)
            for (const t4::Ref &e : *bi.list)
                if (e.kind == t4::Ref::Struct)
                    one(e.node);
        if (!list.list.empty())
            n->kids.emplace_back(Key(F5(T, "localBoneInfo")), list.list.size() == 1 ? list.list[0] : list);
    }
    Bounds(*n);
    return Add(T5_XMODEL, n, name);
}

// ---- bounds: World at War's zones leave the model's and its bones' bounds empty; work them out from the vertices
namespace
{
struct Mat { float q[4], t[3], w; };
void ToBone(const Mat &m, const float *v, float *o)
{
    // into the bone's space: the inverse of its base rotation, about its base position
    const float p[3] = {v[0] - m.t[0], v[1] - m.t[1], v[2] - m.t[2]};
    const float x = -m.q[0], y = -m.q[1], z = -m.q[2], w = m.q[3];
    const float n = x * x + y * y + z * z + w * w;
    const float s = n > 0 ? 2.0f / n : 0.0f;
    const float xx = x * x * s, yy = y * y * s, zz = z * z * s, xy = x * y * s, xz = x * z * s, yz = y * z * s;
    const float wx = w * x * s, wy = w * y * s, wz = w * z * s;
    o[0] = (1 - yy - zz) * p[0] + (xy - wz) * p[1] + (xz + wy) * p[2];
    o[1] = (xy + wz) * p[0] + (1 - xx - zz) * p[1] + (yz - wx) * p[2];
    o[2] = (xz - wy) * p[0] + (yz + wx) * p[1] + (1 - xx - yy) * p[2];
}
} // namespace

void Converter::Bounds(t5::WNode &m)
{
    const int T = m.type;
    auto field = [&](int type, const char *f) -> const t5::T4Field & { return t5::FieldAt(t5::TypeAt(type).firstField + F5(type, f)); };
    auto kidOf = [&](t5::WNode &n, const char *f, int e = 0) { return n.kid(Key(F5(n.type, f), e)); };
    const int numBones = m.bytes[field(T, "numBones").off];
    const int numRoot = m.bytes[field(T, "numRootBones").off];
    // each bone's base pose (root bones: identity)
    std::vector<Mat> mats(numBones);
    for (int b = 0; b < numBones; ++b)
        mats[b] = Mat{{0, 0, 0, 1}, {0, 0, 0}, 2};
    if (const t5::WRef *bm = kidOf(m, "baseMat"))
        for (int b = 0; b < numBones && (size_t)(b + 1) * 32 <= bm->data.size(); ++b)
            memcpy(&mats[b], &bm->data[(size_t)b * 32], 32);
    (void)numRoot;
    std::vector<float> lo((size_t)numBones * 3, 1e30f), hi((size_t)numBones * 3, -1e30f);
    std::vector<std::vector<float>> pts(numBones);
    float mins[3] = {1e30f, 1e30f, 1e30f}, maxs[3] = {-1e30f, -1e30f, -1e30f}, radius2 = 0;
    auto addVert = [&](int bone, const float *v) {
        for (int i = 0; i < 3; ++i)
        {
            mins[i] = v[i] < mins[i] ? v[i] : mins[i];
            maxs[i] = v[i] > maxs[i] ? v[i] : maxs[i];
        }
        const float r2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
        radius2 = r2 > radius2 ? r2 : radius2;
        if (bone < 0 || bone >= numBones)
            return;
        float l[3];
        ToBone(mats[bone], v, l);
        pts[bone].insert(pts[bone].end(), l, l + 3);
    };
    const t5::WRef *sf = kidOf(m, "surfs");
    std::vector<t5::WNode *> surfs;
    if (sf && sf->kind == t5::WRef::Struct)
        surfs.push_back(sf->node);
    else if (sf)
        for (const t5::WRef &e : sf->list)
            surfs.push_back(e.node);
    const int ST = t5::TypeIndex("XSurface");
    for (t5::WNode *s : surfs)
    {
        const t5::WRef *vr = kidOf(*s, "verts0");
        if (!vr)
            continue;
        const size_t nv = vr->data.size() / 32;
        auto pos = [&](size_t i) { return (const float *)&vr->data[i * 32]; };
        size_t at = 0;
        const t5::WRef *vl = kidOf(*s, "vertList");
        if (s->bytes[field(ST, "vertListCount").off] && vl)
        {
            std::vector<t5::WNode *> lists;
            if (vl->kind == t5::WRef::Struct)
                lists.push_back(vl->node);
            else
                for (const t5::WRef &e : vl->list)
                    lists.push_back(e.node);
            const int LT = t5::TypeIndex("XRigidVertList");
            for (t5::WNode *l : lists)
            {
                uint16_t boneOffset, vertCount;
                memcpy(&boneOffset, &l->bytes[field(LT, "boneOffset").off], 2);
                memcpy(&vertCount, &l->bytes[field(LT, "vertCount").off], 2);
                for (uint16_t k = 0; k < vertCount && at < nv; ++k)
                    addVert(boneOffset / 64, pos(at++));
            }
        }
        else
        {
            // blended vertices: by the first bone each names (vertCount[k] vertices with k + 1 bones)
            const t5::WRef *vi = kidOf(*s, "vertInfo");
            const t5::WRef *blend = vi && vi->node ? vi->node->kid(Key(F5(vi->node->type, "vertsBlend"))) : nullptr;
            size_t b = 0;
            for (int k = 0; k < 4; ++k)
            {
                uint16_t count;
                memcpy(&count, &s->bytes[field(ST, "vertInfo").off + 2 * k], 2);
                for (uint16_t j = 0; j < count && at < nv; ++j)
                {
                    uint16_t bone = 0;
                    if (blend && (b + 1) * 2 <= blend->data.size())
                        memcpy(&bone, &blend->data[b * 2], 2);
                    addVert(bone / 64, pos(at++));
                    b += 1 + 2 * k;
                }
            }
        }
    }
    if (mins[0] <= maxs[0])
    {
        memcpy(&m.bytes[field(T, "mins").off], mins, 12);
        memcpy(&m.bytes[field(T, "maxs").off], maxs, 12);
        const float r = sqrtf(radius2);
        memcpy(&m.bytes[field(T, "radius").off], &r, 4);
    }
    memset(&m.bytes[field(T, "memUsage").off], 0, 4);
    // levels of detail it does not have: no distance; and no lod numbers (Black Ops sets them as it loads)
    {
        const t5::T4Field &li = field(T, "lodInfo");
        const int LT = t5::TypeIndex("XModelLodInfo");
        const uint32_t es = t5::TypeAt(LT).size;
        uint16_t numLods;
        memcpy(&numLods, &m.bytes[field(T, "numLods").off], 2);
        for (uint32_t i = 0; i < 4; ++i)
        {
            uint8_t *e = &m.bytes[li.off + i * es];
            e[field(LT, "lod").off] = 0;
            if (i >= numLods)
                memset(e + field(LT, "dist").off, 0, 4);
        }
    }
    // texture streaming's per-surface volumes (the renderer reads one for every surface): "none worked out", as
    // OpenAssetTools writes them - an infinitely distant centre, an infinite radius
    {
        std::vector<uint8_t> hm(surfs.size() * 16, 0);
        const uint32_t negInf = 0xFF800000u, posInf = 0x7F800000u;
        for (size_t i = 0; i < surfs.size(); ++i)
        {
            for (int k = 0; k < 3; ++k)
                memcpy(&hm[i * 16 + 4 * k], &negInf, 4);
            memcpy(&hm[i * 16 + 12], &posInf, 4);
        }
        t5::WNode *si = New("XModelStreamInfo", 1);
        si->bytes.clear();
        si->kids.emplace_back(Key(F5(si->type, "highMipBounds")), DataRef(hm.data(), hm.size()));
        m.kids.emplace_back(Key(F5(T, "streamInfo")), NodeRef(si));
    }
    // each bone's: its vertices' box in its own space, the box's centre and the farthest vertex from it
    t5::WRef *bi = kidOf(m, "localBoneInfo");
    const int BT = t5::TypeIndex("XBoneInfo");
    for (int b = 0; b < numBones && bi; ++b)
    {
        t5::WNode *info = bi->kind == t5::WRef::Struct ? (b == 0 ? bi->node : nullptr) : (b < (int)bi->list.size() ? bi->list[b].node : nullptr);
        if (!info)
            continue;
        info->bytes[field(BT, "collmap").off] = 0xFF;   // none
        const std::vector<float> &p = pts[b];
        if (p.empty())
            continue;
        float l[3] = {0, 0, 0}, h[3] = {0, 0, 0};   // the box holds the bone's origin too
        for (size_t i = 0; i < p.size(); i += 3)
            for (int k = 0; k < 3; ++k)
            {
                l[k] = p[i + k] < l[k] ? p[i + k] : l[k];
                h[k] = p[i + k] > h[k] ? p[i + k] : h[k];
            }
        const float c[3] = {(l[0] + h[0]) / 2, (l[1] + h[1]) / 2, (l[2] + h[2]) / 2};
        float r2 = 0;
        for (size_t i = 0; i < p.size(); i += 3)
        {
            const float d = (p[i] - c[0]) * (p[i] - c[0]) + (p[i + 1] - c[1]) * (p[i + 1] - c[1]) + (p[i + 2] - c[2]) * (p[i + 2] - c[2]);
            r2 = d > r2 ? d : r2;
        }
        const float bounds[6] = {l[0], l[1], l[2], h[0], h[1], h[2]};
        memcpy(&info->bytes[field(BT, "bounds").off], bounds, 24);
        memcpy(&info->bytes[field(BT, "offset").off], c, 12);
        memcpy(&info->bytes[field(BT, "radiusSquared").off], &r2, 4);
    }
}

// ---- weapons: World at War's weapon as Black Ops' weapon file (waw_weapon.cpp), parsed the way the game parses one
// (its weaponDefFields) into a WeaponFullDef, which the zone holds as WeaponVariantDef and WeaponDef with their arrays
namespace
{
struct T5WeaponField { const char *key; uint32_t off; int type; };
#include "waw_t5_weapon_fields.inc"
// WeaponFullDef: the variant, the weapon, then the arrays they point at
enum : uint32_t
{
    FULL_DEF = 0xE4, FULL_ARRAYS = 0x8EC, FULL_GUNMODEL = 2284, FULL_XANIMS = 2348, FULL_HIDETAGS = 2612,
    FULL_NOTEKEYS = 2676, FULL_NOTEVALUES = 2716, FULL_WORLDMODEL = 2756, FULL_PARALLEL = 2820, FULL_PERPENDICULAR = 2944,
    FULL_LOCATION = 3068, FULL_SIZE = 3144
};
std::map<std::string, std::string> KeyValues(const std::string &file)
{
    std::map<std::string, std::string> kv;
    std::vector<std::string> parts;
    size_t at = 0;
    for (size_t n; (n = file.find('\\', at)) != std::string::npos; at = n + 1)
        parts.push_back(file.substr(at, n - at));
    parts.push_back(file.substr(at));
    for (size_t i = 1; i + 1 < parts.size(); i += 2)
        kv[parts[i]] = parts[i + 1];
    return kv;
}
// World at War's shared weapon sounds its zombie maps never had: Black Ops' own
const std::map<std::string, std::string> kGenericSounds = {{"weap_pickup", "wpn_weap_pickup_npc"},
    {"weap_pickup_plr", "wpn_weap_pickup_plr"}, {"ammo_pickup", "wpn_ammo_pickup_npc"}, {"ammo_pickup_plr", "wpn_ammo_pickup_plr"},
    {"weap_ammo_pickup", "wpn_ammo_pickup_npc"}, {"melee_swing_plr", "wpn_melee_whoosh_plr"},
    {"melee_swing_small_plr", "wpn_melee_whoosh_plr"}, {"weap_putaway_plr", "wpn_weap_putaway_plr"}};
} // namespace

std::string Converter::T4WeaponFor(const std::string &port)
{
    for (const t4::Zone *z : sources)
        for (const auto &a : z->assets)
            if (a.type == T4_WEAPON && a.node)
            {
                const std::string n = WeaponName(*z, a.node);
                if (Same(port, PortName(n).c_str()))
                    return n;
            }
    return "";
}

int Converter::Weapon(const std::string &t4name)
{
    const std::string port = PortName(t4name);
    auto it = made.find({T5_WEAPON, port});
    if (it != made.end())
        return it->second;
    const Found f = Find(T4_WEAPON, t4name);
    if (!f.n)
    {
        notes.push_back("no weapon " + t4name);
        return -1;
    }
    const t4::Zone &z = *f.z;
    const t4::Node &w = *f.n;
    // the weapon's class decides the Black Ops muzzle flash and shell eject it gets (World at War's effects are its own)
    WeaponFileOptions opt;
    opt.weaponName = [](const std::string &n) { return PortName(n); };
    std::map<std::string, std::string> kv = KeyValues(WeaponFile(z, &w, opt));
    {
        const std::string cls = kv["weapClass"];
        const int64_t pat = w.i("playerAnimType");   // World at War's: 2 pistol, 6 sniper
        const bool up = port.size() > 9 && port.compare(port.size() - 9, 9, "_upgraded") == 0;
        struct Flash { const char *base, *upgraded, *eject; };
        const Flash fl = pat == 2 ? Flash{"fx_pistol_flash_base", "fx_zombie_pistol_flash_base_ug", "fx_pistol"}
                       : cls == "spread" ? Flash{"fx_shotgun_flash_base", "fx_zombie_shotgun_flash_base_ug", "fx_shotgun"}
                       : cls == "mg" ? Flash{"fx_heavy_flash_base", "fx_zombie_heavy_flash_base_ug", "fx_saw"}
                       : cls == "smg" ? Flash{"fx_smg_flash_base", "fx_zombie_smg_flash_base_ug", "fx_pistol"}
                       : Flash{"fx_rifle2_flash_base", "fx_zombie_rifle2_flash_base_ug", "fx_saw"};
        for (auto &e : kv)
        {
            const std::string &k = e.first;
            std::string &v = e.second;
            if (v.empty())
                continue;
            if (k == "viewFlashEffect" || k == "worldFlashEffect")
                v = std::string("weapon/muzzleflashes/") + (up ? fl.upgraded : fl.base);
            else if (k == "viewShellEjectEffect" || k == "worldShellEjectEffect" || k == "viewLastShotEjectEffect" ||
                     k == "worldLastShotEjectEffect")
                v = std::string("weapon/shellejects/") + fl.eject;
            else if (k.size() > 6 && k.compare(k.size() - 6, 6, "Effect") == 0 && !(gameHas && gameHas(T5_FX, v)))
            {
                // World at War's projectile effects Black Ops has no copy of: its own rocket and grenade ones
                const bool rocket = kv["projTrailEffect"].find("rocket") != std::string::npos ||
                                    kv["weapClass"] == "rocketlauncher";
                std::string sub;
                if (v == "explosions/default_explosion")
                    sub = rocket ? "weapon/rocket/fx_rocket_xtreme_exp_default" : "explosions/fx_grenadeexp_default";
                else if (v.find("fx_trail_panzerfaust") != std::string::npos)
                    sub = "weapon/grenade/fx_trail_rpg";
                else if (v.find("fx_trail_rifle_grenade") != std::string::npos)
                    sub = "weapon/grenade/fx_trail_grenade";
                if (!sub.empty() && gameHas && gameHas(T5_FX, sub))
                    v = sub;
                else
                {
                    notes.push_back(port + ": dropped effect " + k + "=" + v);
                    v.clear();
                }
            }
            else if (k.find("Sound") != std::string::npos && kGenericSounds.count(v))
                v = kGenericSounds.at(v);
        }
        for (const char *k : {"knifeModel", "worldKnifeModel", "AdditionalMeleeModel"})
            kv.erase(k);
        // the sounds it names (and its notetracks' map: "notetrack alias notetrack alias ...")
        for (const auto &e : kv)
            if (!e.second.empty() && (e.first.find("Sound") != std::string::npos || e.first.find("sound") != std::string::npos))
            {
                size_t a = 0;
                while (a < e.second.size())
                {
                    size_t b = e.second.find_first_of(" \t", a);
                    if (b == std::string::npos)
                        b = e.second.size();
                    if (b > a)
                        soundNames.insert(e.second.substr(a, b - a));
                    a = b + 1;
                }
            }
    }
    // what it names, before it (models, animations, materials)
    auto asset = [&](int t5type, const std::string &v) -> int {
        if (v.empty())
            return -1;
        if (gameHas && gameHas(t5type, v))
            return Stub(t5type, v);
        const int i = t5type == T5_XMODEL ? Model(v) : t5type == T5_XANIM ? Anim(v) : t5type == T5_MATERIAL ? Material(v) : Stub(t5type, v);
        if (i < 0)
            notes.push_back(port + ": missing " + v);
        return i;
    };
    std::vector<uint8_t> full(FULL_SIZE, 0);
    std::map<uint32_t, t5::WRef> refs;   // the pointers, by offset in WeaponFullDef
    auto assetRef = [](int i) {
        t5::WRef r;
        if (i >= 0)
        {
            r.kind = t5::WRef::Asset;
            r.asset = i;
        }
        return r;
    };
    auto put32 = [&](uint32_t off, uint32_t v) { memcpy(&full[off], &v, 4); };
    auto put16 = [&](uint32_t off, uint16_t v) { memcpy(&full[off], &v, 2); };
    std::vector<std::string> bounce;
    for (const T5WeaponField &fd : kT5WeaponFields)
        if (fd.type == 0)
            refs[fd.off] = StrRef("");   // as the game's InitWeaponDef: every string "" until the file says otherwise
    for (const T5WeaponField &fd : kT5WeaponFields)
    {
        auto kvi = kv.find(fd.key);
        if (kvi == kv.end())
            continue;
        const std::string &v = kvi->second;
        switch (fd.type)
        {
        case 0: refs[fd.off] = StrRef(v); break;
        case 1: case 2: case 3:
        {
            const size_t cap = fd.type == 1 ? 1024 : fd.type == 2 ? 64 : 256;
            memcpy(&full[fd.off], v.c_str(), std::min(v.size(), cap - 1));
            break;
        }
        case 4: put32(fd.off, (uint32_t)atoi(v.c_str())); break;
        case 5: full[fd.off] = atoi(v.c_str()) != 0; break;
        case 6: put32(fd.off, atoi(v.c_str()) != 0); break;
        case 7: { const float x = (float)atof(v.c_str()); memcpy(&full[fd.off], &x, 4); break; }
        case 8: put32(fd.off, (uint32_t)(int)(atof(v.c_str()) * 1000.0)); break;
        case 9: if (!v.empty()) refs[fd.off] = assetRef(asset(T5_FX, v)); break;
        case 10: if (!v.empty()) refs[fd.off] = assetRef(asset(T5_XMODEL, v)); break;
        case 11: case 12: if (!v.empty()) refs[fd.off] = assetRef(asset(T5_MATERIAL, v)); break;
        case 13: if (!v.empty()) refs[fd.off] = assetRef(asset(T5_PHYSPRESET, v)); break;
        case 14: case 41: put16(fd.off, String(v)); break;
        case 24: put32(fd.off, playerAnimType ? (uint32_t)playerAnimType(v) : 0); break;
        case 27:
        {
            // the bounce sounds: World at War's own, one per surface
            t4::Ref b = z.Get(&w, "bounceSound");
            if (b.kind == t4::Ref::List)
                for (const t4::Ref &e : *b.list)
                    bounce.push_back(z.NameOf(e));
            break;
        }
        case 40:
        {
            size_t at = 0, n = 0;
            for (size_t e; at < v.size() && n < 32; at = e + 1)
            {
                e = v.find(' ', at);
                if (e == std::string::npos)
                    e = v.size();
                if (e > at)
                    put16(FULL_HIDETAGS + 2 * (uint32_t)n++, String(v.substr(at, e - at)));
            }
            break;
        }
        case 42:
        {
            std::vector<std::string> t;
            size_t at = 0;
            for (size_t e; at < v.size(); at = e + 1)
            {
                e = v.find_first_of(" \n", at);
                if (e == std::string::npos)
                    e = v.size();
                if (e > at)
                    t.push_back(v.substr(at, e - at));
            }
            for (size_t i = 0; i + 1 < t.size() && i / 2 < 20; i += 2)
            {
                put16(FULL_NOTEKEYS + (uint32_t)i, String(t[i]));
                put16(FULL_NOTEVALUES + (uint32_t)i, String(t[i + 1]));
            }
            break;
        }
        default:
            if (fd.type >= 15 && fd.type <= 39)
                put32(fd.off, (uint32_t)std::max(0, T5EnumIndex(fd.type, v)));
            break;
        }
    }
    // what the game works out once a weapon file is parsed (BG_LoadWeaponVariantDefInternal)
    {
        auto offV = [](const char *f) { const int t = t5::TypeIndex("WeaponVariantDef"); return t5::FieldAt(t5::TypeAt(t).firstField + F5(t, f)).off; };
        auto offD = [](const char *f) { const int t = t5::TypeIndex("WeaponDef"); return FULL_DEF + t5::FieldAt(t5::TypeAt(t).firstField + F5(t, f)).off; };
        auto get32 = [&](uint32_t off) { int32_t v; memcpy(&v, &full[off], 4); return v; };
        auto getF = [&](uint32_t off) { float v; memcpy(&v, &full[off], 4); return v; };
        auto putF = [&](uint32_t off, float v) { memcpy(&full[off], &v, 4); };
        const char *ejects[][2] = {{"viewLastShotEjectEffect", "viewShellEjectEffect"}, {"worldLastShotEjectEffect", "worldShellEjectEffect"}};
        for (auto &e : ejects)
        {
            auto last = refs.find(offD(e[0]));
            if ((last == refs.end() || last->second.kind == t5::WRef::None) && refs.count(offD(e[1])))
                refs[offD(e[0])] = refs[offD(e[1])];
        }
        const int32_t in = get32(offV("iAdsTransInTime")), out = get32(offV("iAdsTransOutTime"));
        putF(offV("fOOPosAnimLength"), in <= 0 ? 1.0f / 300.0f : 1.0f / (float)in);
        putF(offV("fOOPosAnimLength") + 4, out <= 0 ? 1.0f / 500.0f : 1.0f / (float)out);
        if (getF(offD("fMaxDamageRange")) <= 0.0f)
            putF(offD("fMaxDamageRange"), 999999.0f);
        if (getF(offD("fMinDamageRange")) <= 0.0f)
            putF(offD("fMinDamageRange"), 999999.12f);
        if (!full[offD("sharedAmmo")])
        {
            refs[offV("szAmmoName")] = StrRef("");
            refs[offV("szClipName")] = StrRef("");
        }
        else
            for (const char *f : {"szAmmoName", "szClipName"})
                for (char &c : refs[offV(f)].str)
                    c = (char)tolower((unsigned char)c);
    }
    // the variant and the weapon, each with what its pointers hold
    t5::WNode *var = New("WeaponVariantDef"), *def = New("WeaponDef");
    memcpy(var->bytes.data(), full.data(), FULL_DEF);
    memcpy(def->bytes.data(), &full[FULL_DEF], FULL_ARRAYS - FULL_DEF);
    auto place = [&](uint32_t off, t5::WRef r) {
        t5::WNode *n = off < FULL_DEF ? var : def;
        const uint32_t o = off < FULL_DEF ? off : off - FULL_DEF;
        const t5::T4Type &T = t5::TypeAt(n->type);
        for (int i = 0; i < T.fieldCount; ++i)
        {
            const t5::T4Field &fl = t5::FieldAt(T.firstField + i);
            if ((fl.ptr || fl.ptrArray) && o >= fl.off && o < fl.off + fl.fsize)
            {
                n->kids.emplace_back(Key(i, (int)((o - fl.off) / 4)), r);
                return;
            }
        }
    };
    for (auto &r : refs)
        if (r.first < FULL_ARRAYS && r.second.kind != t5::WRef::None)
            place(r.first, r.second);
    var->kids.emplace_back(Key(F5(var->type, "szInternalName")), StrRef(port));
    var->kids.emplace_back(Key(F5(var->type, "weapDef")), NodeRef(def));
    def->kids.emplace_back(Key(F5(def->type, "szInternalName")), StrRef(port));
    // the arrays: models, animations (names), hide tags, notetrack sounds, bounces, damage by hit location
    {
        auto models = [&](const char *key, int field) {
            t5::WRef l;
            l.kind = t5::WRef::List;
            for (int i = 0; i < 16; ++i)
            {
                const std::string k = std::string(key) + (i ? std::to_string(i + 1) : "");
                l.list.push_back(assetRef(kv.count(k) ? asset(T5_XMODEL, kv[k]) : -1));
            }
            def->kids.emplace_back(Key(field), l);
        };
        models("gunModel", F5(def->type, "gunXModel"));
        models("worldModel", F5(def->type, "worldModel"));
        t5::WRef anims;
        anims.kind = t5::WRef::List;
        anims.list.resize(66);
        for (const T5WeaponField &fd : kT5WeaponFields)
            if (fd.off >= FULL_XANIMS && fd.off < FULL_HIDETAGS && kv.count(fd.key))
            {
                const std::string &a = kv[fd.key];
                anims.list[(fd.off - FULL_XANIMS) / 4] = StrRef(a);
                if (!a.empty())
                    asset(T5_XANIM, a);
            }
        var->kids.emplace_back(Key(F5(var->type, "szXAnims")), anims);
        var->kids.emplace_back(Key(F5(var->type, "hideTags")), DataRef(&full[FULL_HIDETAGS], 64));
        def->kids.emplace_back(Key(F5(def->type, "notetrackSoundMapKeys")), DataRef(&full[FULL_NOTEKEYS], 40));
        def->kids.emplace_back(Key(F5(def->type, "notetrackSoundMapValues")), DataRef(&full[FULL_NOTEVALUES], 40));
        for (const char *a : {"parallelBounce", "perpendicularBounce", "locationDamageMultipliers"})
        {
            // World at War holds these in the weapon itself
            const int fi = t4::FieldIndex(w.type, a);
            if (fi < 0)
                continue;
            const t4::T4Field &f4 = t4::FieldAt(w.T().firstField + fi);
            def->kids.emplace_back(Key(F5(def->type, a)), DataRef(w.data + f4.off, f4.fsize));
        }
        if (!bounce.empty())
        {
            t5::WRef l;
            l.kind = t5::WRef::List;
            for (const std::string &b : bounce)
                l.list.push_back(StrRef(b));
            def->kids.emplace_back(Key(F5(def->type, "bounceSound")), l);
        }
    }
    // flame tables (the flamethrower's): the same struct in both games, sounds by name
    for (const char *ft : {"flameTableFirstPersonPtr", "flameTableThirdPersonPtr"})
    {
        t4::Ref r = z.Get(&w, ft);
        if (r.kind == t4::Ref::List && r.list && r.list->size() == 1)
            r = (*r.list)[0];
        if (r.kind != t4::Ref::Struct)
            continue;
        const t4::Node &src = *r.node;
        t5::WNode *t = New("flameTable");
        CopySame(src, *t, 0, t->type);
        // named as the weapon file names it (the game looks flame tables up by that)
        const std::string nm = kv[ft == std::string("flameTableFirstPersonPtr") ? "flameTableFirstPerson" : "flameTableThirdPerson"];
        t->kids.emplace_back(Key(F5(t->type, "name")), StrRef(nm.empty() ? z.Str(&src, "name") : nm));
        for (const char *m : {"fire", "smoke", "heat", "drips", "streamFuel", "streamFuel2", "streamFlame", "streamFlame2"})
        {
            const t4::Ref *k = src.kid(m);
            if (!k)
                continue;
            t4::Ref d = z.Deref(*k, t4::TypeIndex("Material"));
            const char *mn = z.NameOf(d);
            if (!*mn)
                continue;
            const int i = gameHas && gameHas(T5_MATERIAL, mn) ? Stub(T5_MATERIAL, mn)
                        : Material(mn, &z, d.kind == t4::Ref::Struct ? d.node : nullptr);
            t->kids.emplace_back(Key(F5(t->type, m)), assetRef(i));
        }
        for (const char *snd : {"flameOffLoopSound", "flameIgniteSound", "flameOnLoopSound", "flameCooldownSound"})
        {
            const t4::Ref *k = src.kid(snd);
            t->kids.emplace_back(Key(F5(t->type, snd)), StrRef(k ? z.NameOf(*k) : ""));
        }
        def->kids.emplace_back(Key(F5(def->type, ft)), NodeRef(t));
    }
    // AI accuracy graphs: World at War's vs-AI and vs-player ones
    {
        const int T = def->type;
        auto offOf = [&](const char *f) { return t5::FieldAt(t5::TypeAt(T).firstField + F5(T, f)).off; };
        const char *names[2] = {"aiVsAiAccuracyGraph", "aiVsPlayerAccuracyGraph"};
        for (int i = 0; i < 2; ++i)
        {
            const std::string n = names[i];
            const char *gn = z.Str(&w, (n + "Name").c_str());
            if (*gn)
                def->kids.emplace_back(Key(F5(T, "accuracyGraphName"), i), StrRef(gn));
            std::vector<uint8_t> b;
            if (T4Bytes(z.Get(&w, (n + "Knots").c_str()), b))
                def->kids.emplace_back(Key(F5(T, "accuracyGraphKnots"), i), DataRef(b.data(), b.size()));
            const int32_t kc = (int32_t)w.i((n + "KnotCount").c_str());
            {
                // the original knots: often the same data as the knots (named, not repeated, in World at War's zone)
                std::vector<uint8_t> o;
                if (!T4Bytes(z.Get(&w, ("original" + std::string(1, (char)toupper(n[0])) + n.substr(1) + "Knots").c_str()), o) ||
                    o.size() < (size_t)kc * 8)
                    o = b;
                if (!o.empty())
                    def->kids.emplace_back(Key(F5(T, "originalAccuracyGraphKnots"), i), DataRef(o.data(), o.size()));
            }
            const int32_t ok = (int32_t)w.i(("original" + std::string(1, (char)toupper(n[0])) + n.substr(1) + "KnotCount").c_str());
            memcpy(&def->bytes[offOf("accuracyGraphKnotCount") + 4 * i], &kc, 4);
            memcpy(&def->bytes[offOf("originalAccuracyGraphKnotCount") + 4 * i], &ok, 4);
        }
    }
    return Add(T5_WEAPON, var, port);
}

// ---- localized strings: the same entry in both games (World at War's are in its localized_* zones)
int Converter::Localize(const std::string &name, const std::string &value)
{
    auto it = made.find({T5_LOCALIZE, name});
    if (it != made.end())
        return it->second;
    std::string v = value;
    if (v.empty())
    {
        const Found f = Find(T4_LOCALIZE, name);
        if (!f.n)
            return -1;
        v = f.z->Str(f.n, "value");
    }
    t5::WNode *n = New("LocalizeEntry");
    n->kids.emplace_back(Key(F5(n->type, "value")), StrRef(v));
    n->kids.emplace_back(Key(F5(n->type, "name")), StrRef(name));
    return Add(T5_LOCALIZE, n, name);
}

bool TemplateFromZone(const t5::Zone &ref, const std::string &techset, const std::string &want, MaterialTemplate &out)
{
    const t5::Node *pick = nullptr;
    for (const auto &as : ref.assets)
    {
        if (as.type != T5_MATERIAL || !as.node)
            continue;
        t5::Ref r;
        r.kind = t5::Ref::Struct;
        r.node = as.node;
        if (ref.NameOf(ref.Get(as.node, "localTechniqueSet")) != techset)
            continue;
        if (!pick || want == ref.NameOf(r))
            pick = as.node;
    }
    if (!pick)
        return false;
    const t5::Node *m = pick;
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
        MaterialTemplate::Texture tx;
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
} // namespace waw
