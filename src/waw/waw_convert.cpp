// BOZportable: World at War assets as Black Ops ones (waw_convert.h).
#include "waw_convert.h"
#include <cctype>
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
                const uint16_t s = String((size_t)src->i("name") < z.scriptStrings.size() ? z.scriptStrings[src->i("name")] : "");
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
    if (!T4Bytes(z.Get(&from, f4, elem), b))
        return false;
    to.kids.emplace_back(Key(F5(to.type, f5), elem), DataRef(b.data(), b.size()));
    return true;
}

int Converter::Material(const std::string &name)
{
    return Stub(T5_MATERIAL, name);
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
            mats.push_back(*mn ? Material(mn) : -1);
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
} // namespace waw
