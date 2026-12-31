// (no include guard: included once per namespace - see t4_rules.h / t5_rules.h)
// BOZportable: what each World at War (T4) pointer holds and how many (used by t4_reader.cpp).
#include <functional>
#include <string>
#include <vector>

namespace T4_NS
{
using Count = std::function<int64_t(const Node &)>;
using CountAt = std::function<int64_t(const Node &, int)>;
using Cond = std::function<bool(const Node &)>;

struct Zone::Rule
{
    bool never = false;     // never in the file (set at load, or not loaded at all)
    bool runtime = false;   // allocated at load in a runtime block: not in the file
    bool ptrs = false;      // (the reader's own: an array of pointers)
    int block = -1;         // the block it loads into
    uint32_t align = 0;
    Cond cond;              // loaded only when this holds (for unions: the member that is there)
    Count count;            // how many it points at
    CountAt countAt;        // per element of a pointer array field
};
using Rule = Zone::Rule;

using Custom = std::function<Ref(Zone &, Node *)>;
struct TypeRule
{
    int block = -1;           // the block a pointed-to instance goes to (0: an asset's own struct)
    int arraysizeField = -1;  // a variable trailing array: this field, arraysize() elements
    Count arraysize;
    Custom custom;            // read by hand
    std::vector<int> interleave;   // these array members load element by element: a[0] b[0] .. a[1] b[1] ..
    int interleaveCount = 0;
};

const Rule *RuleFor(int type, int field);
const TypeRule *TypeRuleFor(int type);
const std::vector<int> &FieldOrder(int type);
int AssetStruct(int assetType);   // the struct an asset type's header names, or -1
} // namespace T4_NS
