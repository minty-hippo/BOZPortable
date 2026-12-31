// BOZportable: the zone rules' shared part (included by t4_rules.cpp and t5_rules.cpp inside their namespace, after an
// anonymous namespace has opened): rule tables, the helpers the rules use, the animation parts read by hand, and the
// lookups the reader calls. Each includer defines Build(Rules &) and AssetStruct().
struct Rules
{
    std::map<std::pair<int, int>, Rule> field;
    std::map<int, TypeRule> type;
    std::map<int, std::vector<std::string>> order;
    std::vector<std::unique_ptr<std::vector<int>>> orderCache;
    std::vector<std::vector<int> *> orderOf;
};

int Ty(const char *t)
{
    const int i = TypeIndex(t);
    if (i < 0)
    {
        fprintf(stderr, "t4 rules: no type %s\n", t);
        abort();
    }
    return i;
}
Rule &F(Rules &R, const char *t, const char *f)
{
    const int ti = Ty(t), fi = FieldIndex(ti, f);
    if (fi < 0)
    {
        fprintf(stderr, "t4 rules: no field %s.%s\n", t, f);
        abort();
    }
    return R.field[{ti, fi}];
}
TypeRule &T(Rules &R, const char *t) { return R.type[Ty(t)]; }

// numbers of a struct, its parent, or an enclosing struct
int64_t f(const Node &c, const char *n, int i = 0) { return c.i(n, i); }
int64_t pf(const Node &c, const char *n) { return c.parent->i(n); }
const Node &up(const Node &c, const char *t)
{
    const Node *u = c.up(t);
    if (!u)
    {
        fprintf(stderr, "t4 rules: %s has no enclosing %s\n", c.T().name, t);
        abort();
    }
    return *u;
}
Count C(const char *n) { return [n](const Node &c) { return f(c, n); }; }
Count Fixed(int64_t v) { return [v](const Node &) { return v; }; }
const Cond Always = [](const Node &) { return true; };

Ref LoadPartTrans(Zone &z, Node *parent)
{
    // size, smallTrans; then either one vec3, or bounds + a frames pointer + (size + 1) frame indices, then the frames
    const uint64_t at = z.Alloc(0, 4);
    const uint8_t *head = z.Read(4);
    uint16_t size;
    memcpy(&size, head, 2);
    const bool shortIdx = head[2] != 0;
    if (size == 0)
    {
        z.Read(12);
        z.Grow(at, 16);
        return Ref{};
    }
    const uint8_t *hdr = z.Read(28);
    const bool smallIdx = up(*parent, "XAnimParts").i("numframes") < 256;
    const uint32_t n = (size + 1u) * (smallIdx ? 1 : 2);
    z.Read(n);
    z.Grow(at, 4 + 28 + n);
    uint32_t fp;
    memcpy(&fp, hdr + 24, 4);
    if (fp == 0xFFFFFFFFu || fp == 0xFFFFFFFEu)
    {
        const uint32_t bytes = (size + 1u) * (shortIdx ? 3 : 6);
        z.Alloc(bytes, shortIdx ? 1 : 4);
        z.Read(bytes);
    }
    return Ref{};
}
Ref LoadDeltaQuat(Zone &z, Node *parent)
{
    const uint64_t at = z.Alloc(0, 4);
    const uint8_t *head = z.Read(4);
    uint16_t size;
    memcpy(&size, head, 2);
    if (size == 0)
    {
        z.Read(4);
        z.Grow(at, 8);
        return Ref{};
    }
    const uint8_t *hdr = z.Read(4);
    const bool smallIdx = up(*parent, "XAnimParts").i("numframes") < 256;
    const uint32_t n = (size + 1u) * (smallIdx ? 1 : 2);
    z.Read(n);
    z.Grow(at, 8 + n);
    uint32_t fp;
    memcpy(&fp, hdr, 4);
    if (fp == 0xFFFFFFFFu || fp == 0xFFFFFFFEu)
    {
        z.Alloc((size + 1u) * 4, 4);
        z.Read((size + 1u) * 4);
    }
    return Ref{};
}

void Build(Rules &R);

Rules &All()
{
    static Rules *r = [] {
        Rules *x = new Rules;
        Build(*x);
        return x;
    }();
    return *r;
}
} // namespace

const Rule *RuleFor(int type, int field)
{
    Rules &R = All();
    auto it = R.field.find({type, field});
    return it == R.field.end() ? nullptr : &it->second;
}
const TypeRule *TypeRuleFor(int type)
{
    Rules &R = All();
    auto it = R.type.find(type);
    return it == R.type.end() ? nullptr : &it->second;
}

// the order a struct's members load in: as declared, or as its rule says
const std::vector<int> &FieldOrder(int type)
{
    Rules &R = All();
    if (R.orderOf.empty())
        R.orderOf.assign(4096, nullptr);
    if (R.orderOf[type])
        return *R.orderOf[type];
    const T4Type &t = TypeAt(type);
    auto out = std::make_unique<std::vector<int>>();
    auto it = R.order.find(type);
    auto idx = [&](const std::string &n) {
        const int fi = FieldIndex(type, n.c_str());
        if (fi < 0)
        {
            fprintf(stderr, "t4 rules: no field %s.%s\n", t.name, n.c_str());
            abort();
        }
        return fi;
    };
    if (it == R.order.end())
        for (int i = 0; i < t.fieldCount; ++i)
            out->push_back(i);
    else if (!it->second.empty() && it->second[0] == "...")
    {
        // these, in this order, where the first of them is declared; the rest as declared
        std::vector<int> group;
        for (size_t i = 1; i < it->second.size(); ++i)
            group.push_back(idx(it->second[i]));
        for (int i = 0; i < t.fieldCount; ++i)
        {
            bool in = false;
            for (int g : group)
                in |= g == i;
            if (i == group[0])
                out->insert(out->end(), group.begin(), group.end());
            else if (!in)
                out->push_back(i);
        }
    }
    else
        for (const auto &n : it->second)   // only these, in this order
            out->push_back(idx(n));
    R.orderOf[type] = out.get();
    R.orderCache.push_back(std::move(out));
    return *R.orderOf[type];
}

