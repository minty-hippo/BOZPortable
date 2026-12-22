// zombies (BOZportable): effects built at map load from .efx text, by the game's own effects parser and converter
// (FX_LoadEditorEffectFromBuffer, FX_Convert), instead of being read from a zone.
//
// bo1/fx_rp_nix_aura: the random perk machine's aura. The original main menu's red nixie numbers
// (misc/fx_misc_nix_numbers*, frontend.ff, which zombie maps don't load) use the materials
// gfx_fxt_misc_nixnumber_0pc..9pc; the zombie zones that carry Five's number portal carry those materials too. The
// menu's own effects blink clouds of digits on for 50 ms several times a second; this one keeps the digits and the
// look but fills a volume round the machine calmly: small clouds of digits (the menu's element type) fade in and out
// over ~1.3-2.6 s and drift slowly up. Two layers: a denser one hugging the machine and a sparser, dimmer one
// further out.
//
// The script asks for it like any effect (loadfx "bo1/fx_rp_nix_aura"); bo1_assetexists("fx", ...) says whether
// this map has the materials. FX_Register_FastFile hands back the built definition.
#include "fx_load_obj.h"
#include "fx_convert.h"
#include <database/db_registry.h>
#include <qcommon/common.h>
#include <universal/com_memory.h>

#include <cstdio>
#include <cstring>
#include <string>

extern int g_bo1FxVisualIntervals; // fx_convert.cpp

namespace
{
constexpr const char *kAuraName = "bo1/fx_rp_nix_aura";

Material *FindMaterial(const char *name)
{
    const XAssetEntryPoolEntry *e = DB_FindXAssetEntry(ASSET_TYPE_MATERIAL, name);
    if ( !e || e->entry.zoneIndex == 0 )
        return nullptr;
    return e->entry.asset.header.material;
}

// the digits this map has (0..9 that exist), and their materials, which key the cached definition
int DigitMaterials(Material *mats[10], std::string &list)
{
    int n = 0;
    for ( int d = 0; d < 10; ++d )
    {
        char name[64];
        snprintf(name, sizeof(name), "gfx_fxt_misc_nixnumber_%dpc", d);
        mats[d] = FindMaterial(name);
        if ( mats[d] )
        {
            list += "\t\t\"";
            list += name;
            list += "\"\n";
            ++n;
        }
    }
    return n;
}

// one layer of digits. Graph values: velocity -0.5..0.5 times the scale (units per second), size/alpha 0..1 times
// the scale (units); a second curve makes the range a random pick between the two.
std::string Layer(const char *name, int intervalMsec, int lifeBase, int lifeAmp, float halfBox, float zLow, float zHigh,
                  float size, float alphaPeak, int density, float radius, const std::string &materials)
{
    char buf[4096];
    snprintf(buf, sizeof(buf),
             "{\n"
             "\tname \"%s\";\n"
             "\teditorFlags looping useRandAlpha useRandSize0 useRandSize1 useRandVel0 useRandScale;\n"
             "\tflags spawnRelative spawnOffsetNone runRelToEffect nonUniformScale;\n"
             "\tspawnRange 0 0;\n"
             "\tfadeInRange 0 0;\n"
             "\tfadeOutRange 0 0;\n"
             "\tspawnFrustumCullRadius 0;\n"
             "\tspawnLooping %d 0;\n"
             "\tspawnDelayMsec 0 0;\n"
             "\tlifeSpanMsec %d %d;\n"
             "\tspawnOrgX %g %g;\n"
             "\tspawnOrgY %g %g;\n"
             "\tspawnOrgZ %g %g;\n"
             "\tspawnOffsetRadius 0 0;\n"
             "\tspawnOffsetHeight 0 0;\n"
             "\tspawnAnglePitch 0 0;\n"
             "\tspawnAngleYaw 0 0;\n"
             "\tspawnAngleRoll 0 0;\n"
             "\tangleVelPitch 0 0;\n"
             "\tangleVelYaw 0 0;\n"
             "\tangleVelRoll 0 0;\n"
             "\tinitialRot 0 0;\n"
             "\tgravity 0 0;\n"
             "\telasticity 0 0;\n"
             // drift: -3..3 units/s sideways, 2..6 up
             "\tvelGraph0X 6 { { 0 -0.5 1 -0.5 } { 0 0.5 1 0.5 } };\n"
             "\tvelGraph0Y 6 { { 0 -0.5 1 -0.5 } { 0 0.5 1 0.5 } };\n"
             "\tvelGraph0Z 12 { { 0 0.17 1 0.17 } { 0 0.5 1 0.5 } };\n"
             // the converter reads every graph: no world-space velocity, no spin, scale 1
             "\tvelGraph1X 1 { { 0 0 1 0 } { 0 0 1 0 } };\n"
             "\tvelGraph1Y 1 { { 0 0 1 0 } { 0 0 1 0 } };\n"
             "\tvelGraph1Z 1 { { 0 0 1 0 } { 0 0 1 0 } };\n"
             "\trotGraph 0 { { 0 0 1 0 } { 0 0 1 0 } };\n"
             // the cloud's radius: 70-100% of radius
             "\tscaleGraph %g { { 0 0.7 1 0.7 } { 0 1 1 1 } };\n"
             // digits are twice as tall as wide (16x32), a little larger or smaller at random
             "\tsizeGraph0 %g { { 0 0.7 1 0.7 } { 0 1 1 1 } };\n"
             "\tsizeGraph1 %g { { 0 0.7 1 0.7 } { 0 1 1 1 } };\n"
             "\tcolorGraph 1 { { 0 1 1 1 1 1 1 1 } { 0 1 1 1 1 1 1 1 } };\n"
             // a smooth rise and fall over the digit's life (no blinking), peaking at 60-100% of alphaPeak
             "\talphaGraph 1 { { 0 0 0.15 %g 0.3 %g 0.5 %g 0.7 %g 0.85 %g 1 0 } "
             "{ 0 0 0.15 %g 0.3 %g 0.5 %g 0.7 %g 0.85 %g 1 0 } };\n"
             "\tsortOrder 5;\n"
             "\tcloudDensity %d 0;\n"
             "\tcloud\n\t{\n%s\t};\n"
             "}\n",
             name, intervalMsec, lifeBase, lifeAmp, -halfBox, 2 * halfBox, -halfBox, 2 * halfBox, zLow, zHigh - zLow,
             radius, size, 2 * size,
             // curve 0: the dimmer pick
             alphaPeak * 0.6f * 0.3f, alphaPeak * 0.6f * 0.8f, alphaPeak * 0.6f, alphaPeak * 0.6f * 0.8f,
             alphaPeak * 0.6f * 0.3f,
             // curve 1: the brighter pick
             alphaPeak * 0.3f, alphaPeak * 0.8f, alphaPeak, alphaPeak * 0.8f, alphaPeak * 0.3f, density, materials.c_str());
    return buf;
}

void *__cdecl AuraAlloc(int size)
{
    void *p = Z_Malloc(size, "bo1_fx_builtin", 11);
    if ( p )
        memset(p, 0, size);
    return p;
}

Material *s_auraMats[10];
const FxEffectDef *s_auraDef;
bool s_auraFailed;

const FxEffectDef *BuildAura()
{
    Material *mats[10];
    std::string list;
    const int digits = DigitMaterials(mats, list);
    if ( digits < 3 )
        return nullptr;
    // built once per set of loaded materials (a new map that loads them elsewhere builds it again)
    if ( (s_auraDef || s_auraFailed) && !memcmp(mats, s_auraMats, sizeof(mats)) )
        return s_auraDef;
    if ( s_auraDef )
        Z_Free((char *)s_auraDef, 11); // the last map's: its effects are gone by the time the next map registers
    s_auraDef = nullptr;
    s_auraFailed = false;
    memcpy(s_auraMats, mats, sizeof(mats));

    std::string text = "iwfx 3\n\n";
    //           name     interval life         half  z low  z high size alpha
    // the digit materials draw as particle clouds (as in the menu's own effects): each element is a small cloud of
    // digits that fades in and out as one
    //           name     interval life         half  z low  z high size  alpha density radius
    text += Layer("inner", 200, 1300, 1300, 22.0f, 10.0f, 95.0f, 1.4f, 1.0f, 20, 22.0f, list);
    text += Layer("outer", 380, 1600, 1000, 44.0f, 0.0f, 112.0f, 1.2f, 0.6f, 16, 28.0f, list);

    FxEditorEffectDef *ed = new FxEditorEffectDef;
    memset(ed, 0, sizeof(*ed));
    strncpy(ed->name, kAuraName, sizeof(ed->name) - 1);
    if ( FX_LoadEditorEffectFromBuffer(text.c_str(), kAuraName, ed) )
    {
        if ( ed->elemCount > 0 && ed->elems[0].alpha[0] )
            Com_Printf(21, "bo1_fx: alpha curve at 0.5 = %g (keys %d)\n",
                       FX_SampleCurve1D(ed->elems[0].alpha[0], 1.0f, 0.5f), (int)ed->elems[0].alpha[0]->keyCount);
        g_bo1FxVisualIntervals = 16;
        s_auraDef = FX_Convert(ed, AuraAlloc);
        g_bo1FxVisualIntervals = 0;
        if ( s_auraDef )
        {
            const FxElemDef *e = &s_auraDef->elemDefsEA[0];
            char line[512];
            int at = snprintf(line, sizeof(line), "bo1_fx: elem0 type %d visIntervals %d alphas", e->elemType,
                              e->visStateIntervalCount);
            for ( int k = 0; k <= e->visStateIntervalCount && at < (int)sizeof(line) - 16; ++k )
                at += snprintf(line + at, sizeof(line) - at, " %d/%d", e->visSamples[k].base.color[3],
                               e->visSamples[k].amplitude.color[3]);
            Com_Printf(21, "%s\n", line);
        }
    }
    delete ed;
    s_auraFailed = !s_auraDef;
    Com_Printf(21, "bo1_fx: %s %s (%d digit materials)\n", kAuraName, s_auraDef ? "built" : "FAILED", digits);
    return s_auraDef;
}
} // namespace

// the built-in effect of this name, or null (not one of ours, or this map can't build it)
const FxEffectDef *BO1_FxBuiltin(const char *name)
{
    if ( !name || I_stricmp(name, kAuraName) )
        return nullptr;
    return BuildAura();
}

// whether a built-in effect of this name can be built on this map (for the script's bo1_assetexists)
bool BO1_FxBuiltinAvailable(const char *name)
{
    if ( !name || I_stricmp(name, kAuraName) )
        return false;
    Material *mats[10];
    std::string list;
    return DigitMaterials(mats, list) >= 3;
}
