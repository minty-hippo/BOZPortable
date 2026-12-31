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
#include "waw_zlib.h"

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
    if (src)
    {
        if (bufs.empty() || bufs.back().pos + bytes > bufs.back().n)
        {
            Fail(bufs.empty() ? std::string("the walk reads with nothing from the graph")
                              : std::string("the graph holds less of a ") + bufs.back().what + " than the walk reads (" +
                                    std::to_string(bufs.back().n) + " bytes, wants " + std::to_string(bufs.back().pos + bytes) + ")");
            static uint8_t zero[1 << 16];
            return zero;
        }
        Buf &b = bufs.back();
        const uint8_t *r = b.b + b.pos;
        b.pos += bytes;
        out.insert(out.end(), r, r + bytes);
        p += bytes;
        return r;
    }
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
void Zone::PopBuf()
{
    if (!failed && bufs.back().pos != bufs.back().n)
        Fail(std::string("the walk read less of a ") + bufs.back().what + " than the graph holds (" +
             std::to_string(bufs.back().pos) + " of " + std::to_string(bufs.back().n) + ")");
    bufs.pop_back();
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
    if (off[b] > peak[b])
        peak[b] = off[b];
    if (off[4] > peak[4])
        peak[4] = off[4];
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
// a struct of numbers only (no pointers, at any depth)
static bool PlainType(uint16_t type)
{
    static std::unordered_map<uint16_t, bool> memo;
    auto it = memo.find(type);
    if (it != memo.end())
        return it->second;
    const T4Type &T = kT4Types[type];
    bool plain = T.kind != 0;
    for (uint32_t f = 0; plain && f < T.fieldCount; ++f)
    {
        const T4Field &fl = kT4Fields[T.firstField + f];
        if (fl.ptr || fl.ptrArray || (kT4Types[fl.type].kind && !PlainType(fl.type)))
            plain = false;
    }
    memo[type] = plain;
    return plain;
}

Node *Zone::NewNode(uint16_t type, const uint8_t *data, Node *parent, uint64_t at)
{
    nodes.push_back(Node{type, data, parent, (uint8_t)(at >> 32), (uint32_t)at, {}});
    Node *nn = &nodes.back();
    if (!skim) atAddr.emplace(at, nn);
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
    const WRef *my = cur;   // writing: what this pointer holds
    if (src)
    {
        if (!my)
        {
            Fail(std::string("nothing in the graph for a ") + T.name);
            return Ref{};
        }
        size_t size = 0;
        const uint8_t *b = Serialize(*my, rule && rule->ptrs, size);
        PushBuf(b, size, T.name);
    }
    struct PopAtEnd { Zone *z; bool on; ~PopAtEnd() { if (on) z->PopBuf(); } } popAtEnd{this, src};
    // the graph node behind element i of what this pointer holds
    auto graphNode = [&](uint32_t i) -> WNode * {
        if (!src || !my)
            return nullptr;
        if (my->kind == WRef::Struct)
            return i == 0 ? my->node : nullptr;
        if (my->kind == WRef::List && i < my->list.size())
            return my->list[i].node;
        return nullptr;
    };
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
                if (!skim) slots[at + 4 * i] = Slot{list, nullptr, i, {}};
            cur = src && my && my->kind == WRef::List && i < my->list.size() ? &my->list[i] : nullptr;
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
        const uint64_t dat = Alloc(T.size * count, align);
        out.kind = Ref::Data;
        out.data = Read((size_t)T.size * count);
        out.count = count;
        out.type = type;
        if (!skim) dataAt.emplace(dat, out);   // other data may name it
        return out;
    }
    if (tr && tr->custom)
    {
        lists.emplace_back();
        std::vector<Ref> *list = &lists.back();
        for (uint32_t i = 0; i < count && !failed; ++i)
        {
            const size_t p0 = p;
            const size_t o0 = src ? this->out.size() : 0;
            list->push_back(tr->custom(*this, parent));
            // the part as its bytes (for writing it again)
            Ref &b = list->back();
            b.kind = Ref::Data;
            b.data = src ? nullptr : d + p0;
            b.count = (uint32_t)(src ? this->out.size() - o0 : p - p0);
            b.type = 0xFFFF;   // (a part read by hand: count is bytes)
        }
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
            if (src)
                gmap[c] = graphNode(i);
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
    // a long array of plain structs (vertices, triangles...), when reading only: kept as its bytes, not a node each
    if (compact && !src && count >= 256 && PlainType(type))
    {
        out.kind = Ref::Data;
        out.data = buf;
        out.count = count;
        out.type = type;
        if (!skim)
            dataAt.emplace(at, out);
        return out;
    }
    const bool inner = tr && tr->block == 0;   // a temp-block struct loads what it points at into the virtual block
    if (inner)
        Push(4);
    for (uint32_t i = 0; i < count && !failed; ++i)
    {
        Node *c = NewNode(type, buf + (size_t)i * T.size, parent, at + (uint64_t)i * T.size);
        if (src)
            gmap[c] = graphNode(i);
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
                const uint64_t dat = Alloc(nb, rule && rule->align ? rule->align : 4);
                Ref r;
                r.kind = Ref::Data;
                const WRef *k = src ? GraphKid(c, key(i)) : nullptr;
                if (src)
                {
                    if (!k || k->kind != WRef::Data)
                    {
                        Fail("no data in the graph for a pointer to an array");
                        return;
                    }
                    PushBuf(k->data.data(), k->data.size());
                }
                r.data = Read(nb);
                if (src)
                    PopBuf();
                r.count = f.ptrArray * mult;
                r.type = f.type;
                c->kids.emplace_back(key(i), r);
                if (!skim) dataAt.emplace(dat, r);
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
                if (!skim) slots[Key(c->block, nodeAddr + fieldOff + 4 * i)] = Slot{nullptr, c, key(i), {}};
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
            cur = src ? GraphKid(c, key(i)) : nullptr;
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
            if (src)
            {
                const WRef *k = GraphKid(c, key(i));
                gmap[sc] = k ? k->node : nullptr;
            }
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
        if (src && (!cur || cur->kind != WRef::Str))
        {
            Fail("no string in the graph for a string pointer");
            return r;
        }
        if (src)
            PushBuf((const uint8_t *)cur->str.c_str(), cur->str.size() + 1);
        const char *s = src ? cur->str.c_str() : (const char *)d + p;
        const size_t len = src ? cur->str.size() : strnlen(s, n - p);
        s = (const char *)Read(len + 1);
        if (src)
            PopBuf();
        const uint64_t at = Alloc((uint32_t)len + 1, 1);
        if (!skim) strs.emplace(at, s);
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
        if (!skim) slots[at] = Slot{nullptr, nullptr, 0, r};
        if (getenv("T4_INS"))
            fprintf(stderr, "ins %s at %u (stream %zu)\n", kT4Types[target].name, (uint32_t)at, p);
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
        uint32_t hv;
        memcpy(&hv, d + listAt + 8 * i + 4, 4);
        insert = hv == INS;   // an inserted header: the loader keeps a pointer slot that references to it name
        const size_t depth = insStack.size();
        // an asset of a type the caller skips is walked (to find where the next starts) and then forgotten
        skim = skipTypes.count((int)t) > 0;
        const size_t keepNodes = nodes.size(), keepLists = lists.size();
        Ref r = LoadType((uint16_t)st, 1, nullptr, nullptr);
        insert = false;
        assets[i].node = r.kind == Ref::Struct && !skim ? r.node : nullptr;
        if (skim)
        {
            nodes.resize(keepNodes);
            lists.resize(keepLists);
            r = Ref{};
        }
        if (hv == INS && insStack.size() > depth)
        {
            const uint64_t at = insStack.back();
            insStack.pop_back();
            if (!skim)
            {
                slots[at] = Slot{nullptr, nullptr, 0, r};
                assetIns[(uint32_t)at] = i;
            }
        }
        skim = false;
    }
    if (!failed && p != n)
        Fail("the zone's assets end before the data does");
    return !failed;
}

// ---- following references
Ref Zone::Deref(const Ref &r0, int want) const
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
        if (want >= 0 && kT4Types[want].kind)
        {
            auto na = atAddr.find(k);
            if (na != atAddr.end() && na->second->type == want)
            {
                Ref s;
                s.kind = Ref::Struct;
                s.node = na->second;
                return s;
            }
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
        auto da = dataAt.find(k);
        if (da != dataAt.end())
            return da->second;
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

// ---- writing
uint32_t Zone::PatchValue(const WRef &r)
{
    switch (r.kind)
    {
    case WRef::None: return 0;
    case WRef::Raw: return r.raw;
    case WRef::Asset:   // the pointer slot its inserted header took (so it must be written before what names it)
        if (r.asset < 0 || r.asset >= (int)assetInsOff.size() || assetInsOff[r.asset] < 0)
        {
            Fail("an asset is named before it is written (asset " + std::to_string(r.asset) + ")");
            return 0;
        }
        return ((4u << 29) | (uint32_t)assetInsOff[r.asset]) + 1u;
    default: return INL;
    }
}

// zero a struct's pointer slots (its embedded structs' too; a union's members share bytes, so not those)
static void ZeroPointers(uint8_t *bytes, uint16_t type)
{
    const T4Type &T = kT4Types[type];
    if (T.kind != 1)
        return;
    for (int i = 0; i < T.fieldCount; ++i)
    {
        const T4Field &f = kT4Fields[T.firstField + i];
        const uint32_t es = ElemSize(f);
        const uint32_t cnt = f.isArray && es ? f.fsize / es : 1;
        if (f.ptr || f.ptrArray)
            memset(bytes + f.off, 0, 4 * cnt);
        else if (kT4Types[f.type].kind == 1)
            for (uint32_t e = 0; e < cnt; ++e)
                ZeroPointers(bytes + f.off + e * es, f.type);
    }
}

void Zone::Patch(uint8_t *bytes, uint16_t type, WNode *w)
{
    ZeroPointers(bytes, type);
    if (!w)
        return;
    const T4Type &T = kT4Types[type];
    for (auto &k : w->kids)
    {
        const int fi = (int)(k.first >> 16);
        const uint32_t e = k.first & 0xFFFF;
        if (fi >= T.fieldCount)
            continue;
        const T4Field &f = kT4Fields[T.firstField + fi];
        const uint32_t off = f.off + e * ElemSize(f);
        if (f.ptr || f.ptrArray)
        {
            const uint32_t v = PatchValue(k.second);
            memcpy(bytes + off, &v, 4);
        }
        else if (kT4Types[f.type].kind && k.second.kind == WRef::Struct)
            Patch(bytes + off, f.type, k.second.node);
    }
}

const uint8_t *Zone::Serialize(const WRef &r, bool ptrs, size_t &size)
{
    serial.emplace_back();
    std::vector<uint8_t> &b = serial.back();
    if (ptrs)
    {
        for (const WRef &e : r.list)
        {
            const uint32_t v = PatchValue(e);
            b.insert(b.end(), (const uint8_t *)&v, (const uint8_t *)&v + 4);
        }
    }
    else if (r.kind == WRef::Struct || r.kind == WRef::List)
    {
        auto one = [&](const WRef &e) {
            if (e.kind == WRef::Data)
                b.insert(b.end(), e.data.begin(), e.data.end());
            else if (e.kind == WRef::Struct && e.node)
            {
                const size_t at = b.size();
                b.insert(b.end(), e.node->bytes.begin(), e.node->bytes.end());
                Patch(b.data() + at, e.node->type, e.node);
            }
        };
        if (r.kind == WRef::Struct)
            one(r);
        else
            for (const WRef &e : r.list)
                one(e);
    }
    else if (r.kind == WRef::Data)
        b = r.data;
    else if (r.kind == WRef::Str)
        b.assign(r.str.begin(), r.str.end() + 0), b.push_back(0);
    size = b.size();
    return b.data();
}

const WRef *Zone::GraphKid(const Node *c, uint32_t key)
{
    auto it = gmap.find(c);
    return it == gmap.end() || !it->second ? nullptr : it->second->kid(key);
}

bool Zone::Write(const std::vector<std::string> &strings, std::vector<WAsset> &list, std::vector<uint8_t> &zone)
{
    src = true;
    failed = false;
    error.clear();
    out.assign(52, 0);
    p = 52;
    memset(off, 0, sizeof(off));
    memset(peak, 0, sizeof(peak));
    stack.assign(1, 4);
    saved.clear();
    insStack.clear();
    // the asset list: script strings (pointers, then the strings), then each asset's type and header
    const uint32_t sc = (uint32_t)strings.size(), ac = (uint32_t)list.size();
    Alloc(4 * sc, 4);
    for (uint32_t i = 0; i < sc; ++i)
    {
        const uint32_t v = strings[i].empty() ? 0 : INL;
        out.insert(out.end(), (const uint8_t *)&v, (const uint8_t *)&v + 4);
    }
    for (const std::string &st : strings)
        if (!st.empty())
        {
            out.insert(out.end(), st.begin(), st.end());
            out.push_back(0);
            Alloc((uint32_t)st.size() + 1, 1);
        }
    assetArr = (uint32_t)(Alloc(0, 4) & 0xFFFFFFFFu);
    for (const WAsset &a : list)
    {
        const uint32_t t = (uint32_t)a.type;
        out.insert(out.end(), (const uint8_t *)&t, (const uint8_t *)&t + 4);
        out.insert(out.end(), (const uint8_t *)&INS, (const uint8_t *)&INS + 4);
    }
    assetInsOff.assign(ac, -1);
    off[4] = assetArr + 8 * ac;
    peak[4] = off[4] > peak[4] ? off[4] : peak[4];
    p = out.size();
    for (uint32_t i = 0; i < ac && !failed; ++i)
    {
        const int st = AssetStruct(list[i].type);
        if (st < 0)
        {
            Fail("an asset type this writer does not know: " + std::to_string(list[i].type));
            break;
        }
        cur = &list[i].ref;
        insert = true;
        const size_t depth = insStack.size();
        LoadType((uint16_t)st, 1, nullptr, nullptr);
        insert = false;
        if (insStack.size() > depth)
        {
            assetInsOff[i] = (int64_t)(uint32_t)insStack.back();
            insStack.pop_back();
        }
    }
    src = false;
    if (failed)
        return false;
    // the XFile header (size after it, external size, block sizes) and the asset list's counts
    uint32_t hdr[13] = {(uint32_t)(out.size() - 36), 0};
    for (int b = 0; b < 7; ++b)
        hdr[2 + b] = peak[b];
    hdr[9] = sc;
    hdr[10] = sc ? INL : 0;
    hdr[11] = ac;
    hdr[12] = ac ? INL : 0;
    memcpy(out.data(), hdr, sizeof(hdr));
    zone.swap(out);
    out.clear();
    return true;
}

std::vector<uint8_t> Zone::FastFile(const std::vector<uint8_t> &zone, uint32_t version)
{
    std::vector<uint8_t> f(12);
    memcpy(f.data(), "IWffu100", 8);
    memcpy(f.data() + 8, &version, 4);
    uLongf len = compressBound((uLong)zone.size());
    f.resize(12 + len);
    if (compress2(f.data() + 12, &len, zone.data(), (uLong)zone.size(), 9) != Z_OK)
        return {};
    f.resize(12 + len);
    return f;
}

WRef Zone::ToWriteNode(const Node *nd, bool embedded) const
{
    wnodes.emplace_back();
    WNode *w = &wnodes.back();
    w->type = nd->type;
    const T4Type &T = nd->T();
    if (!embedded)
    {
        size_t size = T.size;
        const TypeRule *tr = TypeRuleFor(nd->type);
        if (tr && tr->arraysizeField >= 0)
        {
            const T4Field &fl = kT4Fields[T.firstField + tr->arraysizeField];
            size = fl.off + ElemSize(fl) * (size_t)tr->arraysize(*nd);
        }
        w->bytes.assign(nd->data, nd->data + size);
    }
    for (const auto &k : nd->kids)
    {
        const T4Field &f = kT4Fields[T.firstField + (k.first >> 16)];
        if (f.ptr || f.ptrArray)
            w->kids.emplace_back(k.first, ToWrite(k.second, f.type));
        else if (k.second.kind == Ref::Struct && k.second.node)
            w->kids.emplace_back(k.first, ToWriteNode(k.second.node, true));
    }
    WRef r;
    r.kind = WRef::Struct;
    r.node = w;
    return r;
}

WRef Zone::ToWrite(const Ref &r0, int want) const
{
    WRef w;
    Ref r = r0;
    if (r.kind == Ref::Alias)
    {
        const uint32_t o = (r.alias - 1) & ((1u << 29) - 1);
        int idx = -1;
        auto ai = assetIns.find(o);
        if (ai != assetIns.end())
            idx = (int)ai->second;
        else
        {
            auto as = assetSlot.find(o);
            if (as != assetSlot.end())
                idx = (int)as->second;
        }
        if (idx >= 0 && ((r.alias - 1) >> 29) == 4)
        {
            w.kind = WRef::Asset;
            w.asset = idx;
            return w;
        }
        r = Deref(r, want);   // shared data: written again where this pointer is
        if (r.kind == Ref::Alias || r.kind == Ref::None)
            return w;
    }
    switch (r.kind)
    {
    case Ref::Struct:
        return r.node ? ToWriteNode(r.node, false) : w;
    case Ref::List:
        w.kind = WRef::List;
        for (const Ref &e : *r.list)
            w.list.push_back(ToWrite(e, want));
        return w;
    case Ref::Str:
        w.kind = WRef::Str;
        w.str = r.str;
        return w;
    case Ref::Data:
        w.kind = WRef::Data;
        if (r.data)
            w.data.assign(r.data, r.data + (size_t)r.count * (r.type == 0xFFFF ? 1 : kT4Types[r.type].size));
        return w;
    default:
        return w;
    }
}

} // namespace T4_NS
