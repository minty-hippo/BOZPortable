// (no include guard: included once per namespace - see t4_reader.h / t5_reader.h)
// BOZportable: a reader for World at War (T4) fastfiles, so the player's own World at War install can supply its
// zombie weapons (mods/waw). It walks a zone the way the game's loader does, struct by struct, and keeps what it read
// as a graph: every struct, string and array, and what each pointer names - data loaded inline, or data loaded
// earlier, found from where the loader would have placed it in its memory blocks.
//
// The structs' sizes and field offsets are the game's 32-bit layouts (t4_layout.inc); which pointer holds what, and
// how many, is in t4_rules.cpp.
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

namespace T4_NS
{
struct T4Type
{
    const char *name;
    uint32_t size, align;
    uint8_t kind;   // 0 primitive / typedef, 1 struct, 2 union
    char prim;      // primitives: 'S' signed, 'U' unsigned, 'F' float
    uint16_t firstField, fieldCount;
};
struct T4Field
{
    const char *name;
    uint32_t off, fsize;
    uint16_t type;     // the base type: what a pointer points at, or the embedded type
    uint8_t ptr;       // 0 embedded, 1 pointer, 2 pointer to pointers
    uint8_t ptrArray;  // pointer to a fixed array (const float (*x)[4]): its element count, else 0
    uint8_t isArray;   // declared as an array: fsize / element size elements
};

struct Node;
// what a pointer (or an embedded member) holds
struct Ref
{
    enum Kind : uint8_t { None, Struct, List, Str, Data, Alias } kind = None;
    Node *node = nullptr;              // Struct
    std::vector<Ref> *list = nullptr;  // List: a pointer array, or several structs
    const char *str = nullptr;         // Str (in the zone's data)
    const uint8_t *data = nullptr;     // Data
    uint32_t count = 0;                // Data: elements; List: -
    uint16_t type = 0;                 // Data: element type
    uint32_t alias = 0;                // Alias: the pointer's value
};

struct Node
{
    uint16_t type;
    const uint8_t *data;   // the struct's bytes (in the zone's data)
    Node *parent;
    uint8_t block;
    uint32_t addr;         // where the loader placed it (-1: nowhere it can be named)
    std::vector<std::pair<uint32_t, Ref>> kids;   // (field << 16 | element, what it holds)

    const T4Type &T() const;
    const Ref *kid(const char *field, int i = 0) const;
    int64_t i(const char *field, int idx = 0) const;   // a number field
    float f(const char *field, int idx = 0) const;
    const Node *up(const char *type) const;           // itself or the nearest enclosing struct of that type
    Node sub(const char *field) const;                // an embedded struct, as a node (for reading)
};

struct Asset
{
    int type;
    Node *node;
};

class Zone
{
public:
    // a zone file (decompressed here), or false (with why in error)
    bool Load(const std::string &path);
    bool LoadData(std::vector<uint8_t> &&decompressed);
    std::string error;

    std::vector<std::string> scriptStrings;
    std::vector<Asset> assets;
    std::vector<size_t> assetPos;   // where each asset starts in the data (for diagnostics)

    // what a reference names: an alias followed to the data it names (through any pointer it names)
    Ref Deref(const Ref &r) const;
    Ref Get(const Node *n, const char *field, int i = 0) const;
    const char *Str(const Node *n, const char *field, int i = 0) const;   // a string field ("" if none)
    const char *NameOf(const Ref &r) const;                                // an asset's name, without a leading ','

    // the walk
    struct Rule;
    const uint8_t *d = nullptr;
    size_t n = 0, p = 0;
private:
    std::vector<uint8_t> buf;
    uint32_t off[7] = {};
    std::vector<uint8_t> stack;
    std::vector<uint32_t> saved;
    bool insert = false;
    std::vector<uint64_t> insStack;
    std::deque<Node> nodes;
    std::deque<std::vector<Ref>> lists;
    std::unordered_map<uint64_t, Node *> atAddr;
    std::unordered_map<uint64_t, const char *> strs;
    struct Slot { std::vector<Ref> *list; Node *node; uint32_t key; Ref ins; };
    std::unordered_map<uint64_t, Slot> slots;
    std::unordered_map<uint32_t, uint32_t> assetSlot;
    bool failed = false;

public:
    // used by the rules (t4_rules.cpp)
    const uint8_t *Read(size_t bytes);
    uint64_t Alloc(uint32_t size, uint32_t align);
    void Push(uint8_t block);
    void Pop();
    void Grow(uint64_t at, uint32_t bytes) { off[at >> 32] += bytes; }
    void Fail(const std::string &why);
private:
    Ref LoadType(uint16_t type, uint32_t count, Node *parent, const Rule *rule);
    Ref LoadType2(uint16_t type, uint32_t count, Node *parent, const Rule *rule);
    void Fields(uint16_t type, Node *c, int skipField, int trailField, uint16_t trailType, uint32_t trailCount);
    void Member(uint16_t type, int field, Node *c, uint32_t fieldOff, int idx, bool trailing, uint16_t trailType, int only = -1);
    Ref Pointer(uint16_t target, uint32_t value, Node *c, int field, const Rule *rule, int elem);
    Node *NewNode(uint16_t type, const uint8_t *data, Node *parent, uint64_t at);
};

int TypeIndex(const char *name);
int FieldIndex(int type, const char *name);
const T4Type &TypeAt(int i);
const T4Field &FieldAt(int i);
} // namespace T4_NS
