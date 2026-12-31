// BOZportable: World at War assets as Black Ops ones - reads them from the player's World at War zones (t4 reader) and
// builds the Black Ops zone graph the writer emits (t5).
#pragma once
#include "t4_reader.h"
#include "t5_reader.h"
#include <map>
#include <string>
#include <vector>

namespace waw
{
// Black Ops' asset types (database/db_registry.h)
enum : int
{
    T5_PHYSPRESET = 1, T5_XANIM = 4, T5_XMODEL = 5, T5_MATERIAL = 6, T5_TECHSET = 7, T5_IMAGE = 8, T5_LOCALIZE = 23,
    T5_WEAPON = 24, T5_FX = 28
};
// World at War's
enum : int
{
    T4_XANIM = 4, T4_XMODEL = 5, T4_MATERIAL = 6, T4_TECHSET = 7, T4_IMAGE = 8, T4_LOCALIZE = 23, T4_WEAPON = 24, T4_FX = 26
};

class Converter
{
public:
    // the World at War zones to take assets from, searched in order
    void AddSource(const t4::Zone *z);

    // an asset of the zone being built (converted on first use, with what it needs): its index, or -1
    int Anim(const std::string &name);
    int Model(const std::string &name);
    // a material for a model or a weapon (until materials convert: a reference to the game's own of that name)
    int Material(const std::string &name);
    // a reference to an asset the game already has (in its own zones): a named stub the loader resolves
    int Stub(int t5type, const std::string &name);

    // the zone: script strings and assets, in the order they were made (what an asset names comes before it)
    std::vector<std::string> strings{""};
    std::vector<t5::WAsset> assets;
    std::vector<std::string> notes;   // what could not be converted, and why

    // a script string's index in the zone being built
    uint16_t String(const std::string &s);

    t5::WNode *New(const char *t5type, size_t bytes = 0);   // a node of the graph (bytes: 0 = the struct's size)

private:
    struct Found { const t4::Zone *z; const t4::Node *n; };
    Found Find(int t4type, const std::string &name);
    int Add(int t5type, t5::WNode *n, const std::string &name);
    void CopySame(const t4::Node &from, t5::WNode &to, uint32_t toBase, int toType);
    // a World at War pointer's numbers, as the Black Ops member's (same bytes); false if it holds none
    bool CopyData(const t4::Zone &z, const t4::Node &from, const char *f4, t5::WNode &to, const char *f5, int elem = 0);
    t5::WNode *Surface(const t4::Zone &z, const t4::Node &s);
    void Bounds(t5::WNode &model);

    std::vector<const t4::Zone *> sources;
    std::map<std::pair<int, std::string>, int> made;   // (Black Ops type, name) -> asset index
    std::map<std::string, uint16_t> stringIndex;
    std::deque<t5::WNode> pool;
};
} // namespace waw
