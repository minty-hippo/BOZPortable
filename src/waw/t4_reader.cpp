// BOZportable: World at War (T4) fastfile reader (t4_reader.h).
// built once per namespace: t5_reader.cpp defines T4_NS t5 and T4_LAYOUT before including this file
#ifndef T4_NS
#define T4_NS t4
#endif
#include "t4_reader_body.h"
#include "t4_rules_body.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <zlib.h>

#ifndef T4_NS
#define T4_NS t4
#endif
namespace T4_NS
{
#ifndef T4_LAYOUT
#define T4_LAYOUT "t4_layout.inc"
#endif
#include T4_LAYOUT

static const uint32_t INL = 0xFFFFFFFFu, INS = 0xFFFFFFFEu;
static const int kTypeCount = (int)(sizeof(kT4Types) / sizeof(kT4Types[0]));

const T4Type &TypeAt(int i) { return kT4Types[i]; }
const T4Field &FieldAt(int i) { return kT4Fields[i]; }
int TypeIndex(const char *name)
{
    static std::unordered_map<std::string, int> map;
    if (map.empty())
        for (int i = 0; i < kTypeCount; ++i)
            map[kT4Types[i].name] = i;
    auto it = map.find(name);
    return it == map.end() ? -1 : it->second;
}
int FieldIndex(int type, const char *name)
{
    const T4Type &t = kT4Types[type];
    for (int i = 0; i < t.fieldCount; ++i)
        if (!strcmp(kT4Fields[t.firstField + i].name, name))
            return i;
    return -1;
}
static uint32_t ElemSize(const T4Field &f)
{
    return f.ptr || f.ptrArray ? 4 : kT4Types[f.type].size;
}
static uint64_t Key(uint8_t block, uint32_t off) { return (uint64_t)block << 32 | off; }

// ---- nodes
const T4Type &Node::T() const { return kT4Types[type]; }
const Ref *Node::kid(const char *field, int i) const
{
    const int fi = FieldIndex(type, field);
    if (fi < 0)
        return nullptr;
    const uint32_t key = (uint32_t)fi << 16 | (uint32_t)i;
    for (const auto &k : kids)
        if (k.first == key)
            return &k.second;
    return nullptr;
}
static int64_t ReadNumber(const uint8_t *p, const T4Type &t)
{
    switch (t.size)
    {
    case 1: return t.prim == 'S' ? (int64_t)(int8_t)p[0] : (int64_t)p[0];
    case 2: { uint16_t v; memcpy(&v, p, 2); return t.prim == 'S' ? (int64_t)(int16_t)v : (int64_t)v; }
    case 4:
    {
        uint32_t v; memcpy(&v, p, 4);
        if (t.prim == 'F') { float f; memcpy(&f, &v, 4); return (int64_t)f; }
        return t.prim == 'S' ? (int64_t)(int32_t)v : (int64_t)v;
    }
    }
    return 0;
}
int64_t Node::i(const char *field, int idx) const
{
    const int fi = FieldIndex(type, field);
    if (fi < 0)
        return 0;
    const T4Field &f = kT4Fields[T().firstField + fi];
    const T4Type &ft = kT4Types[f.type];
    return ReadNumber(data + f.off + idx * ft.size, ft);
}
float Node::f(const char *field, int idx) const
{
    const int fi = FieldIndex(type, field);
    if (fi < 0)
        return 0;
    const T4Field &fl = kT4Fields[T().firstField + fi];
    float v;
    memcpy(&v, data + fl.off + idx * 4, 4);
    return v;
}
const Node *Node::up(const char *t) const
{
    const int ti = TypeIndex(t);
    const Node *c = this;
    while (c && c->type != ti)
        c = c->parent;
    return c;
}
Node Node::sub(const char *field) const
{
    const int fi = FieldIndex(type, field);
    const T4Field &f = kT4Fields[T().firstField + fi];
    Node n{f.type, data + f.off, const_cast<Node *>(this), block, addr == 0xFFFFFFFFu ? addr : addr + f.off, {}};
    return n;
}

// ---- the stream and the loader's memory blocks
const uint8_t *Zone::Read(size_t bytes)
{
    if (p + bytes > n)
    {
        Fail("the zone ends early");
        static uint8_t zero[4096];
        return zero;
    }
    const uint8_t *r = d + p;
    p += bytes;
    return r;
}
void Zone::Fail(const std::string &why)
{
    if (!failed)
        error = why + " (at " + std::to_string(p) + ")";
    failed = true;
    p = n;
}
uint64_t Zone::Alloc(uint32_t size, uint32_t align)
{
    const uint8_t b = stack.back();
    if (align > 1)
        off[b] = (off[b] + align - 1) & ~(align - 1);
    const uint64_t at = Key(b, off[b]);
    if (insert)
    {
        // DB_InsertPointer: a pointer slot in the virtual block, taken once the object's place is known
        insert = false;
        const uint32_t o4 = (off[4] + 3) & ~3u;
        insStack.push_back(Key(4, o4));
        off[4] = o4 + 4;
    }
    off[b] += size;
    return at;
}
void Zone::Push(uint8_t block)
{
    stack.push_back(block);
    saved.push_back(off[block]);
}
void Zone::Pop()
{
    const uint8_t b = stack.back();
    stack.pop_back();
    const uint32_t o = saved.back();
    saved.pop_back();
    if (b == 0)
        off[0] = o;   // the temp block is a stack: what an asset put there goes when it is done
}
Node *Zone::NewNode(uint16_t type, const uint8_t *data, Node *parent, uint64_t at)
{
    nodes.push_back(Node{type, data, parent, (uint8_t)(at >> 32), (uint32_t)at, {}});
    Node *nn = &nodes.back();
    atAddr.emplace(at, nn);
    return nn;
}

// ---- loading
Ref Zone::LoadType(uint16_t type, uint32_t count, Node *parent, const Rule *rule)
{
    const TypeRule *tr = TypeRuleFor(type);
    // an array of pointers loads where the field says; the structs it points at go where their type does
    int block = rule && rule->block >= 0 ? rule->block : (tr && !(rule && rule->ptrs) ? tr->block : -1);
    if (block >= 0)
        Push((uint8_t)block);
    Ref r = LoadType2(type, count, parent, rule);
    if (block >= 0)
        Pop();
    return r;
}

Ref Zone::LoadType2(uint16_t type, uint32_t count, Node *parent, const Rule *rule)
{
    const T4Type &T = kT4Types[type];
    const TypeRule *tr = TypeRuleFor(type);
    uint32_t align = rule && rule->align ? rule->align : T.align;
    Ref out;
    if (rule && rule->ptrs)   // an array of pointers
    {
        const uint64_t at = Alloc(4 * count, 4);
        const uint8_t *buf = Read(4 * count);
        lists.emplace_back(count);
        std::vector<Ref> *list = &lists.back();
        Rule elem = *rule;
        elem.ptrs = false;
        elem.count = nullptr;
        for (uint32_t i = 0; i < count && !failed; ++i)
        {
            uint32_t v;
            memcpy(&v, buf + 4 * i, 4);
            if (v)
                slots[at + 4 * i] = Slot{list, nullptr, i, {}};
            (*list)[i] = Pointer(type, v, parent, -1, &elem, 1);
        }
        out.kind = Ref::List;
        out.list = list;
        return out;
    }
    if (T.kind == 0)
    {
        if (T.size == 0)
        {
            Fail(std::string("a pointer to void in ") + (parent ? parent->T().name : "?"));
            return out;
        }
        Alloc(T.size * count, align);
        out.kind = Ref::Data;
        out.data = Read((size_t)T.size * count);
        out.count = count;
        out.type = type;
        return out;
    }
    if (tr && tr->custom)
    {
        lists.emplace_back();
        std::vector<Ref> *list = &lists.back();
        for (uint32_t i = 0; i < count && !failed; ++i)
            list->push_back(tr->custom(*this, parent));
        out.kind = Ref::List;
        out.list = list;
        return out;
    }
    std::vector<Ref> *list = nullptr;
    if (count != 1)
    {
        lists.emplace_back();
        list = &lists.back();
    }
    if (tr && tr->arraysizeField >= 0)   // a header, then a variable trailing array
    {
        const T4Field &fl = kT4Fields[T.firstField + tr->arraysizeField];
        for (uint32_t i = 0; i < count && !failed; ++i)
        {
            const uint64_t at = Alloc(0, align);
            const uint8_t *head = Read(fl.off);
            Node *c = NewNode(type, head, parent, at);
            const int64_t m = tr->arraysize(*c);
            const uint32_t es = ElemSize(fl);
            Read((size_t)es * (size_t)m);
            Grow(at, fl.off + es * (uint32_t)m);
            Fields(type, c, tr->arraysizeField, tr->arraysizeField, fl.type, (uint32_t)m);
            Ref one;
            one.kind = Ref::Struct;
            one.node = c;
            if (list)
                list->push_back(one);
            else
                out = one;
        }
        if (list)
        {
            out.kind = Ref::List;
            out.list = list;
        }
        return out;
    }
    const uint64_t at = Alloc(T.size * count, align);
    const uint8_t *buf = Read((size_t)T.size * count);
    const bool inner = tr && tr->block == 0;   // a temp-block struct loads what it points at into the virtual block
    if (inner)
        Push(4);
    for (uint32_t i = 0; i < count && !failed; ++i)
    {
        Node *c = NewNode(type, buf + (size_t)i * T.size, parent, at + (uint64_t)i * T.size);
        Fields(type, c, -1, -1, 0, 0);
        Ref one;
        one.kind = Ref::Struct;
        one.node = c;
        if (list)
            list->push_back(one);
        else
            out = one;
    }
    if (inner)
        Pop();
    if (list)
    {
        out.kind = Ref::List;
        out.list = list;
    }
    return out;
}

void Zone::Fields(uint16_t type, Node *c, int skipField, int trailField, uint16_t trailType, uint32_t trailCount)
{
    const T4Type &T = kT4Types[type];
    const std::vector<int> &order = FieldOrder(type);
    if (T.kind == 2)
    {
        // a union: the first member whose condition holds
        for (int fi : order)
        {
            const Rule *r = RuleFor(type, fi);
            if (r && r->cond && r->cond(*c))
            {
                Member(type, fi, c, kT4Fields[T.firstField + fi].off, 0, false, 0);
                break;
            }
        }
        return;
    }
    const TypeRule *tr = TypeRuleFor(type);
    for (int fi : order)
    {
        if (failed)
            return;
        if (tr && !tr->interleave.empty())
        {
            bool in = false;
            for (int g : tr->interleave)
                in |= g == fi;
            if (in)
            {
                if (fi == tr->interleave[0])
                    for (int i = 0; i < tr->interleaveCount; ++i)
                        for (int g : tr->interleave)
                            Member(type, g, c, kT4Fields[T.firstField + g].off, 0, false, 0, i);
                continue;
            }
        }
        if (fi == trailField)
        {
            const uint32_t es = ElemSize(kT4Fields[T.firstField + fi]);
            for (uint32_t i = 0; i < trailCount; ++i)
                Member(type, fi, c, kT4Fields[T.firstField + fi].off + i * es, (int)i, true, trailType);
            continue;
        }
        if (fi == skipField)
            continue;
        Member(type, fi, c, kT4Fields[T.firstField + fi].off, 0, false, 0);
    }
}

void Zone::Member(uint16_t type, int fi, Node *c, uint32_t fieldOff, int idx, bool trailing, uint16_t trailType, int only)
{
    const T4Field &f = kT4Fields[kT4Types[type].firstField + fi];
    const Rule *rule = RuleFor(type, fi);
    if (rule && rule->never)
        return;
    if (rule && rule->cond && kT4Types[type].kind != 2 && !rule->cond(*c))
        return;
    const uint32_t n = trailing ? 1 : (f.isArray ? f.fsize / ElemSize(f) : 1);
    const uint32_t nodeAddr = c->addr;
    auto key = [&](uint32_t i) { return (uint32_t)fi << 16 | (uint32_t)(i + idx); };
    const uint32_t from = only >= 0 ? (uint32_t)only : 0, to = only >= 0 ? (uint32_t)only + 1 : n;
    if (f.ptrArray)
    {
        for (uint32_t i = from; i < to; ++i)
        {
            uint32_t v;
            memcpy(&v, c->data + fieldOff + 4 * i, 4);
            if (v == INL || v == INS)
            {
                const uint32_t mult = rule && rule->countAt ? (uint32_t)rule->countAt(*c, (int)i)
                                    : rule && rule->count ? (uint32_t)rule->count(*c) : 1;
                const uint32_t nb = kT4Types[f.type].size * f.ptrArray * mult;
                Alloc(nb, rule && rule->align ? rule->align : 4);
                Ref r;
                r.kind = Ref::Data;
                r.data = Read(nb);
                r.count = f.ptrArray * mult;
                r.type = f.type;
                c->kids.emplace_back(key(i), r);
            }
            else if (v)
            {
                Ref r;
                r.kind = Ref::Alias;
                r.alias = v;
                c->kids.emplace_back(key(i), r);
            }
        }
        return;
    }
    if (f.ptr)
    {
        for (uint32_t i = from; i < to && !failed; ++i)
        {
            uint32_t v;
            memcpy(&v, c->data + fieldOff + 4 * i, 4);
            if (!v)
                continue;
            if (nodeAddr != 0xFFFFFFFFu)   // this pointer's own place: later data may name it
                slots[Key(c->block, nodeAddr + fieldOff + 4 * i)] = Slot{nullptr, c, key(i), {}};
            Rule tmp;
            const Rule *r2 = rule;
            if (rule && rule->countAt)
            {
                tmp = *rule;
                const int ii = (int)i;
                auto ca = rule->countAt;
                tmp.count = [ca, ii](const Node &nd) { return ca(nd, ii); };
                r2 = &tmp;
            }
            Ref r = Pointer(f.type, v, c, fi, r2, f.ptr);
            if (r.kind != Ref::None)
                c->kids.emplace_back(key(i), r);
        }
        return;
    }
    const uint16_t et = trailing ? trailType : f.type;
    if (kT4Types[et].kind)   // embedded struct / union
    {
        const uint32_t es = kT4Types[et].size;
        for (uint32_t i = from; i < to && !failed; ++i)
        {
            nodes.push_back(Node{et, c->data + fieldOff + i * es, c, c->block,
                                 nodeAddr == 0xFFFFFFFFu ? nodeAddr : nodeAddr + fieldOff + i * es, {}});
            Node *sc = &nodes.back();
            Ref r;
            r.kind = Ref::Struct;
            r.node = sc;
            c->kids.emplace_back(key(i), r);
            Fields(et, sc, -1, -1, 0, 0);
        }
    }
}

// T4_TRACE=<from>[,<to>] in the environment: each pointer the walk follows in that byte range (diagnostics)
static bool Tracing(size_t p)
{
    static long long from = -2, to = -1;
    if (from == -2)
    {
        const char *e = getenv("T4_TRACE");
        from = e ? atoll(e) : -1;
        const char *c = e ? strchr(e, ',') : nullptr;
        to = c ? atoll(c + 1) : (long long)1 << 62;
    }
    return from >= 0 && (long long)p >= from && (long long)p <= to;
}

Ref Zone::Pointer(uint16_t target, uint32_t v, Node *c, int fi, const Rule *rule, int depth)
{
    if (Tracing(p))
        fprintf(stderr, "  %zu: %s.%s -> %s%s (%08x)\n", p, c ? c->T().name : "-",
                c && fi >= 0 ? kT4Fields[c->T().firstField + fi].name : "[]", kT4Types[target].name, depth == 2 ? "**" : "*", v);
    Ref r;
    if (v != INL && v != INS)
    {
        if (v)
        {
            r.kind = Ref::Alias;
            r.alias = v;
        }
        return r;
    }
    const T4Type &T = kT4Types[target];
    if (depth == 1 && !strcmp(T.name, "char") && !(rule && rule->count))
    {
        const char *s = (const char *)d + p;
        const size_t len = strnlen(s, n - p);
        Read(len + 1);
        const uint64_t at = Alloc((uint32_t)len + 1, 1);
        strs.emplace(at, s);
        r.kind = Ref::Str;
        r.str = s;
        return r;
    }
    if (rule && rule->runtime)
        return r;   // allocated at load, not in the file
    const int64_t cnt = rule && rule->count ? rule->count(*c) : 1;
    if (cnt <= 0)
        return r;
    if (depth == 2)   // a pointer to pointers
    {
        Rule pr = rule ? *rule : Rule{};
        pr.ptrs = true;
        pr.count = nullptr;
        return LoadType(target, (uint32_t)cnt, c, &pr);
    }
    insert = v == INS;   // the loader keeps a pointer to it, for later data to name (taken as it is placed)
    const size_t depthBefore = insStack.size();
    r = LoadType(target, (uint32_t)cnt, c, rule);
    if (v == INS && insStack.size() > depthBefore)
    {
        const uint64_t at = insStack.back();
        insStack.pop_back();
        slots[at] = Slot{nullptr, nullptr, 0, r};
    }
    insert = false;
    return r;
}

// ---- the zone
bool Zone::Load(const std::string &path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
    {
        error = "cannot open " + path;
        return false;
    }
    std::vector<uint8_t> file((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (file.size() < 12 || memcmp(file.data(), "IWffu100", 8))
    {
        error = path + " is not a World at War fastfile";
        return false;
    }
    std::vector<uint8_t> out;
    z_stream zs{};
    if (inflateInit(&zs) != Z_OK)
        return false;
    zs.next_in = file.data() + 12;
    zs.avail_in = (uInt)(file.size() - 12);
    std::vector<uint8_t> chunk(1 << 20);
    int ret;
    do
    {
        zs.next_out = chunk.data();
        zs.avail_out = (uInt)chunk.size();
        ret = inflate(&zs, Z_NO_FLUSH);
        out.insert(out.end(), chunk.data(), chunk.data() + (chunk.size() - zs.avail_out));
    } while (ret == Z_OK);
    inflateEnd(&zs);
    if (ret != Z_STREAM_END)
    {
        error = path + ": the data does not decompress";
        return false;
    }
    return LoadData(std::move(out));
}

bool Zone::LoadData(std::vector<uint8_t> &&decompressed)
{
    buf = std::move(decompressed);
    d = buf.data();
    n = buf.size();
    if (n < 52)
    {
        error = "too small for a zone";
        return false;
    }
    uint32_t sc, sp, ac, ap;
    memcpy(&sc, d + 36, 4);
    memcpy(&sp, d + 40, 4);
    memcpy(&ac, d + 44, 4);
    memcpy(&ap, d + 48, 4);
    p = 52 + 4 * (size_t)sc;
    stack.assign(1, 4);
    // the asset list: its script strings, then the assets (type, header pointer)
    Alloc(4 * sc, 4);
    for (uint32_t i = 0; i < sc; ++i)
    {
        uint32_t v;
        memcpy(&v, d + 52 + 4 * i, 4);
        if (v != INL)
        {
            scriptStrings.emplace_back();
            continue;
        }
        const char *s = (const char *)d + p;
        const size_t len = strnlen(s, n - p);
        scriptStrings.emplace_back(s, len);
        Read(len + 1);
        Alloc((uint32_t)len + 1, 1);
    }
    const uint32_t arr = (uint32_t)(Alloc(0, 4) & 0xFFFFFFFFu);
    const size_t listAt = p;
    Read(8 * (size_t)ac);
    off[4] = arr + 8 * ac;
    for (uint32_t i = 0; i < ac; ++i)
        assetSlot[arr + 8 * i + 4] = i;
    assets.resize(ac);
    for (uint32_t i = 0; i < ac && !failed; ++i)
    {
        uint32_t t;
        memcpy(&t, d + listAt + 8 * i, 4);
        assets[i].type = (int)t;
        assetPos.push_back(p);
        const int st = AssetStruct((int)t);
        if (st < 0)
        {
            Fail("an asset of type " + std::to_string(t) + " this reader does not know");
            break;
        }
        Ref r = LoadType((uint16_t)st, 1, nullptr, nullptr);
        assets[i].node = r.kind == Ref::Struct ? r.node : nullptr;
    }
    if (!failed && p != n)
        Fail("the zone's assets end before the data does");
    return !failed;
}

// ---- following references
Ref Zone::Deref(const Ref &r0) const
{
    Ref r = r0;
    for (int depth = 0; depth < 8 && r.kind == Ref::Alias; ++depth)
    {
        const uint32_t o = (r.alias - 1) & ((1u << 29) - 1);
        const uint64_t k = Key(4, o);
        auto as = assetSlot.find(o);
        if (as != assetSlot.end())
        {
            Ref a;
            a.kind = Ref::Struct;
            a.node = assets[as->second].node;
            return a;
        }
        auto st = strs.find(k);
        if (st != strs.end())
        {
            Ref s;
            s.kind = Ref::Str;
            s.str = st->second;
            return s;
        }
        auto sl = slots.find(k);
        if (sl != slots.end())
        {
            const Slot &s = sl->second;
            if (s.list)
                r = (*s.list)[s.key];
            else if (s.node)
            {
                r = Ref{};
                for (const auto &kk : s.node->kids)
                    if (kk.first == s.key)
                        r = kk.second;
            }
            else
                r = s.ins;
            if (r.kind == Ref::List && r.list && r.list->size() == 1)
                r = (*r.list)[0];
            continue;
        }
        auto na = atAddr.find(k);
        if (na != atAddr.end())
        {
            Ref s;
            s.kind = Ref::Struct;
            s.node = na->second;
            return s;
        }
        return Ref{};
    }
    if (r.kind == Ref::List && r.list && r.list->size() == 1)
        return Deref((*r.list)[0]);
    return r;
}
Ref Zone::Get(const Node *nd, const char *field, int i) const
{
    if (!nd)
        return Ref{};
    const Ref *k = nd->kid(field, i);
    return k ? Deref(*k) : Ref{};
}
const char *Zone::Str(const Node *nd, const char *field, int i) const
{
    Ref r = Get(nd, field, i);
    return r.kind == Ref::Str ? r.str : "";
}
const char *Zone::NameOf(const Ref &r0) const
{
    Ref r = Deref(r0);
    if (r.kind == Ref::Str)
        return r.str[0] == ',' ? r.str + 1 : r.str;
    if (r.kind != Ref::Struct || !r.node)
        return "";
    const Node *nd = r.node;
    const char *t = nd->T().name;
    const char *s = "";
    if (!strcmp(t, "Material"))
    {
        const Ref *info = nd->kid("info");
        s = info && info->node ? Str(info->node, "name") : "";
    }
    else if (!strcmp(t, "WeaponDef") || !strcmp(t, "WeaponVariantDef"))
        s = Str(nd, "szInternalName");
    else if (!strcmp(t, "snd_alias_list_t"))
        s = Str(nd, "aliasName");
    else if (!strcmp(t, "snd_alias_list_name"))
        s = Str(nd, "soundName");
    else
    {
        Ref nm = Get(nd, "name");
        if (nm.kind == Ref::Struct && nm.node != nd)   // a name held in another struct (SndAliasCustom)
            return NameOf(nm);
        s = nm.kind == Ref::Str ? nm.str : "";
    }
    return s[0] == ',' ? s + 1 : s;
}
} // namespace T4_NS
