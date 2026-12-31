// BOZportable: World at War assets as Black Ops ones - reads them from the player's World at War zones (t4 reader) and
// builds the Black Ops zone graph the writer emits (t5).
#pragma once
#include "t4_reader.h"
#include "t5_reader.h"
#include <functional>
#include <map>
#include <set>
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

// a Black Ops material on the techset a converted material uses: what Black Ops needs that World at War's material
// cannot say (the state bits for each of its techniques, the constants and textures the techset reads)
struct MaterialTemplate
{
    std::vector<uint8_t> material;            // the Material struct (stateBitsEntry .. maxStreamedMips are taken)
    struct Texture { std::vector<uint8_t> def; std::string image; };   // MaterialTextureDef, and its image's name
    std::vector<Texture> textures;
    std::vector<uint8_t> constants;           // MaterialConstantDef[]
    std::vector<uint8_t> stateBits;           // GfxStateBits[]
};

// an image the converted zone streams from the mod's images folder, and where World at War keeps its pixels
struct ImageFile
{
    std::string name;
    const t4::Zone *zone;
    const t4::Node *image;   // World at War's GfxImage
};

// a template from a Black Ops zone's materials: one on the techset, of the wanted name if there is one
bool TemplateFromZone(const t5::Zone &zone, const std::string &techset, const std::string &want, MaterialTemplate &out);

class Converter
{
public:
    // the Black Ops material to take a techset's state and layout from (the game's own; a test's reference zone):
    // one on that techset, preferably of the same name or kind (a HUD icon for a HUD icon)
    std::function<bool(const std::string &techset, const std::string &name, MaterialTemplate &out)> materialTemplate;
    std::vector<ImageFile> images;   // the .iwi files the zone needs (written by the caller)
    // whether the game has an asset of its own by this name (then the zone names it rather than converting World at
    // War's); unset: it has none
    std::function<bool(int t5type, const std::string &name)> gameHas;
    // Black Ops' index of a player animation type (the game's playeranimtypes list); unset: 0
    std::function<int(const std::string &name)> playerAnimType;

    // the World at War zones to take assets from, searched in order
    void AddSource(const t4::Zone *z);

    // an asset of the zone being built (converted on first use, with what it needs): its index, or -1
    int Anim(const std::string &name);
    int Model(const std::string &name);
    // a material: converted from World at War's (models hold theirs inline), or a reference to the game's own
    int Material(const std::string &name, const t4::Zone *z = nullptr, const t4::Node *m = nullptr);
    int Image(const t4::Zone &z, const t4::Node &image);
    // a World at War weapon (by its own name), as the port's (waw_<name>), with everything it names
    int Weapon(const std::string &t4name);
    // a localized string: World at War's by its name (value empty), or this value
    int Localize(const std::string &name, const std::string &value = "");
    // the World at War weapon that becomes this port weapon, or ""
    std::string T4WeaponFor(const std::string &portName);
    // a reference to an asset the game already has (in its own zones): a named stub the loader resolves
    int Stub(int t5type, const std::string &name);

    // the zone: script strings and assets, in the order they were made (what an asset names comes before it)
    std::vector<std::string> strings{""};
    std::vector<t5::WAsset> assets;
    std::vector<std::string> notes;   // what could not be converted, and why
    // the sound aliases the converted assets name (weapon sounds, notetracks): World at War's, to convert (waw_sound.h)
    std::set<std::string> soundNames;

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
