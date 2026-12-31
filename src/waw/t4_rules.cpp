// BOZportable: the World at War (T4) zone rules - what each pointer holds and how many, which block it loads into,
// and the order a struct's members load in. Our own reading of the format, checked by walking the game's zones end
// to end.
#include "t4_rules.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>

namespace t4
{
namespace
{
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
    const bool small = head[2] != 0;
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
        const uint32_t bytes = (size + 1u) * (small ? 3 : 6);
        z.Alloc(bytes, small ? 1 : 4);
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

void Build(Rules &R)
{
    auto never = [&](const char *t, const char *fl) { F(R, t, fl).never = true; };
    auto count = [&](const char *t, const char *fl, Count c) { F(R, t, fl).count = std::move(c); };
    auto cond = [&](const char *t, const char *fl, Cond c) { F(R, t, fl).cond = std::move(c); };
    auto cnt = [&](const char *t, const char *fl, const char *n) { F(R, t, fl).count = C(n); };

    // ---- techniques
    never("MaterialTechniqueSet", "remappedTechniqueSet");
    T(R, "MaterialTechnique").arraysizeField = FieldIndex(Ty("MaterialTechnique"), "passArray");
    T(R, "MaterialTechnique").arraysize = C("passCount");
    R.order[Ty("MaterialTechnique")] = {"passArray", "name"};
    count("MaterialPass", "args", [](const Node &c) { return f(c, "perPrimArgCount") + f(c, "perObjArgCount") + f(c, "stableArgCount"); });
    cond("MaterialArgumentDef", "literalConst", [](const Node &c) { const int64_t t = pf(c, "type"); return t == 1 || t == 7; });
    never("MaterialVertexStreamRouting", "decl");
    never("MaterialVertexShaderProgram", "vs");
    never("MaterialPixelShaderProgram", "ps");
    cnt("GfxVertexShaderLoadDef", "program", "programSize");
    cnt("GfxPixelShaderLoadDef", "program", "programSize");

    // ---- materials, images
    cnt("Material", "textureTable", "textureCount");
    cnt("Material", "constantTable", "constantCount");
    cnt("Material", "stateBitsTable", "stateBitsCount");
    cond("MaterialTextureDefInfo", "image", [](const Node &c) { return pf(c, "semantic") != 0xB; });
    cond("MaterialTextureDefInfo", "water", [](const Node &c) { return pf(c, "semantic") == 0xB; });
    count("water_t", "H0", [](const Node &c) { return f(c, "N") * f(c, "M"); });
    count("water_t", "wTerm", [](const Node &c) { return f(c, "N") * f(c, "M"); });
    R.order[Ty("GfxImage")] = {"name", "texture"};
    cond("GfxTexture", "loadDef", Always);
    T(R, "GfxImageLoadDef").arraysizeField = FieldIndex(Ty("GfxImageLoadDef"), "data");
    T(R, "GfxImageLoadDef").arraysize = C("resourceSize");

    // ---- effects
    count("FxEffectDef", "elemDefs", [](const Node &c) { return f(c, "elemDefCountEmission") + f(c, "elemDefCountLooping") + f(c, "elemDefCountOneShot"); });
    count("FxElemDef", "velSamples", [](const Node &c) { return f(c, "velIntervalCount") + 1; });
    count("FxElemDef", "visSamples", [](const Node &c) { return f(c, "visStateIntervalCount") + 1; });
    auto ELEM = [](const Node &c) { return up(c, "FxElemDef").i("elemType"); };
    auto VCOUNT = [](const Node &c) { return up(c, "FxElemDef").i("visualCount"); };
    cond("FxElemDefVisuals", "markArray", [=](const Node &c) { return ELEM(c) == 10; });
    count("FxElemDefVisuals", "markArray", VCOUNT);
    cond("FxElemDefVisuals", "array", [=](const Node &c) { return ELEM(c) != 10 && VCOUNT(c) > 1; });
    count("FxElemDefVisuals", "array", VCOUNT);
    cond("FxElemDefVisuals", "instance", [=](const Node &c) { return ELEM(c) != 10 && VCOUNT(c) <= 1; });
    cond("FxElemVisuals", "material", [=](const Node &c) { return ELEM(c) >= 0 && ELEM(c) <= 5; });
    cond("FxElemVisuals", "model", [=](const Node &c) { return ELEM(c) == 6; });
    cond("FxElemVisuals", "effectDef", [=](const Node &c) { return ELEM(c) == 11; });
    cond("FxElemVisuals", "soundName", [=](const Node &c) { return ELEM(c) == 9; });
    cond("FxEffectDefRef", "name", Always);
    cnt("FxTrailDef", "verts", "vertCount");
    cnt("FxTrailDef", "inds", "indCount");

    // ---- models
    auto NB = [](const Node &c) { return f(c, "numBones") - f(c, "numRootBones"); };
    cnt("XModel", "boneNames", "numBones");
    count("XModel", "parentList", NB);
    count("XModel", "quats", NB);
    count("XModel", "trans", [=](const Node &c) { return NB(c) * 4; });
    cnt("XModel", "partClassification", "numBones");
    cnt("XModel", "baseMat", "numBones");
    cnt("XModel", "surfs", "numsurfs");
    cnt("XModel", "materialHandles", "numsurfs");
    cnt("XModel", "collSurfs", "numCollSurfs");
    cnt("XModel", "boneInfo", "numBones");
    cnt("PhysGeomList", "geoms", "count");
    cnt("BrushWrapper", "sides", "numsides");
    cnt("BrushWrapper", "baseAdjacentSide", "totalEdgeCount");
    cnt("BrushWrapper", "verts", "numverts");
    cnt("BrushWrapper", "planes", "numsides");
    R.order[Ty("XSurface")] = {"zoneHandle", "vertInfo", "verts0", "vertList", "triIndices"};
    cnt("XSurface", "verts0", "vertCount");
    never("XSurface", "vb0");
    cnt("XSurface", "vertList", "vertListCount");
    cnt("XSurface", "triIndices", "triCount");
    never("XSurface", "indexBuffer");
    count("XSurfaceVertexInfo", "vertsBlend", [](const Node &c) {
        return f(c, "vertCount", 0) + 3 * f(c, "vertCount", 1) + 5 * f(c, "vertCount", 2) + 7 * f(c, "vertCount", 3); });
    cnt("XSurfaceCollisionTree", "nodes", "nodeCount");
    cnt("XSurfaceCollisionTree", "leafs", "leafCount");
    cnt("XModelCollSurf_s", "collTris", "numCollTris");

    // ---- impact effects
    count("FxImpactTable", "table", Fixed(16));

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
    T(R, "XAnimPartTrans").custom = LoadPartTrans;
    T(R, "XAnimDeltaPartQuat").custom = LoadDeltaQuat;

    // ---- weapons
    R.order[Ty("WeaponDef")] = {"...", "aiVsAiAccuracyGraphName", "aiVsAiAccuracyGraphKnots", "originalAiVsAiAccuracyGraphKnots",
                                "aiVsPlayerAccuracyGraphName", "aiVsPlayerAccuracyGraphKnots", "originalAiVsPlayerAccuracyGraphKnots"};
    count("WeaponDef", "bounceSound", Fixed(31));
    cnt("WeaponDef", "aiVsAiAccuracyGraphKnots", "aiVsAiAccuracyGraphKnotCount");
    cnt("WeaponDef", "originalAiVsAiAccuracyGraphKnots", "aiVsAiAccuracyGraphKnotCount");
    cnt("WeaponDef", "aiVsPlayerAccuracyGraphKnots", "aiVsPlayerAccuracyGraphKnotCount");
    cnt("WeaponDef", "originalAiVsPlayerAccuracyGraphKnots", "aiVsPlayerAccuracyGraphKnotCount");
    cond("SndAliasCustom", "name", Always);

    // ---- sounds
    cnt("snd_alias_list_t", "head", "count");
    cond("SoundFileRef", "loadSnd", [](const Node &c) { return pf(c, "type") == 1; });
    cond("SoundFileRef", "streamSnd", [](const Node &c) { return pf(c, "type") != 1; });
    cnt("snd_asset", "data", "data_size");
    cnt("PrimedSound", "buffer", "size");

    // ---- world: lights, paths, entities, raw files
    cnt("ComWorld", "primaryLights", "primaryLightCount");
    cnt("ComWorld", "waterCells", "numWaterCells");
    cnt("ComWorld", "burnableCells", "numBurnableCells");
    count("ComBurnableCell", "data", Fixed(32));
    for (const char *x : {"nodes", "basenodes", "chainNodeForNode", "nodeForChainNode"})
        cnt("PathData", x, "nodeCount");
    cnt("PathData", "pathVis", "visBytes");
    cnt("PathData", "nodeTree", "nodeTreeCount");
    never("pathnode_t", "transient");
    cnt("pathnode_constant_t", "Links", "totalLinkCount");
    never("pathnode_dynamic_t", "pOwner");
    cond("pathnode_tree_info_t", "child", [](const Node &c) { return pf(c, "axis") >= 0; });
    cond("pathnode_tree_info_t", "s", [](const Node &c) { return pf(c, "axis") < 0; });
    cnt("pathnode_tree_nodes_t", "nodes", "nodeCount");
    cnt("MapEnts", "entityString", "numEntityChars");
    count("RawFile", "buffer", [](const Node &c) { return f(c, "len") + 1; });
    count("StringTable", "values", [](const Node &c) { return f(c, "columnCount") * f(c, "rowCount"); });

    // ---- the map's renderer world
    auto GW = [](const Node &c) -> const Node & { return up(c, "GfxWorld"); };
    auto CELLS = [=](const Node &c) { return GW(c).sub("dpvsPlanes").i("cellCount"); };
    auto DYN = [=](const Node &c, int k) { return GW(c).sub("dpvsDyn").i("dynEntClientCount", k); };
    auto NONSUN = [=](const Node &c) { return GW(c).i("primaryLightCount") - GW(c).i("sunPrimaryLightIndex") - 1; };
    R.order[Ty("GfxWorld")] = {"...", "materialMemory", "vd", "vld"};
    static const char *gw[][2] = {{"indices", "indexCount"}, {"skyStartSurfs", "skySurfCount"},
        {"reflectionProbes", "reflectionProbeCount"}, {"reflectionProbeTextures", "reflectionProbeCount"},
        {"coronas", "coronaCount"}, {"lightmaps", "lightmapCount"}, {"lightmapPrimaryTextures", "lightmapCount"},
        {"lightmapSecondaryTextures", "lightmapCount"}, {"models", "modelCount"}, {"materialMemory", "materialMemoryCount"},
        {"shadowGeom", "primaryLightCount"}, {"lightRegion", "primaryLightCount"}, {"worldLodChains", "worldLodChainCount"},
        {"worldLodInfos", "worldLodInfoCount"}, {"worldLodSurfaces", "worldLodSurfaceCount"}};
    for (auto &x : gw)
        cnt("GfxWorld", x[0], x[1]);
    count("GfxWorld", "cells", CELLS);
    count("GfxWorld", "cellCasterBits", [=](const Node &c) { return CELLS(c) * ((CELLS(c) + 31) / 32); });
    count("GfxWorld", "sceneDynModel", [=](const Node &c) { return DYN(c, 0); });
    count("GfxWorld", "sceneDynBrush", [=](const Node &c) { return DYN(c, 1); });
    count("GfxWorld", "primaryLightEntityShadowVis", [=](const Node &c) { return NONSUN(c) * 0x2000; });
    F(R, "GfxWorld", "primaryLightDynEntShadowVis").countAt = [=](const Node &c, int i) { return DYN(c, i) * NONSUN(c); };
    count("GfxWorld", "nonSunPrimaryLightForModelDynEnt", [=](const Node &c) { return DYN(c, 0); });
    count("GfxWorldDpvsPlanes", "planes", [=](const Node &c) { return GW(c).i("planeCount"); });
    count("GfxWorldDpvsPlanes", "nodes", [=](const Node &c) { return GW(c).i("nodeCount"); });
    count("GfxWorldDpvsPlanes", "sceneEntCellBits", [](const Node &c) { return f(c, "cellCount") * 0x100; });
    cnt("GfxCell", "aabbTree", "aabbTreeCount");
    cnt("GfxCell", "portals", "portalCount");
    cnt("GfxCell", "cullGroups", "cullGroupCount");
    cnt("GfxCell", "reflectionProbes", "reflectionProbeCount");
    cnt("GfxAabbTree", "smodelIndexes", "smodelIndexCount");
    never("GfxPortal", "writable");
    cnt("GfxPortal", "vertices", "vertexCount");
    count("GfxLightGrid", "rowDataStart", [](const Node &c) {
        const int a = (int)f(c, "rowAxis");
        return f(c, "maxs", a) - f(c, "mins", a) + 1; });
    cnt("GfxLightGrid", "rawRowData", "rawRowDataSize");
    cnt("GfxLightGrid", "entries", "entryCount");
    cnt("GfxLightGrid", "colors", "colorCount");
    count("GfxWorldVertexData", "vertices", [=](const Node &c) { return GW(c).i("vertexCount"); });
    never("GfxWorldVertexData", "worldVb");
    count("GfxWorldVertexLayerData", "data", [=](const Node &c) { return GW(c).i("vertexLayerDataSize"); });
    never("GfxWorldVertexLayerData", "layerVb");
    cnt("GfxShadowGeometry", "sortedSurfIndex", "surfaceCount");
    cnt("GfxShadowGeometry", "smodelIndex", "smodelCount");
    cnt("GfxLightRegion", "hulls", "hullCount");
    cnt("GfxLightRegionHull", "axis", "axisCount");
    cnt("GfxWorldDpvsStatic", "smodelVisData", "smodelCount");
    cnt("GfxWorldDpvsStatic", "surfaceVisData", "staticSurfaceCount");
    count("GfxWorldDpvsStatic", "lodData", [](const Node &c) { return 2 * f(c, "smodelVisDataCount"); });
    cnt("GfxWorldDpvsStatic", "sortedSurfIndex", "staticSurfaceCount");
    cnt("GfxWorldDpvsStatic", "smodelInsts", "smodelCount");
    count("GfxWorldDpvsStatic", "surfaces", [=](const Node &c) { return GW(c).i("surfaceCount"); });
    count("GfxWorldDpvsStatic", "cullGroups", [=](const Node &c) { return GW(c).i("cullGroupCount"); });
    cnt("GfxWorldDpvsStatic", "smodelDrawInsts", "smodelCount");
    cnt("GfxWorldDpvsStatic", "surfaceMaterials", "staticSurfaceCount");
    cnt("GfxWorldDpvsStatic", "surfaceCastsSunShadow", "surfaceVisDataCount");
    F(R, "GfxWorldDpvsDynamic", "dynEntCellBits").countAt = [=](const Node &c, int i) { return f(c, "dynEntClientWordCount", i) * CELLS(c); };
    F(R, "GfxWorldDpvsDynamic", "dynEntVisData").countAt = [](const Node &c, int i) { return 32 * f(c, "dynEntClientWordCount", i / 3); };
    count("GfxWaterBuffer", "buffer", [](const Node &c) { return f(c, "bufferSize") / 16; });

    // data in the runtime blocks is allocated when the zone loads; the file holds none of it
    for (const char *x : {"reflectionProbeTextures", "lightmapPrimaryTextures", "lightmapSecondaryTextures", "cellCasterBits",
                          "sceneDynModel", "sceneDynBrush", "primaryLightEntityShadowVis", "primaryLightDynEntShadowVis",
                          "nonSunPrimaryLightForModelDynEnt"})
        F(R, "GfxWorld", x).runtime = true;
    F(R, "GfxWorldDpvsPlanes", "sceneEntCellBits").runtime = true;
    for (const char *x : {"smodelVisData", "surfaceVisData", "lodData", "surfaceMaterials", "surfaceCastsSunShadow"})
        F(R, "GfxWorldDpvsStatic", x).runtime = true;
    F(R, "GfxWorldDpvsDynamic", "dynEntCellBits").runtime = true;
    F(R, "GfxWorldDpvsDynamic", "dynEntVisData").runtime = true;
    F(R, "PathData", "basenodes").runtime = true;

    // ---- the map's collision
    R.order[Ty("clipMap_t")] = {"...", "leafs", "leafbrushes", "leafbrushNodes", "leafsurfaces"};
    static const char *cm[][2] = {{"planes", "planeCount"}, {"staticModelList", "numStaticModels"}, {"materials", "numMaterials"},
        {"brushsides", "numBrushSides"}, {"brushEdges", "numBrushEdges"}, {"nodes", "numNodes"}, {"leafs", "numLeafs"},
        {"leafbrushNodes", "leafbrushNodesCount"}, {"leafbrushes", "numLeafBrushes"}, {"leafsurfaces", "numLeafSurfaces"},
        {"verts", "vertCount"}, {"brushVerts", "numBrushVerts"}, {"uinds", "nuinds"}, {"borders", "borderCount"},
        {"partitions", "partitionCount"}, {"aabbTrees", "aabbTreeCount"}, {"cmodels", "numSubModels"},
        {"brushes", "numBrushes"}, {"constraints", "num_constraints"}};
    for (auto &x : cm)
        cnt("clipMap_t", x[0], x[1]);
    count("clipMap_t", "triIndices", [](const Node &c) { return 3 * f(c, "triCount"); });
    count("clipMap_t", "triEdgeIsWalkable", [](const Node &c) { return ((3 * f(c, "triCount") + 31) / 32) * 4; });
    count("clipMap_t", "visibility", [](const Node &c) { return f(c, "numClusters") * f(c, "clusterBytes"); });
    F(R, "clipMap_t", "dynEntDefList").countAt = [](const Node &c, int i) { return f(c, "dynEntCount", i); };
    for (const char *x : {"dynEntPoseList", "dynEntClientList", "dynEntServerList", "dynEntCollList"})
        F(R, "clipMap_t", x).runtime = true;
    cond("cLeafBrushNodeData_t", "leaf", [](const Node &c) { return pf(c, "leafBrushCount") > 0; });
    count("cLeafBrushNodeLeaf_t", "brushes", [](const Node &c) { return up(c, "cLeafBrushNode_s").i("leafBrushCount"); });
    cnt("XModelPieces", "pieces", "numpieces");

    // ---- destructibles
    cnt("DestructibleDef", "pieces", "numPieces");

    // ---- menus
    cnt("MenuList", "menus", "menuCount");
    cnt("menuDef_t", "items", "itemCount");
    cnt("statement_s", "entries", "numEntries");
    cond("entryInternalData", "operand", [](const Node &c) { return pf(c, "type") == 1; });
    cond("operandInternalDataUnion", "stringVal", [](const Node &c) { return pf(c, "dataType") == 2; });
    never("itemDef_s", "parent");
    cond("itemDefData_t", "listBox", [](const Node &c) { return pf(c, "type") == 6; });
    cond("itemDefData_t", "editField", [](const Node &c) {
        switch (pf(c, "type")) { case 0: case 4: case 9: case 10: case 11: case 14: case 0x10: case 0x11: case 0x12: return true; }
        return false; });
    cond("itemDefData_t", "multi", [](const Node &c) { return pf(c, "type") == 12; });
    cond("itemDefData_t", "enumDvarName", [](const Node &c) { return pf(c, "type") == 13; });

    // ---- memory blocks: asset structs go to the temp block, what they point at to the virtual one
    for (const char *t : {"PhysPreset", "PhysConstraints", "DestructibleDef", "XAnimParts", "XModel", "Material",
                          "MaterialTechniqueSet", "GfxImage", "snd_alias_list_t", "LoadedSound", "clipMap_t", "ComWorld",
                          "GameWorldSp", "GameWorldMp", "MapEnts", "GfxWorld", "GfxLightDef", "Font_s", "MenuList", "menuDef_t",
                          "LocalizeEntry", "WeaponDef", "FxEffectDef", "FxImpactTable", "RawFile"})
        T(R, t).block = 0;
    F(R, "XSurface", "verts0").block = 4;
    F(R, "XSurface", "triIndices").block = 4;
    F(R, "XSurface", "triIndices").align = 16;
    F(R, "GfxTexture", "loadDef").block = 0;
    F(R, "PrimedSound", "buffer").block = 5;
    F(R, "PrimedSound", "buffer").align = 2048;
    F(R, "PhysGeomInfo", "brush").align = 4;
    F(R, "Material", "info").align = 4;
    F(R, "ComWorld", "waterCells").align = 4;
    F(R, "clipMap_t", "aabbTrees").align = 16;
}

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

int AssetStruct(int a)
{
    static const char *names[] = {nullptr, "PhysPreset", "PhysConstraints", "DestructibleDef", "XAnimParts", "XModel", "Material",
        "MaterialTechniqueSet", "GfxImage", "snd_alias_list_t", "LoadedSound", "clipMap_t", "clipMap_t", "ComWorld",
        "GameWorldSp", "GameWorldMp", "MapEnts", "GfxWorld", "GfxLightDef", nullptr, "Font_s", "MenuList", "menuDef_t",
        "LocalizeEntry", "WeaponDef", "SndDriverGlobals", "FxEffectDef", "FxImpactTable", nullptr, nullptr, nullptr, nullptr,
        "RawFile", "StringTable", "PackIndex"};
    if (a < 0 || a >= (int)(sizeof(names) / sizeof(names[0])) || !names[a])
        return -1;
    return TypeIndex(names[a]);
}
} // namespace t4
