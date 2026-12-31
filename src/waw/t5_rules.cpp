// BOZportable: the Black Ops (T5) zone rules for the asset types the World at War converter writes - weapons, models,
// animations, materials, images and localized strings, and references to the game's own techsets, effects and
// physics presets. Read from the engine's loader (database/db_load.cpp); checked by walking zones end to end.
#include "t5_rules.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>

namespace t5
{
namespace
{
#include "t4_rules_common.inc"

namespace
{
void Build(Rules &R)
{
    auto never = [&](const char *t, const char *fl) { F(R, t, fl).never = true; };
    auto count = [&](const char *t, const char *fl, Count c) { F(R, t, fl).count = std::move(c); };
    auto cond = [&](const char *t, const char *fl, Cond c) { F(R, t, fl).cond = std::move(c); };
    auto cnt = [&](const char *t, const char *fl, const char *n) { F(R, t, fl).count = C(n); };
    auto align = [&](const char *t, const char *fl, uint32_t a) { F(R, t, fl).align = a; };

    // ---- techniques (the game's own: a zone of ours only names them)
    T(R, "MaterialTechnique").arraysizeField = FieldIndex(Ty("MaterialTechnique"), "passArray");
    T(R, "MaterialTechnique").arraysize = C("passCount");
    R.order[Ty("MaterialTechnique")] = {"passArray", "name"};
    count("MaterialPass", "localArgs", [](const Node &c) { return f(c, "perPrimArgCount") + f(c, "perObjArgCount") + f(c, "stableArgCount"); });
    cond("MaterialArgumentDef", "literalConst", [](const Node &c) { const int64_t t = pf(c, "type"); return t == 1 || t == 7; });
    count("MaterialArgumentDef", "literalConst", Fixed(4));
    never("MaterialVertexStreamRouting", "decl");
    never("MaterialVertexShaderProgram", "vs");
    never("MaterialPixelShaderProgram", "ps");
    cnt("GfxVertexShaderLoadDef", "program", "programSize");
    cnt("GfxPixelShaderLoadDef", "program", "programSize");

    // ---- materials, images
    cnt("Material", "textureTable", "textureCount");
    cnt("Material", "localConstantTable", "constantCount");
    align("Material", "localConstantTable", 16);
    cnt("Material", "stateBitsTable", "stateBitsCount");
    cond("MaterialTextureDefInfo", "image", [](const Node &c) { return pf(c, "semantic") != 11; });
    cond("MaterialTextureDefInfo", "water", [](const Node &c) { return pf(c, "semantic") == 11; });
    R.order[Ty("GfxImage")] = {"name", "texture"};
    cond("GfxTexture", "loadDef", Always);
    F(R, "GfxTexture", "loadDef").block = 0;
    T(R, "GfxImageLoadDef").arraysizeField = FieldIndex(Ty("GfxImageLoadDef"), "data");
    T(R, "GfxImageLoadDef").arraysize = C("resourceSize");

    // ---- effects (the game's own: named only)
    count("FxEffectDef", "elemDefsEA", [](const Node &c) { return f(c, "elemDefCountEmission") + f(c, "elemDefCountOneShot") + f(c, "elemDefCountLooping"); });
    count("FxElemDef", "velSamples", [](const Node &c) { return f(c, "velIntervalCount") + 1; });
    count("FxElemDef", "visSamples", [](const Node &c) { return f(c, "visStateIntervalCount") + 1; });
    auto ELEM = [](const Node &c) { return up(c, "FxElemDef").i("elemType"); };
    auto VCOUNT = [](const Node &c) { return up(c, "FxElemDef").i("visualCount"); };
    cond("FxElemDefVisuals", "markArray", [=](const Node &c) { return ELEM(c) == 11; });
    count("FxElemDefVisuals", "markArray", VCOUNT);
    cond("FxElemDefVisuals", "array", [=](const Node &c) { return ELEM(c) != 11 && VCOUNT(c) > 1; });
    count("FxElemDefVisuals", "array", VCOUNT);
    cond("FxElemDefVisuals", "instance", [=](const Node &c) { return ELEM(c) != 11 && VCOUNT(c) <= 1; });
    cond("FxElemVisuals", "model", [=](const Node &c) { return ELEM(c) == 7; });
    cond("FxElemVisuals", "effectDef", [=](const Node &c) { return ELEM(c) == 12; });
    cond("FxElemVisuals", "soundName", [=](const Node &c) { return ELEM(c) == 10; });
    cond("FxElemVisuals", "material", [=](const Node &c) {
        const int64_t e = ELEM(c);
        return e != 7 && e != 12 && e != 10 && e != 8 && e != 9; });
    cond("FxEffectDefRef", "name", Always);
    cnt("FxTrailDef", "vertsEA", "vertCount");
    cnt("FxTrailDef", "indsEA", "indCount");

    // ---- models
    auto NB = [](const Node &c) { return f(c, "numBones") - f(c, "numRootBones"); };
    cnt("XModel", "localBoneNames", "numBones");
    count("XModel", "localParentList", NB);
    count("XModel", "localQuats", [=](const Node &c) { return NB(c) * 4; });
    count("XModel", "localTrans", [=](const Node &c) { return NB(c) * 4; });
    cnt("XModel", "partClassification", "numBones");
    cnt("XModel", "baseMat", "numBones");
    cnt("XModel", "surfs", "numsurfs");
    cnt("XModel", "materialHandles", "numsurfs");
    cnt("XModel", "collSurfs", "numCollSurfs");
    cnt("XModel", "localBoneInfo", "numBones");
    cnt("XModel", "collmaps", "numCollmaps");
    count("XModelStreamInfo", "highMipBounds", [](const Node &c) { return up(c, "XModel").i("numsurfs"); });
    R.order[Ty("XSurface")] = {"vertInfo", "verts0", "vertList", "triIndices"};
    cnt("XSurface", "verts0", "vertCount");
    align("XSurface", "verts0", 16);
    cnt("XSurface", "vertList", "vertListCount");
    count("XSurface", "triIndices", [](const Node &c) { return 3 * f(c, "triCount"); });
    align("XSurface", "triIndices", 16);
    count("XSurfaceVertexInfo", "vertsBlend", [](const Node &c) {
        return f(c, "vertCount", 0) + 3 * f(c, "vertCount", 1) + 5 * f(c, "vertCount", 2) + 7 * f(c, "vertCount", 3); });
    count("XSurfaceVertexInfo", "tensionData", [](const Node &c) {
        return 12 * (f(c, "vertCount", 0) + f(c, "vertCount", 1) + f(c, "vertCount", 2) + f(c, "vertCount", 3)); });
    cnt("XSurfaceCollisionTree", "nodes", "nodeCount");
    align("XSurfaceCollisionTree", "nodes", 16);
    cnt("XSurfaceCollisionTree", "leafs", "leafCount");
    cnt("XModelCollSurf_s", "collTris", "numCollTris");
    cnt("PhysGeomList", "geoms", "count");

    // ---- animations
    R.order[Ty("XAnimParts")] = {"name", "names", "notify", "deltaPart", "dataByte", "dataShort", "dataInt", "randomDataShort",
                                 "randomDataByte", "randomDataInt", "indices"};
    count("XAnimParts", "names", [](const Node &c) { return f(c, "boneCount", 9); });
    cnt("XAnimParts", "notify", "notifyCount");
    count("XAnimParts", "deltaPart", Fixed(1));
    cnt("XAnimParts", "dataByte", "dataByteCount");
    cnt("XAnimParts", "dataShort", "dataShortCount");
    cnt("XAnimParts", "dataInt", "dataIntCount");
    cnt("XAnimParts", "randomDataShort", "randomDataShortCount");
    cnt("XAnimParts", "randomDataByte", "randomDataByteCount");
    cnt("XAnimParts", "randomDataInt", "randomDataIntCount");
    cond("XAnimIndices", "_1", [](const Node &c) { return pf(c, "numframes") < 256; });
    count("XAnimIndices", "_1", [](const Node &c) { return pf(c, "indexCount"); });
    cond("XAnimIndices", "_2", [](const Node &c) { return pf(c, "numframes") >= 256; });
    count("XAnimIndices", "_2", [](const Node &c) { return pf(c, "indexCount"); });
    never("XAnimIndices", "data");
    T(R, "XAnimPartTrans").custom = LoadPartTrans;
    T(R, "XAnimDeltaPartQuat").custom = LoadDeltaQuat;

    // ---- weapons
    R.order[Ty("WeaponVariantDef")] = {"...", "szAltWeaponName", "szXAnims"};   // the alternate's name loads first
    count("WeaponVariantDef", "szXAnims", Fixed(66));
    count("WeaponVariantDef", "hideTags", Fixed(32));
    count("WeaponDef", "gunXModel", Fixed(16));
    count("WeaponDef", "notetrackSoundMapKeys", Fixed(20));
    count("WeaponDef", "notetrackSoundMapValues", Fixed(20));
    count("WeaponDef", "bounceSound", Fixed(31));
    count("WeaponDef", "worldModel", Fixed(16));
    count("WeaponDef", "parallelBounce", Fixed(31));
    count("WeaponDef", "perpendicularBounce", Fixed(31));
    count("WeaponDef", "locationDamageMultipliers", Fixed(19));
    // both knot arrays are as long as accuracyGraphKnotCount
    F(R, "WeaponDef", "accuracyGraphKnots").countAt = [](const Node &c, int i) { return f(c, "accuracyGraphKnotCount", i); };
    F(R, "WeaponDef", "originalAccuracyGraphKnots").countAt = [](const Node &c, int i) { return f(c, "accuracyGraphKnotCount", i); };
    {
        const int w = Ty("WeaponDef");
        T(R, "WeaponDef").interleave = {FieldIndex(w, "accuracyGraphName"), FieldIndex(w, "accuracyGraphKnots"),
                                        FieldIndex(w, "originalAccuracyGraphKnots")};
        T(R, "WeaponDef").interleaveCount = 2;
    }

    // ---- memory blocks: asset structs go to the temp block, what they point at to the virtual one
    for (const char *t : {"PhysPreset", "PhysConstraints", "XAnimParts", "XModel", "Material", "MaterialTechniqueSet", "GfxImage",
                          "LocalizeEntry", "WeaponVariantDef", "FxEffectDef"})
        T(R, t).block = 0;
}
} // namespace

int AssetStruct(int a)
{
    static const char *names[] = {nullptr, "PhysPreset", "PhysConstraints", nullptr, "XAnimParts", "XModel", "Material",
        "MaterialTechniqueSet", "GfxImage", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        nullptr, nullptr, nullptr, nullptr, nullptr, "LocalizeEntry", "WeaponVariantDef", nullptr, nullptr, nullptr,
        "FxEffectDef"};
    if (a < 0 || a >= (int)(sizeof(names) / sizeof(names[0])) || !names[a])
        return -1;
    return TypeIndex(names[a]);
}
} // namespace t5
