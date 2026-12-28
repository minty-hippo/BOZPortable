// BOZportable VR: the body, hands and things in the game (see bo1_vr_body.h).
//
//   - the game's side goes in: its weapons (one gun per slot, each slot's kind of gun), the one in use, its rounds; and
//     a newly bought perk (its soda appears in front of the player)
//   - the hands' events become the game's commands (+attack, +reload, +frag ...; a weapon taken from a holster or a
//     hand switches the game to it; a grenade is thrown with the hand's velocity: bo1_vrthrow, game/g_weapon.cpp)
//   - things let go of become the engine's physics objects (the breakable pieces' kind), drawn with their models: guns
//     (their world model), magazines (the gun's clip model), grenades, perk bottles; one pointed at is highlighted (it
//     pulses), and one pulled flies to the hand
//   - the gun the game is using is drawn where the hand holding it is (WeaponPlacement); the other held things with
//     their models
//
// Without a headset the hands are simulated (vr_previewHands 1, with vr_preview) and "vr_simGesture <name>" plays a
// scripted gesture through all of it (vr_previewHands 2: every gesture in turn).
#include "bo1_vr.h"
#include "bo1_vr_body.h"

#include <bgame/bg_local.h>
#include <bgame/bg_weapons.h>
#include <bgame/bg_weapons_def.h>
#include <bgame/bg_mantle.h>
#include <cgame/cg_weapons.h>
#include <cgame_mp/cg_local_mp.h>
#include <cgame_mp/cg_main_mp.h>
#include <qcommon/cm_trace.h>
#include <EffectsCore/fx_system.h>
#include <bgame/bg_weapons_ammo.h>
#include <universal/com_math_anglevectors.h>
#include <cgame/cg_sound.h>
#include <stringed/stringed_hooks.h>
#include <database/db_registry.h>
#include <gfx_d3d/r_dpvs.h>
#include <gfx_d3d/r_gfx.h>
#include <physics/phys_main.h>
#include <physics/physpreset_load_obj.h>
#include <qcommon/cmd.h>
#include <qcommon/common.h>
#include <sound/snd_bank.h>
#include <sound/snd_utils.h>
#include <universal/com_math.h>
#include <universal/dvar.h>
#include <win32/win_common.h>
#include <xanim/xmodel.h>
#include <xanim/dobj.h>
#include <xanim/dobj_utils.h>
#include <clientscript/cscr_stringlist.h>
#include <qcommon/dobj_management.h>
#include <gfx_d3d/r_scene.h>
#include <cgame/cg_weapon_options.h>
#include <cgame/cg_local.h>
#include <client_mp/cl_main_mp.h>
#include <xanim/xmodel_utils.h>
#include <array>
#include <cgame/cg_world.h>
#include <cgame/cg_drawtools.h>
#include <cgame_mp/cg_ents_mp.h>
#include <cgame_mp/cg_pose_mp.h>
#include <cgame_mp/cg_newDraw_mp.h>
#include <game/g_hudelem.h>
#include <bgame/bg_misc.h>
#include <bgame/bg_perks.h>
#include <universal/com_memory.h>
int G_VrRound(); // game_sp/g_sp_headless_labs.cpp
#include <clientscript/scr_const.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <mutex>
#if defined(BO1Z_HAS_OPENXR)
#include "bo1_xr_vk.h"
#include <ui/keycodes.h>
#include <ui/ui_main.h>
#include <client/cl_keys.h>
#include <client/screen_placement.h>
#endif
#include <map>
#include <set>
#include <string>
#include <vector>

void __cdecl Com_Printf(int channel, const char *fmt, ...);
void __cdecl Cbuf_AddText(int localClientNum, const char *text);
char *__cdecl CL_GetConfigString(unsigned int configStringIndex);
char *__cdecl Info_ValueForKey(char *s, const char *key);
cg_s *__cdecl CG_GetLocalClientGlobals(int localClientNum);
void __cdecl CL_AddReliableCommand(int localClientNum, const char *cmd);
int __cdecl G_GetClientScore(unsigned int clientNum);
extern gentity_s g_entities[];
struct PhysObjUserData;
PhysObjUserData *__cdecl DynEntPieces_SpawnPhysObj(const char *modelName, int stype, const float *mins, const float *maxs,
                                                   const float *position, const float *quat, const float *velocity,
                                                   float *angularVelocity, const PhysPreset *physPreset);

unsigned int __cdecl Sys_Milliseconds();

namespace bo1vr
{
namespace
{
// the game's perk drink held for the bottle in the hand (PerkDrinkState): let go once it's drunk, or after its time
bool s_drinkRelease;
unsigned s_drinkSince;
// a perk bottle's sounds, held until the soda is drunk (HoldDrinkSounds)
std::vector<unsigned> s_drinkSounds;
int s_drinkHeldAt;
// each gun's own sounds for its working parts, taken from its view model's animations' notes (sndnt#alias) as the
// game shows it: the slide or bolt back and home, opened and shut, a shell in, the magazine out and in, cases out
struct GunSounds
{
    unsigned back = 0, home = 0, open = 0, close = 0, shellIn = 0, magOut = 0, magIn = 0, cases = 0;
    unsigned lift = 0, rattle = 0; // (handling: the gun taken up / its parts shaken: its own foley, where it has it)
};
std::map<int, GunSounds> s_gunSounds;
int LoadedRounds(int weapon); // (the live rounds in a weapon: below)
void NoteGunSound(GunSounds &gs, const char *alias)
{
    const unsigned id = SND_FindAliasId((char *)alias);
    if (!id)
        return;
    auto has = [&](const char *k) { return strstr(alias, k) != nullptr; };
    unsigned *to = nullptr;
    if (has("slide_back") || has("bolt_back") || has("pull_charge") || has("charge_back") || has("bolt_pull") ||
        has("_pull"))
        to = &gs.back;
    else if (has("slide_forward") || has("slide_release") || has("bolt_release") || has("bolt_forward") ||
             has("bolt_fwd") || has("_charge") || has("_rechamber"))
        to = &gs.home;
    else if (has("_open"))
        to = &gs.open;
    else if (has("_close"))
        to = &gs.close;
    else if (has("shell_in") || has("_single") || has("bullet_in") || has("round_in") || has("shell_load"))
        to = &gs.shellIn;
    else if (has("mag_out") || has("clip_out"))
        to = &gs.magOut;
    else if (has("mag_in") || has("clip_in") || has("speedloader") || has("_load"))
        to = &gs.magIn;
    else if (has("_empty") || has("shells_out") || has("eject"))
        to = &gs.cases;
    else if (has("rattle") || has("_futz") || has("_shake") || has("_jostle"))
        to = &gs.rattle;
    else if (has("lift") || has("raise") || has("grab") || has("_cloth") || has("_twist") || has("_handle"))
        to = &gs.lift;
    if (to && !*to)
        *to = id;
}
// (testing: the guns' placement and aim logged now and then: vr_gunLog 1)
bool GunLogDvarOn()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_gunLog", false, 0, "VR testing: the guns' placement, parts and aim logged now and then");
    return d->current.enabled;
}
// the game's own reloads and grenade throws, as the flat game has them (A reloads the gun in hand, the bumpers throw)
bool ClassicControlsOn()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_classicControls", false, 1u,
                               "VR: the game's own reloads (A, and on empty) and grenade throws (the right bumper: "
                               "lethal, the left: tactical), with its animations, as well as by hand");
    return d->current.enabled;
}
bool s_classicReload; // (A pressed with a gun in the right hand: its reload, next Apply)
bool PartHintsOn()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_partHints", true, 1u,
                               "VR: a small circle marks a gun's slide, bolt or pump and its magazine well as the other "
                               "hand comes near");
    return d->current.enabled;
}
float Dist3(const float a[3], const float b[3])
{
    const float d[3] = { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
    return sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}
const float kIn = 39.3701f; // inches per metre

Body s_body;
BodyInput s_in;
BodyOutput s_out;
bool s_have;
// the hand the game's own animated gun is drawn in (the right, with the gun in use): -1 when it isn't, the gun in use
// then drawn as its model alone (in the left hand; or a bolt-action in the right, worked by hand: the game's own would
// cycle its bolt by itself after every shot)
int s_gameModelHand = -1;
int s_lc; // the local client the hands are for
// the gun in use relative to the head: its forward / left / up, each as (forward, left, up) of the head
float s_aimRel[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
bool s_deadshotOn; // (Deadeye Daiquiri: the hip-fire crosshairs and a mild aim assist)
// where the game's gun's barrel points at (the first thing along it, in the world): the shot is aimed from the
// player's eye (where the game fires from) at this, so it lands where the barrel points, not a gun's length off
float s_aimPoint[3];
bool s_aimPointValid;
float s_muzzle[3]; // (the game's gun's muzzle in the world: its shots' sound comes from there)
bool s_muzzleValid;
float s_barrelDir[3]; // (the barrel's line, out of the muzzle, in the world)
bool s_aimValid;

// this frame's game view (the head in the world): the mapping between the tracking space and the world
float s_viewOrg[3], s_viewAxis[3][3]; // the head as drawn (in the headset: the game's eyes moved by the headset's pose)
float s_eyeOrg[3];                     // the game's own eyes

// --------------------------------------------------------------------------------------------------------------------
// dvars

const dvar_s *ArmOffsetDvar()
{
    static const dvar_s *d;
    if (!d)
    {
        const float def[3] = { 3.0f, 0.0f, 0.5f };
        d = _Dvar_RegisterVec3("vr_armOffset", def[0], def[1], def[2], -20.0f, 20.0f, 0,
                               "VR: where the wrist is from the controller's grip, inches (back, out, up)");
    }
    return d;
}
const dvar_s *ArmHideDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_armHide", true, 0, "VR: the arms model shows only each hand's forearm and hand (off: all of it, for testing)");
    return d;
}
// an unwanted arm (the arms model is one surface: hiding its bones hides both arms; moving one away stretches the
// skin it shares with the body into slivers) swung half a turn at the clavicle: the arms are modelled from the
// camera, so it then points back behind the head, out of sight
const dvar_s *ArmAwayDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterVec3("vr_armAway", 0.0f, 0.0f, 0.0f, -360.0f, 360.0f, 0,
                               "VR: added to the half turn that swings an arm not shown away (pitch yaw roll, degrees)");
    return d;
}
const dvar_s *ArmAwayFrameDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterInt("vr_armAwayFrame", 2, 0, 2, 0, "VR: the frame an arm not shown is turned in (testing)");
    return d;
}
const float *AwayAngles()
{
    return ArmAwayDvar()->current.vector;
}
const dvar_s *ArmRollDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_armRoll", 0.0f, -180.0f, 180.0f, 0, "VR: the hands' roll on the controllers, degrees");
    return d;
}
const dvar_s *ArmOpenDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_armOpen", 45.0f, -120.0f, 120.0f, 0,
                                "VR: how far an empty, open hand's fingers straighten from the arms model's gun grip, "
                                "degrees per joint");
    return d;
}
const dvar_s *ArmCurlDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_armCurl", 30.0f, -120.0f, 120.0f, 0,
                                "VR: how much further than the arms model's gun grip an empty hand's fist closes, degrees "
                                "per joint");
    return d;
}

const dvar_s *XrSimDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_xrSim", false, 0,
                               "VR testing in the headset's mode without anyone in it: the head and the controllers "
                               "simulated (vr_previewHands' poses and gestures), the headset's own ignored");
    return d;
}

const dvar_s *XrSimPitchDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_xrSimPitch", 0.0f, -90.0f, 90.0f, 0,
                                "vr_xrSim: the simulated head's pitch, degrees (down +)");
    return d;
}

const dvar_s *UpperArmsDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_upperArms", true, 0,
                               "VR: the arms drawn whole, upper arms and all (off: forearms and hands only)");
    return d;
}

bool UpperArmsFolded()
{
    return StereoMode() == 2 && !UpperArmsDvar()->current.enabled;
}

const dvar_s *TorsoAwayDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_armTorsoAway", false, 0,
                               "VR testing: each arm's other arm sent off with the torso (else swung back behind the head)");
    return d;
}

const dvar_s *ArmShowDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterInt("vr_armShow", 3, 0, 3, 0, "VR testing: the arms drawn (1 the left, 2 the right, 3 both)");
    return d;
}

const dvar_s *HandsDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterInt("vr_previewHands", 0, 0, 9, 0,
                              "VR groundwork: 1 simulates the controllers (with vr_preview), vr_simGesture plays a "
                              "gesture; 2 plays every gesture in turn; 3 throws one grenade; 4 a test of two guns (gives an "
                              "MP40, frags and the dual-wield CZ75); 5 the hands held up to look at (open, fists, a gun, two-handed); 6 special weapons (the Thundergun from the left hand, "
                              "a monkey bomb, the L96A1's bolt)");
    return d;
}

const dvar_s *GunOffsetDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterVec3("vr_gunOffset", 0.0f, 0.0f, 0.0f, -50.0f, 50.0f, 1u,
                               "VR: from the hand's grip to where the game's gun model is placed (inches: forward, left, "
                               "up, in the gun's frame)");
    return d;
}

const dvar_s *StaticHudDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_staticHud", false, 1u,
                               "VR: the game's own HUD (score, ammo, compass, perks) drawn too; 0: only what's on the "
                               "guns and the left forearm, and a crosshair where each gun points");
    return d;
}

const dvar_s *AimDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_aimFromGun", true, 1u,
                               "VR: shots go where the gun points (the view stays the head's); 0: where the head looks");
    return d;
}

const dvar_s *PreviewGunYawDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_previewGunYaw", 0.0f, -45.0f, 45.0f, 0,
                                "vr_previewHands: the simulated gun hand turned this many degrees (left +), to see shots "
                                "follow the gun and not the view");
    return d;
}

const dvar_s *ThrowScaleDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_throwScale", 1.6f, 0.5f, 4.0f, 1u,
                                "VR: a grenade's speed from the hand's (real throws are gentler than the game's)");
    return d;
}

// --------------------------------------------------------------------------------------------------------------------
// tracking space <-> the world

void InvRot(const float q[4], const float v[3], float out[3])
{
    const float qi[4] = { -q[0], -q[1], -q[2], q[3] };
    RotateByQuat(qi, v, out);
}

void ToWorld(const float p[3], float out[3])
{
    const float rel[3] = { p[0] - s_in.head.pos[0], p[1] - s_in.head.pos[1], p[2] - s_in.head.pos[2] };
    float r[3], off[3];
    InvRot(s_in.head.rot, rel, r);
    XrToGame(s_viewAxis, r, off);
    for (int i = 0; i < 3; ++i)
        out[i] = s_viewOrg[i] + off[i];
}

void DirToWorld(const float v[3], float out[3]) // metres -> inches
{
    float r[3];
    InvRot(s_in.head.rot, v, r);
    XrToGame(s_viewAxis, r, out);
}

void ToTracking(const float w[3], float out[3])
{
    const float g[3] = { w[0] - s_viewOrg[0], w[1] - s_viewOrg[1], w[2] - s_viewOrg[2] };
    const float xr[3] = { -Vec3Dot(g, s_viewAxis[1]) / kIn, Vec3Dot(g, s_viewAxis[2]) / kIn, -Vec3Dot(g, s_viewAxis[0]) / kIn };
    RotateByQuat(s_in.head.rot, xr, out);
    for (int i = 0; i < 3; ++i)
        out[i] += s_in.head.pos[i];
}

// a tracking-space rotation as the world's axes (forward, left, up)
void RotToWorldAxes(const float q[4], float axis[3][3])
{
    static const float kBasis[3][3] = { { 0, 0, -1 }, { -1, 0, 0 }, { 0, 1, 0 } };
    for (int a = 0; a < 3; ++a)
    {
        float v[3];
        RotateByQuat(q, kBasis[a], v);
        const float m[3] = { v[0] / kIn, v[1] / kIn, v[2] / kIn };
        DirToWorld(m, axis[a]);
    }
}

void WorldAxesToRot(const float (*axis)[3], float q[4])
{
    float v[3][3];
    for (int a = 0; a < 3; ++a)
    {
        const float *w = axis[a];
        const float xr[3] = { -Vec3Dot(w, s_viewAxis[1]), Vec3Dot(w, s_viewAxis[2]), -Vec3Dot(w, s_viewAxis[0]) };
        RotateByQuat(s_in.head.rot, xr, v[a]);
    }
    const float x[3] = { -v[1][0], -v[1][1], -v[1][2] }, z[3] = { -v[0][0], -v[0][1], -v[0][2] };
    QuatFromAxes(x, v[2], z, q);
}

// --------------------------------------------------------------------------------------------------------------------
// the game's side: weapons, perks

int s_slotWeapon[3];
int s_slotLeftWeapon[3]; // a dual-wield weapon's left gun's weapon
int s_tacticalWeapon;    // the tactical the player has (a monkey bomb ...), 0: none
int s_lethalWeapon; // the lethal grenade carried (frag or stick)
bool s_lethalStick;
int s_mineWeapon;        // the mine the player has (a claymore ...), 0: none
int s_meleeWeapon;       // the melee weapon the player has (the knife, the Bowie knife, the sickle), 0: none
int s_minePrev;          // the weapon in use before a mine went down, back to it after
int s_minePlantAt;       // frames into a plant (0: none)
// the game's weapon in use when it is none of the guns on the body (the last-stand pistol, a gun's alternate mode such
// as an underbarrel launcher, a scripted weapon): the gun in the right hand fires it, and its label shows it
int s_specialWeapon;

// how a weapon is held and reloaded (from its class, its flags and, for a few, its name)
void Classify(unsigned weapon, GunType &type, ReloadType &reload)
{
    const WeaponDef *d = BG_GetWeaponDef(weapon);
    const WeaponVariantDef *v = BG_GetWeaponVariantDef(weapon);
    const char *name = v && v->szInternalName ? (const char *)v->szInternalName : "";
    type = GunType::Pistol;
    reload = ReloadType::Magazine;
    if (!d)
        return;
    const int clipSize = v ? v->iClipSize : 0;
    if (strstr(name, "ray_gun") || strstr(name, "thunder") || strstr(name, "tesla") || strstr(name, "freeze") ||
        strstr(name, "microwave") || strstr(name, "humangun") || strstr(name, "shrink"))
    {
        type = GunType::Wonder;
        reload = ReloadType::Cell;
        return;
    }
    if (strstr(name, "python"))
    {
        type = GunType::Revolver;
        reload = ReloadType::Revolver;
        return;
    }
    if (strstr(name, "rottweil") || strstr(name, "olympia") || strstr(name, "doublebarrel") || strstr(name, "_db_"))
    {
        type = GunType::BreakShotgun;
        reload = ReloadType::BreakAction;
        return;
    }
    // the World War II maps' rifles: the Kar98k and the Type 99 fed by stripper clips, the Garand by en-bloc clips
    if (strstr(name, "kar98k") || strstr(name, "type99_rifle") || strstr(name, "springfield") || strstr(name, "mosin"))
    {
        type = GunType::BoltSniper;
        reload = ReloadType::StripperBolt;
        return;
    }
    if (strstr(name, "m1garand") && d->weapClass == WEAPCLASS_RIFLE)
    {
        type = GunType::Rifle;
        reload = ReloadType::EnBloc;
        return;
    }
    if (strstr(name, "crossbow") || strstr(name, "knife_ballistic"))
    {
        type = GunType::Launcher;
        reload = ReloadType::SingleRound;
        return;
    }
    switch (d->weapClass)
    {
    case WEAPCLASS_PISTOL: type = GunType::Pistol; break;
    case WEAPCLASS_SMG: type = GunType::Smg; break;
    case WEAPCLASS_MG: type = GunType::Mg; break;
    case WEAPCLASS_SPREAD:
        type = d->bBoltAction || d->bSegmentedReload ? GunType::PumpShotgun : GunType::AutoShotgun;
        reload = d->bBoltAction ? ReloadType::TubePump : d->bSegmentedReload ? ReloadType::TubeAuto : ReloadType::Magazine;
        return;
    case WEAPCLASS_ROCKETLAUNCHER:
    case WEAPCLASS_GRENADE:
        type = GunType::Launcher;
        // a pump-action launcher (China Lake) loads a round at a time and is pumped; the rest one round a shot
        // a magazine of them (the upgraded LAW's ten); one round a shot (the LAW, the M72's, a grenade launcher's)
        reload = d->bSegmentedReload && clipSize > 1 ? ReloadType::TubePump
                 : clipSize > 1                       ? ReloadType::Magazine
                                                      : ReloadType::SingleRound;
        return;
    case WEAPCLASS_RIFLE: type = d->bBoltAction ? GunType::BoltSniper : GunType::Rifle; break;
    default: type = GunType::Wonder; reload = ReloadType::Cell; return;
    }
    if (d->bBoltAction)
        reload = ReloadType::MagazineBolt;
    else if (d->bSegmentedReload)
        reload = ReloadType::TubeAuto; // a round at a time (a few rifles)
}

// how hard a weapon hits back, relative to its kind (1: its kind's own kick): from the game's own view kick, which the
// designers tuned per gun, so a Python kicks harder than an M1911 and a Pack-a-Punched gun a little harder still
float WeaponPower(unsigned weapon, GunType type)
{
    static std::map<unsigned, float> s_power;
    auto f = s_power.find(weapon);
    if (f != s_power.end())
        return f->second;
    const WeaponDef *d = BG_GetWeaponDef(weapon);
    const WeaponVariantDef *v = BG_GetWeaponVariantDef(weapon);
    float p = 1.0f;
    if (d)
    {
        // each kind's typical hip kick (the top of its range, as the game's weapon files give it: an M1911 45, an
        // AK-47 60, a SPAS 100, an L96 100, a China Lake 150)
        static const float kRef[(int)GunType::Count] = { 45.0f, 62.0f, 60.0f, 60.0f, 100.0f, 100.0f,
                                                         100.0f, 150.0f, 45.0f, 80.0f, 95.0f };
        const float kick = d->fHipViewKickPitchMax;
        const float ref = kRef[(int)type < (int)GunType::Count ? (int)type : 0];
        if (kick > 0.01f)
            p = sqrtf(kick / ref);
        // (a slow, heavy round: a bit more; a fast spray: a bit less)
        if (d->iFireTime > 0)
            p *= std::max(0.85f, std::min(1.15f, powf((float)d->iFireTime / 120.0f, 0.1f)));
        const char *n = v && v->szInternalName ? (const char *)v->szInternalName : "";
        if (strstr(n, "_upgraded"))
            p *= 1.1f;
        p = std::max(0.7f, std::min(1.6f, p));
    }
    s_power[weapon] = p;
    return p;
}

// (testing: every weapon the map has, as the game defines it and as the hands treat it)
void DumpWeapons()
{
    static const char *const kType[] = { "Pistol", "Smg", "Rifle", "Mg", "PumpShotgun", "AutoShotgun", "BoltSniper",
                                         "Launcher", "Wonder", "Revolver", "BreakShotgun" };
    static const char *const kReload[] = { "Magazine", "MagazineBolt", "TubePump", "TubeAuto", "BreakAction", "Revolver",
                                           "SingleRound", "Cell", "StripperBolt", "EnBloc" };
    for (unsigned w = 1; w < BG_GetNumWeapons(); ++w)
    {
        const WeaponDef *d = BG_GetWeaponDef(w);
        const WeaponVariantDef *v = BG_GetWeaponVariantDef(w);
        if (!d || !v || !v->szInternalName)
            continue;
        GunType t;
        ReloadType r;
        Classify(w, t, r);
        Com_Printf(8, "[vr] weapon %3u %-28s class %2d type %d inv %d fire %d clip %3d bolt %d seg %d dw %d offhand %d "
                      "projectile %s -> %s / %s\n",
                   w, (const char *)v->szInternalName, (int)d->weapClass, (int)d->weapType, (int)d->inventoryType,
                   (int)d->fireType, v->iClipSize, (int)d->bBoltAction, (int)d->bSegmentedReload, (int)d->bDualWield,
                   (int)d->offhandClass, d->projectileModel ? (const char *)d->projectileModel->name : "-",
                   kType[(int)t], kReload[(int)r]);
        if (v->altWeaponIndex)
            if (const WeaponVariantDef *a = BG_GetWeaponVariantDef(v->altWeaponIndex); a && a->szInternalName)
                Com_Printf(8, "[vr]     alt %s\n", (const char *)a->szInternalName);
    }
}

// a gun's parts from its own model (its bones in the model's rest pose, the origin at the grip; inches, x forward, y
// left, z up): the foregrip under the barrel a little over halfway to the muzzle (tag_flash), the ejection port at
// tag_brass. Pistols and revolvers keep their kind's (the other hand cups the grip); cached by weapon
const char *BoneName(const XModel *m, int b);

bool ViewModelBoneInTag(const char *name, float relPos[3], float relRows[3][3]);
const dvar_s *GripFromGameDvar();

// the game's gun is placed with its own grip in the controller (GameGunTag), not its origin: its parts (foregrip,
// slide, magwell, port), measured from its origin, moved with it, so reaching for them finds them where they're drawn
// how the flat game holds each gun (its own animated arms at rest, the gun ready): the right palm on its grip and the
// left palm on its forend, from tag_weapon (inches, its axes); measured once a gun, whenever the game's view model has it
// up and idle (drawn or not), and used for every gun drawn in a hand after: the gun put in the hand as the game holds it,
// the other hand's hold where the game's left hand is
struct GameHold
{
    float palm[3], lpalm[3];
    bool left = false;
    int samples = 0;
};
std::map<int, GameHold> s_gameHolds;
void MeasureGameHold()
{
    cg_s *cg = CG_GetLocalClientGlobals(s_lc);
    const playerState_s *ps = &cg->predictedPlayerState;
    const int w = (int)ps->weapon;
    if (w <= 0 || ps->weaponstate != WEAPON_READY)
        return;
    GameHold &gh = s_gameHolds[w];
    if (gh.samples >= 30)
        return;
    float wp[3], kp[3], r[3][3];
    if (!ViewModelBoneInTag("j_wrist_ri", wp, r) || !ViewModelBoneInTag("j_mid_ri_1", kp, r))
        return;
    float palm[3];
    for (int k = 0; k < 3; ++k)
        palm[k] = (wp[k] + kp[k]) * 0.5f;
    if (palm[0] * palm[0] + palm[1] * palm[1] + palm[2] * palm[2] > 20.0f * 20.0f)
        return;
    // (averaged over its first frames up: the idle sways a little)
    const float n = (float)gh.samples;
    for (int k = 0; k < 3; ++k)
        gh.palm[k] = (gh.palm[k] * n + palm[k]) / (n + 1.0f);
    float lw[3], lk[3];
    if (ViewModelBoneInTag("j_wrist_le", lw, r) && ViewModelBoneInTag("j_mid_le_1", lk, r))
    {
        float lp[3];
        for (int k = 0; k < 3; ++k)
            lp[k] = (lw[k] + lk[k]) * 0.5f;
        if (lp[0] * lp[0] + lp[1] * lp[1] + lp[2] * lp[2] < 40.0f * 40.0f)
        {
            for (int k = 0; k < 3; ++k)
                gh.lpalm[k] = gh.left ? (gh.lpalm[k] * n + lp[k]) / (n + 1.0f) : lp[k];
            gh.left = true;
        }
    }
    if (++gh.samples == 30)
        Com_Printf(8, "[vr] weapon %d held as the game holds it: right palm %.1f %.1f %.1f, left palm %s%.1f %.1f %.1f "
                      "(from tag_weapon)\n", w, gh.palm[0], gh.palm[1], gh.palm[2], gh.left ? "" : "(none) ",
                   gh.lpalm[0], gh.lpalm[1], gh.lpalm[2]);
}
const GameHold *GameHoldFor(int w)
{
    auto f = s_gameHolds.find(w);
    return f != s_gameHolds.end() && f->second.samples >= 30 && GripFromGameDvar()->current.enabled ? &f->second : nullptr;
}

void ShiftProfileToGrip(GunProfile &p, int weapon)
{
    const GameHold *gh = GameHoldFor(weapon);
    if (!gh)
        return;
    const float palm[3] = { gh->palm[0], gh->palm[1], gh->palm[2] };
    float r[3][3];
    (void)r;
    const float d[3] = { palm[1] * 0.0254f, -palm[2] * 0.0254f, palm[0] * 0.0254f }; // (minus the palm, in the body's)
    for (int k = 0; k < 3; ++k)
    {
        p.foregrip[k] += d[k];
        p.magwell[k] += d[k];
        p.slide[k] += d[k];
        p.port[k] += d[k];
    }
    // the foregrip where the game's own left hand holds this gun (the hold eases the hand there: AddArmsIk)
    if (gh->left)
    {
        const float lp[3] = { gh->lpalm[0] - palm[0], gh->lpalm[1] - palm[1], gh->lpalm[2] - palm[2] };
        if (lp[0] * lp[0] + lp[1] * lp[1] + lp[2] * lp[2] < 30.0f * 30.0f)
        {
            p.foregrip[0] = -lp[1] * 0.0254f;
            p.foregrip[1] = lp[2] * 0.0254f;
            p.foregrip[2] = -lp[0] * 0.0254f;
        }
    }
}

bool MagOpening(const XModel *xm, float out[3]); // (below: where a gun's magazine goes into it)
bool ChamberRest(const XModel *xm, float out[3]);  // (below: a break-action's chambers, shut)
// a gun whose kind and reload disagree: its working parts from how it reloads. A pump-action launcher (the China Lake)
// is pumped by its forend like a pump shotgun; a shotgun that loads itself (the SPAS: a pump shotgun's kind for its
// shell-at-a-time loading) has a charging handle, not a pump, so the hand at its forend only holds it
void FitProfileToReload(GunType type, ReloadType rt, GunProfile &p)
{
    if (rt == ReloadType::TubePump && !p.pumpIsForegrip)
    {
        const GunProfile &pump = GetGunProfile(GunType::PumpShotgun);
        memcpy(p.slide, p.foregrip, sizeof(p.slide));
        p.slideTravel = pump.slideTravel;
        p.hasSlide = true;
        p.tubeFed = true;
        p.pumpIsForegrip = true;
        if (p.port[0] == 0.0f && p.port[1] == 0.0f && p.port[2] == 0.0f)
            memcpy(p.port, pump.port, sizeof(p.port));
    }
    else if (rt == ReloadType::TubeAuto && p.pumpIsForegrip)
    {
        const GunProfile &autoSg = GetGunProfile(GunType::AutoShotgun);
        // (its own charging handle where the model has one away from the forend; else the auto shotgun's)
        float d2 = 0.0f;
        for (int k = 0; k < 3; ++k)
            d2 += (p.slide[k] - p.foregrip[k]) * (p.slide[k] - p.foregrip[k]);
        if (d2 < 0.08f * 0.08f)
            memcpy(p.slide, autoSg.slide, sizeof(p.slide));
        p.slideTravel = autoSg.slideTravel;
        p.pumpIsForegrip = false;
        p.tubeFed = true;
    }
    (void)type;
}

// a bolt-action's bolt handle: where the hand takes it, the knob out on the bolt's right (its vertices furthest right:
// the model's -y), not the bolt's own bone on its centre line; inches, the model at rest
bool BoltHandle(const XModel *xm, int bolt, float out[3])
{
    XSurface *surfs = nullptr;
    const int n = XModelGetSurfaces(xm, &surfs, 0);
    std::vector<std::array<float, 3>> pts;
    for (int si = 0; surfs && si < n; ++si)
    {
        const XSurface &sf = surfs[si];
        const GfxPackedVertex *vx = sf.verts0;
        const XRigidVertList *vl = sf.vertList;
        if (!vx || !vl)
            continue;
        for (int li = 0; li < sf.vertListCount; ++li)
        {
            const int b = vl[li].boneOffset >> 6;
            bool under = false;
            for (int a = b; a >= 0 && a < xm->numBones && !under;
                 a = a < xm->numRootBones ? -1 : a - xm->parentList[a - xm->numRootBones])
                under = a == bolt;
            for (int k = 0; k < vl[li].vertCount; ++k, ++vx)
                if (under)
                    pts.push_back({ vx->xyz[0], vx->xyz[1], vx->xyz[2] });
        }
    }
    if (pts.size() < 8)
        return false;
    float lo = 1e9f;
    for (const auto &q : pts)
        lo = std::min(lo, q[1]);
    // (the knob: the furthest-right inch of it, averaged)
    float sum[3] = {};
    int c = 0;
    for (const auto &q : pts)
        if (q[1] < lo + 0.6f)
        {
            for (int k = 0; k < 3; ++k)
                sum[k] += q[k];
            ++c;
        }
    if (!c)
        return false;
    for (int k = 0; k < 3; ++k)
        out[k] = sum[k] / c;
    return true;
}

bool MeasureGun(unsigned w, GunType type, GunProfile &out)
{
    static std::map<unsigned, std::pair<bool, GunProfile>> s_cache;
    auto it = s_cache.find(w);
    if (it != s_cache.end())
    {
        out = it->second.second;
        return it->second.first;
    }
    out = GetGunProfile(type);
    bool ok = false;
    const WeaponDef *d = BG_GetWeaponDef(w);
    const XModel *m = d && d->gunXModel ? (const XModel *)d->gunXModel[0] : nullptr;
    if (m)
    {
        // the slide, bolt or charging handle the other hand pulls back: its bone's place (every kind of gun)
        const DObjAnimMat *base = XModelGetBasePose(m);
        static const char *const kSlides[] = { "j_slide", "tag_slide", "j_bolt", "j_pump", "j_charging_handle",
                                               "j_charginghandle", "j_cocking_handle" };
        for (const char *sn : kSlides)
        {
            int sb = -1;
            for (int b = 0; b < m->numBones && b < 160 && sb < 0; ++b)
                if (!strcmp(BoneName(m, b), sn))
                    sb = b;
            if (sb >= 0 && base)
            {
                float knob[3];
                const float *t = base[sb].trans;
                // (a bolt: taken by its handle's knob, out at its side: a bolt-action's, a Dragunov's charging handle)
                if (!strcmp(sn, "j_bolt") && BoltHandle(m, sb, knob) &&
                    (type == GunType::BoltSniper || knob[1] < t[1] - 0.6f))
                {
                    Com_Printf(8, "[vr] %s's bolt handle at %.1f %.1f %.1f (the bolt %.1f %.1f %.1f)\n",
                               (const char *)m->name, knob[0], knob[1], knob[2], t[0], t[1], t[2]);
                    t = knob;
                }
                out.slide[0] = -t[1] * 0.0254f;
                out.slide[1] = t[2] * 0.0254f;
                out.slide[2] = -t[0] * 0.0254f;
                ok = true;
                break;
            }
        }
    }
    // where its magazine goes in: from its own magazine (a PM63's or a pistol's into the bottom of the grip, an MP40's
    // under the receiver ahead of it), for those fed from below
    if (m && type != GunType::Revolver && type != GunType::BreakShotgun && type != GunType::Launcher)
    {
        float mo[3];
        if (MagOpening(m, mo))
        {
            out.magwell[0] = -mo[1] * 0.0254f;
            out.magwell[1] = mo[2] * 0.0254f;
            out.magwell[2] = -mo[0] * 0.0254f;
            ok = true;
        }
    }
    if (m && type == GunType::BreakShotgun)
    {
        float co[3];
        if (ChamberRest(m, co))
        {
            out.magwell[0] = -co[1] * 0.0254f;
            out.magwell[1] = co[2] * 0.0254f;
            out.magwell[2] = -co[0] * 0.0254f;
            ok = true;
        }
    }
    if (m && type != GunType::Pistol && type != GunType::Revolver)
    {
        const DObjAnimMat *base = XModelGetBasePose(m);
        int flash = -1, brass = -1;
        for (int b = 0; b < m->numBones && b < 160; ++b)
        {
            const char *n = BoneName(m, b);
            if (!strcmp(n, "tag_flash"))
                flash = b;
            else if (!strcmp(n, "tag_brass"))
                brass = b;
        }
        auto toBody = [](const float *t, float o[3]) {
            o[0] = -t[1] * 0.0254f;
            o[1] = t[2] * 0.0254f;
            o[2] = -t[0] * 0.0254f;
        };
        if (base && flash >= 0 && base[flash].trans[0] > 8.0f)
        {
            const float *f = base[flash].trans;
            const float fg[3] = { f[0] * 0.55f, 0.0f, f[2] - 1.8f };
            toBody(fg, out.foregrip);
            ok = true;
        }
        if (base && brass >= 0)
        {
            toBody(base[brass].trans, out.port);
            ok = true;
        }
        const WeaponVariantDef *v = BG_GetWeaponVariantDef(w);
        Com_Printf(8, "[vr] %s's parts from its model %s: foregrip %.2f %.2f %.2f, port %.2f %.2f %.2f%s\n",
                   v && v->szInternalName ? (const char *)v->szInternalName : "?", m->name ? (const char *)m->name : "?",
                   out.foregrip[0], out.foregrip[1], out.foregrip[2], out.port[0], out.port[1], out.port[2],
                   ok ? "" : " (its kind's)");
    }
    s_cache[w] = { ok, out };
    return ok;
}

void ReadGame(int localClientNum)
{
    // (once a map)
    static char s_dumped[64];
    if (const char *map = Dvar_GetString("mapname"); map && strncmp(s_dumped, map, sizeof(s_dumped) - 1))
    {
        snprintf(s_dumped, sizeof(s_dumped), "%s", map);
        Com_Printf(8, "[vr] weapons of %s:\n", map);
        DumpWeapons();
    }
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    playerState_s *ps = &cg->predictedPlayerState;
    {
        // Speed Cola: in the headset, B held reloads the gun in hand (the game's own reload, animated)
        static unsigned s_fastReload = ~0u;
        if (s_fastReload == ~0u)
            s_fastReload = BG_GetPerkIndexForName("specialty_fastreload");
        s_in.autoReload = s_fastReload < 52 && BG_HasPerk(ps->perks, s_fastReload);
    }
    // the primaries, each kept in the slot it first took (a new one takes a free slot, so the guns already on the body
    // stay where they are when one is bought, traded or taken away)
    unsigned held[15];
    int nHeld = 0;
    for (int i = 0; i < 15; ++i)
    {
        const unsigned w = ps->heldWeapons[i].weapon;
        const WeaponDef *d = w ? BG_GetWeaponDef(w) : nullptr;
        if (d && d->inventoryType == WEAPINVENTORY_PRIMARY)
            held[nHeld++] = w;
    }
    for (int s = 0; s < 3; ++s)
    {
        bool still = false;
        for (int i = 0; i < nHeld; ++i)
            still |= held[i] == (unsigned)s_slotWeapon[s];
        if (!still)
            s_slotWeapon[s] = 0;
    }
    for (int i = 0; i < nHeld; ++i)
    {
        bool has = false;
        for (int s = 0; s < 3; ++s)
            has |= (unsigned)s_slotWeapon[s] == held[i];
        for (int s = 0; s < 3 && !has; ++s)
            if (!s_slotWeapon[s])
            {
                s_slotWeapon[s] = (int)held[i];
                has = true;
            }
    }
    int count = 0;
    for (int s = 0; s < 3; ++s)
    {
        const unsigned w = (unsigned)s_slotWeapon[s];
        s_in.slotId[s] = (int)w;
        s_in.slotEmpty[s] = w == 0;
        s_slotLeftWeapon[s] = 0;
        s_in.hasProfile[s] = false;
        if (!w)
            continue;
        count = s + 1;
        const WeaponDef *d = BG_GetWeaponDef(w);
        Classify(w, s_in.gunType[s], s_in.reload[s]);
        s_in.power[s] = WeaponPower(w, s_in.gunType[s]);
        MeasureGun(w, s_in.gunType[s], s_in.profile[s]);
        FitProfileToReload(s_in.gunType[s], s_in.reload[s], s_in.profile[s]);
        s_in.hasProfile[s] = true; // (measured, or its kind's)
        ShiftProfileToGrip(s_in.profile[s], w); // (every gun: as the game holds it, once measured)
        const WeaponVariantDef *v = BG_GetWeaponVariantDef(w);
        s_in.clip[s] = BG_GetAmmoInClip(ps, w);
        s_in.hasAlt[s] = v && v->altWeaponIndex > 0;
        s_in.clipSize[s] = v ? v->iClipSize : 1;
        s_in.dual[s] = d && d->bDualWield && d->dualWieldWeaponIndex;
        s_slotLeftWeapon[s] = s_in.dual[s] ? (int)d->dualWieldWeaponIndex : 0;
        s_in.dualClip[s] = s_in.dual[s] ? BG_GetAmmoInClip(ps, d->dualWieldWeaponIndex) : 0;
        if (w == ps->weapon)
            s_in.activeSlot = s;
    }
    s_in.weaponCount = count > 0 ? count : 1;
    s_specialWeapon = 0;
    if (ps->weapon)
    {
        bool known = false;
        for (int s = 0; s < 3; ++s)
            known |= (int)ps->weapon == s_slotWeapon[s] || (int)ps->weapon == s_slotLeftWeapon[s];
        const WeaponDef *ad = BG_GetWeaponDef(ps->weapon);
        if (!known && ad && (ad->inventoryType == WEAPINVENTORY_PRIMARY || ad->inventoryType == WEAPINVENTORY_ALTMODE))
            s_specialWeapon = (int)ps->weapon;
    }
    static int s_lastSpecial;
    if (s_specialWeapon != s_lastSpecial)
    {
        const WeaponVariantDef *sv = s_specialWeapon ? BG_GetWeaponVariantDef((unsigned)s_specialWeapon) : nullptr;
        Com_Printf(8, "[vr] special weapon in use: %s\n", sv && sv->szInternalName ? (const char *)sv->szInternalName : "none");
        s_lastSpecial = s_specialWeapon;
    }
    // the right hand's gun counts the special weapon's rounds meanwhile (it fires when that has rounds)
    const HandView &rh = s_out.hands[1];
    if (s_specialWeapon && rh.item >= 0 && rh.kind == ItemKind::Gun && !rh.dwLeft && rh.data >= 0 && rh.data < 3)
        s_in.clip[rh.data] = BG_GetAmmoInClip(ps, (unsigned)s_specialWeapon);
    // the gun in use's rounds (not the weapon the game holds this moment: a grenade being thrown has none)
    s_in.clipAmmo = s_in.clip[s_in.activeSlot >= 0 && s_in.activeSlot < 3 ? s_in.activeSlot : 0];
    // the lethal grenade the player carries (the stick grenade on the WaW maps, the frag elsewhere): its own model,
    // its own count
    {
        int lethal = 0;
        for (int i = 0; i < 15 && !lethal; ++i)
        {
            const unsigned w = ps->heldWeapons[i].weapon;
            const WeaponDef *d = w ? BG_GetWeaponDef(w) : nullptr;
            if (d && d->inventoryType == WEAPINVENTORY_OFFHAND && d->offhandClass == OFFHAND_CLASS_FRAG_GRENADE)
                lethal = (int)w;
        }
        if (lethal != s_lethalWeapon)
        {
            const WeaponVariantDef *lv = lethal ? BG_GetWeaponVariantDef((unsigned)lethal) : nullptr;
            const char *ln = lv && lv->szInternalName ? (const char *)lv->szInternalName : "";
            s_lethalStick = strstr(ln, "stielhand") || strstr(ln, "stick");
            Com_Printf(8, "[vr] lethal grenade: %s%s\n", lethal ? ln : "none", s_lethalStick ? " (a stick grenade)" : "");
            s_lethalWeapon = lethal;
        }
        s_in.stickGrenade = s_lethalStick;
        s_in.grenades = lethal ? BG_WeaponAmmo(ps, (unsigned)lethal)
                               : ps->offHandIndex > 0 ? BG_WeaponAmmo(ps, ps->offHandIndex) : 0;
    }
    // the tactical: an offhand that isn't a frag (the monkey bomb, Gersh device, QED, Matryoshka dolls)
    s_tacticalWeapon = 0;
    s_in.tacticals = 0;
    // the melee weapon: the Bowie knife (or the sickle) over the plain knife once the player has it
    {
        int melee = 0;
        for (int i = 0; i < 15; ++i)
        {
            const unsigned w = ps->heldWeapons[i].weapon;
            const WeaponDef *d = w ? BG_GetWeaponDef(w) : nullptr;
            const WeaponVariantDef *v = w ? BG_GetWeaponVariantDef(w) : nullptr;
            if (d && d->inventoryType == WEAPINVENTORY_MELEE)
            {
                const bool plain = v && v->szInternalName && !strcmp((const char *)v->szInternalName, "knife_zm");
                if (!melee || !plain)
                    melee = (int)w;
            }
        }
        if (melee != s_meleeWeapon)
        {
            const WeaponDef *md = melee ? BG_GetWeaponDef((unsigned)melee) : nullptr;
            const WeaponVariantDef *mv = melee ? BG_GetWeaponVariantDef((unsigned)melee) : nullptr;
            Com_Printf(8, "[vr] melee weapon: %s (model %s)\n",
                       mv && mv->szInternalName ? (const char *)mv->szInternalName : "none",
                       md && md->worldModel && md->worldModel[0] ? (const char *)((const XModel *)md->worldModel[0])->name : "-");
            s_meleeWeapon = melee;
        }
    }
    // the mine: a placeable item (claymore, Bouncing Betty, Spikemore)
    s_mineWeapon = 0;
    s_in.mines = 0;
    for (int i = 0; i < 15; ++i)
    {
        const unsigned w = ps->heldWeapons[i].weapon;
        const WeaponDef *d = w ? BG_GetWeaponDef(w) : nullptr;
        if (d && d->inventoryType == WEAPINVENTORY_ITEM && d->offhandClass == OFFHAND_CLASS_GEAR && BG_WeaponAmmo(ps, w) > 0)
        {
            s_mineWeapon = (int)w;
            s_in.mines = BG_WeaponAmmo(ps, w);
            break;
        }
    }
    for (int i = 0; i < 15; ++i)
    {
        const unsigned w = ps->heldWeapons[i].weapon;
        const WeaponDef *d = w ? BG_GetWeaponDef(w) : nullptr;
        if (d && d->inventoryType == WEAPINVENTORY_OFFHAND && d->offhandClass != OFFHAND_CLASS_FRAG_GRENADE &&
            d->offhandClass != OFFHAND_CLASS_NONE && (int)w != ps->offHandIndex)
        {
            s_tacticalWeapon = (int)w;
            s_in.tacticals = BG_WeaponAmmo(ps, w);
            break;
        }
    }
}

// a perk the player just got (the host's bo1_teamperks, as the second screen reads it)
std::string s_perksSeen;
bool s_perksInit;
char NewPerk(int localClientNum)
{
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    const int ci = cg->predictedPlayerState.clientNum;
    const char *info = CL_GetConfigString(0);
    const char *all = info && *info ? Info_ValueForKey((char *)info, "bo1_teamperks") : "";
    for (int i = 0; all && *all && i < ci; ++i)
    {
        all = strchr(all, ',');
        all = all ? all + 1 : nullptr;
    }
    const std::string mine = all ? std::string(all, strcspn(all, ",")) : std::string();
    char got = 0;
    if (s_perksInit)
        for (char c : mine)
            if (s_perksSeen.find(c) == std::string::npos)
                got = c;
    s_perksSeen = mine;
    s_perksInit = true;
    return got;
}

// --------------------------------------------------------------------------------------------------------------------
// models

const XModel *FindModel(const char *name)
{
    if (!name || !*name || DB_IsXAssetDefault(ASSET_TYPE_XMODEL, name))
        return nullptr;
    return DB_FindXAssetHeader(ASSET_TYPE_XMODEL, (char *)name, false, -1).model;
}

// the knife in a reverse grip (as the game's own arms hold it): its blade out of the bottom of the fist (the little
// finger's side), along the line a pistol's grip takes through the hand (raked back a little), its edge forward. Where
// along it a strike is felt: metres from the fist (the blade's middle)
float KnifeBladeLean()
{
    return 15.0f * 3.14159265f / 180.0f;
}
// the blade's direction and its edge's, from the hand's axes (forward, left, up)
void KnifeBlade(const float axis[3][3], float blade[3], float edge[3])
{
    const float c = cosf(KnifeBladeLean()), sn = sinf(KnifeBladeLean());
    for (int k = 0; k < 3; ++k)
    {
        blade[k] = -axis[2][k] * c - axis[0][k] * sn;
        edge[k] = axis[0][k] * c - axis[2][k] * sn;
    }
}
const float kKnifeStrikeAt = 0.2f;

// the perk bottles (their models, and the game's drinking weapons: the same names), by the perk's letter
const char *const kBottleNames[][2] = {
    { "J", "zombie_perk_bottle_jugg" },     { "Q", "zombie_perk_bottle_revive" },
    { "S", "zombie_perk_bottle_sleight" },  { "D", "zombie_perk_bottle_doubletap" },
    { "M", "zombie_perk_bottle_marathon" }, { "P", "zombie_perk_bottle_nuke" },
    { "X", "zombie_perk_bottle_deadshot" }, { "K", "zombie_perk_bottle_additionalprimaryweapon" },
};
// a perk's letter from its bottle weapon's name (the longest name it begins with: "..._doubletap" not "..._d")
char PerkLetterForBottle(const char *wn)
{
    char best = 0;
    size_t bl = 0;
    for (const auto &n : kBottleNames)
    {
        const size_t l = strlen(n[1]);
        if (wn && !strncmp(wn, n[1], l) && l > bl)
        {
            best = n[0][0];
            bl = l;
        }
    }
    return best ? best : '?';
}

const XModel *SodaModel(int letter)
{
    const auto &kNames = kBottleNames;
    static std::map<int, const XModel *> s_cache;
    auto it = s_cache.find(letter);
    if (it != s_cache.end())
        return it->second;
    const XModel *m = nullptr;
    for (const auto &n : kNames)
        if (n[0][0] == letter)
            m = FindModel(n[1]);
    if (!m)
        m = FindModel("zombie_perk_bottle_jugg"); // any bottle (an empty one too)
    Com_Printf(8, "[vr] perk bottle model for '%c': %s\n", letter ? letter : '-',
               m ? (const char *)m->name : "(none loaded)");
    s_cache[letter] = m;
    return m;
}

const XModel *GrenadeModel()
{
    static const XModel *s_m;
    static bool s_tried;
    // the lethal the player carries: its own model
    if (s_lethalWeapon > 0)
    {
        const WeaponDef *ld = BG_GetWeaponDef((unsigned)s_lethalWeapon);
        if (ld && ld->worldModel && ld->worldModel[0])
            return (const XModel *)ld->worldModel[0];
    }
    if (!s_tried)
    {
        s_tried = true;
        const int w = BG_FindWeaponIndexForName("frag_grenade_zm");
        const WeaponDef *d = w > 0 ? BG_GetWeaponDef(w) : nullptr;
        s_m = d && d->worldModel && d->worldModel[0] ? (const XModel *)d->worldModel[0] : nullptr;
    }
    return s_m;
}

// a gun held in a hand: its first-person (high-detail) model, without the arms; the world model if it has none
const XModel *HeldGunModel(int slot)
{
    const WeaponDef *d = slot >= 0 && slot < 3 && s_slotWeapon[slot] > 0 ? BG_GetWeaponDef(s_slotWeapon[slot]) : nullptr;
    if (d && d->gunXModel && d->gunXModel[0])
        return (const XModel *)d->gunXModel[0];
    return d && d->worldModel && d->worldModel[0] ? (const XModel *)d->worldModel[0] : nullptr;
}

// the loaded models whose names hold a piece of text, to the console (finding stand-in models)
void ListModelsHit(XAssetHeader h, void *data)
{
    const XModel *m = h.model;
    const char *needle = (const char *)data;
    if (m && m->name && strstr((const char *)m->name, needle))
        Com_Printf(8, "[vr] model: %s\n", (const char *)m->name);
}

void ListFxHit(XAssetHeader h, void *data)
{
    const FxEffectDef *f = h.fx;
    const char *needle = (const char *)data;
    if (f && f->name && strstr((const char *)f->name, needle))
        Com_Printf(8, "[vr] fx: %s\n", (const char *)f->name);
}

// a loaded effect by name (nullptr if the map has none by that name)
struct FxSearch
{
    const char *name;
    const FxEffectDef *found;
};
void FindFxHit(XAssetHeader h, void *data)
{
    FxSearch *s = (FxSearch *)data;
    if (!s->found && h.fx && h.fx->name && !strcmp((const char *)h.fx->name, s->name))
        s->found = h.fx;
}
const FxEffectDef *FxNamed(const char *name)
{
    FxSearch search = { name, nullptr };
    DB_EnumXAssets_FastFile(ASSET_TYPE_FX, FindFxHit, &search, false);
    return search.found;
}

void ListModels(const char *needle)
{
    DB_EnumXAssets_FastFile(ASSET_TYPE_XMODEL, ListModelsHit, (void *)needle, false);
}

// a loaded model by name (nullptr if the map has none by that name)
struct ModelSearch
{
    const char *name;
    const XModel *found;
};
void FindModelHit(XAssetHeader h, void *data)
{
    ModelSearch *s = (ModelSearch *)data;
    if (!s->found && h.model && h.model->name && !strcmp((const char *)h.model->name, s->name))
        s->found = h.model;
}
const XModel *ModelNamed(const char *name)
{
    static std::map<std::string, const XModel *> s_cache;
    auto it = s_cache.find(name);
    if (it != s_cache.end())
        return it->second;
    ModelSearch search = { name, nullptr };
    DB_EnumXAssets_FastFile(ASSET_TYPE_XMODEL, FindModelHit, &search, false);
    s_cache[name] = search.found;
    return search.found;
}

// a round for a slot's gun: the game's own ejected-case models (the maps have no magazine or loose-round models)
const XModel *RoundModel(int slot)
{
    const GunType t = s_in.gunType[slot >= 0 && slot < 3 ? slot : 0];
    const ReloadType r = s_in.reload[slot >= 0 && slot < 3 ? slot : 0];
    // a launcher's round is its rocket / grenade, the crossbow's its bolt, the ballistic knife's its blade: the model
    // the weapon fires
    if (t == GunType::Launcher)
    {
        const int w = s_slotWeapon[slot >= 0 && slot < 3 ? slot : 0];
        const WeaponDef *d = w > 0 ? BG_GetWeaponDef((unsigned)w) : nullptr;
        if (d && d->projectileModel)
            return (const XModel *)d->projectileModel;
    }
    if (t == GunType::PumpShotgun || t == GunType::AutoShotgun || t == GunType::BreakShotgun || r == ReloadType::TubePump)
        return ModelNamed("fx_shotgun_shell");
    if (t == GunType::Pistol || t == GunType::Smg || t == GunType::Revolver)
        return ModelNamed("fx_pistol_shell");
    return ModelNamed("fx_rifle_shell");
}

// a magazine with no model of its own is drawn as a staggered stack of rounds, this many
constexpr int kMagRounds = 7;

const XModel *ModelFor(ItemKind kind, int data)
{
    const int slot = data >= 0 && data < 3 ? data : 0;
    const WeaponDef *d = s_slotWeapon[slot] > 0 ? BG_GetWeaponDef(s_slotWeapon[slot]) : nullptr;
    switch (kind)
    {
    case ItemKind::Gun: return d && d->worldModel && d->worldModel[0] ? (const XModel *)d->worldModel[0] : nullptr;
    case ItemKind::Pin: return nullptr;
    case ItemKind::Knife:
    {
        // the game's melee weapon: the knife, or the Bowie knife (the sickle) once bought
        const WeaponDef *md = s_meleeWeapon > 0 ? BG_GetWeaponDef((unsigned)s_meleeWeapon) : nullptr;
        if (md && md->worldModel && md->worldModel[0])
            return (const XModel *)md->worldModel[0];
        return ModelNamed("t5_knife_sog");
    }
    case ItemKind::Magazine: return d && d->worldClipModel ? (const XModel *)d->worldClipModel : RoundModel(slot);
    case ItemKind::Shell: return RoundModel(slot);
    case ItemKind::Grenade:
        if (data == 1 || data == 2)
        {
            // the tactical's own model (the monkey, the Gersh device ...), the mine's (the claymore ...)
            const int gw = data == 1 ? s_tacticalWeapon : s_mineWeapon;
            const WeaponDef *td = gw > 0 ? BG_GetWeaponDef((unsigned)gw) : nullptr;
            if (td && td->worldModel && td->worldModel[0])
                return (const XModel *)td->worldModel[0];
        }
        return GrenadeModel();
    case ItemKind::Soda: return SodaModel(data);
    default: return nullptr; // pins: too small to draw
    }
}

// --------------------------------------------------------------------------------------------------------------------
// the world: the engine's physics (world 0, the breakable pieces'), or a simple fall for things without a model

PhysPreset s_preset;
void InitPreset()
{
    if (s_preset.mass > 0.0f)
        return;
    s_preset.name = "bo1vr_prop";
    s_preset.mass = 4.0f;
    s_preset.bounce = 0.25f;
    s_preset.friction = 0.7f;
    s_preset.bulletForceScale = 1.0f;
    s_preset.explosiveForceScale = 1.0f;
    s_preset.sndAliasPrefix = "";
    s_preset.gravityScale = 1.0f;
}

struct Prop
{
    ItemKind kind;
    int data;
    const XModel *model;
    int physId; // 0: no physics object (a simple fall)
    float pos[3], quat[4], vel[3]; // the world's, inches
    unsigned short lighting;
    int age; // frames
};
std::map<int, Prop> s_props;

struct Machine
{
    int ent;
    const char *name = "";
    bool pap;
    float button[3];   // the world's
    unsigned glow = 0; // a glow on the button while a hand is near
    int lastPress = -100000;
    bool armed = true; // pressed again only after the hand has left it
};
std::vector<Machine> s_machines;
int s_lastSpawn = -1;

// (testing: to the n-th nearest use trigger, a little in front of it, facing its middle)
void ToNearestTrigger(int localClientNum, int n)
{
    if (!com_sv_running || !com_sv_running->current.enabled)
        return;
    std::vector<std::pair<float, int>> nearby;
    for (int i = 0; i < 1022; ++i)
    {
        const gentity_s *g = &g_entities[i];
        if (!g->r.inuse || (g->classname != scr_const.trigger_use && g->classname != scr_const.trigger_use_touch))
            continue;
        const float dx = (g->r.absmin[0] + g->r.absmax[0]) * 0.5f - s_viewOrg[0],
                    dy = (g->r.absmin[1] + g->r.absmax[1]) * 0.5f - s_viewOrg[1];
        nearby.push_back({ dx * dx + dy * dy, i });
    }
    std::sort(nearby.begin(), nearby.end());
    if ((int)nearby.size() < n)
        return;
    const gentity_s *g = &g_entities[nearby[n - 1].second];
    const float c[3] = { (g->r.absmin[0] + g->r.absmax[0]) * 0.5f, (g->r.absmin[1] + g->r.absmax[1]) * 0.5f,
                         g->r.absmin[2] };
    // from where the player is now, stopping 20 in short of its middle
    float d[2] = { c[0] - s_viewOrg[0], c[1] - s_viewOrg[1] };
    const float l = std::max(1.0f, sqrtf(d[0] * d[0] + d[1] * d[1]));
    d[0] /= l;
    d[1] /= l;
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "setviewpos %.0f %.0f %.0f %.0f\n", c[0] - d[0] * 20.0f, c[1] - d[1] * 20.0f, c[2] + 2.0f,
             atan2f(d[1], d[0]) * 180.0f / 3.14159265f);
    Cbuf_AddText(localClientNum, cmd);
    Com_Printf(8, "[vr] to use trigger %d (%.0f %.0f %.0f .. %.0f %.0f %.0f): %s", nearby[n - 1].second, g->r.absmin[0],
               g->r.absmin[1], g->r.absmin[2], g->r.absmax[0], g->r.absmax[1], g->r.absmax[2], cmd);
}

void ToNearestMachine(int localClientNum)
{
    if (s_machines.empty())
        return;
    // to the nearest machine, facing its button an arm's length away
    const Machine *best = nullptr;
    float bd = 1e30f;
    for (const Machine &mc : s_machines)
    {
        const float dx = mc.button[0] - s_viewOrg[0], dy = mc.button[1] - s_viewOrg[1];
        Com_Printf(8, "[vr] machine %d (%s) button at %.0f %.0f %.0f\n", mc.ent, mc.name, mc.button[0],
                   mc.button[1], mc.button[2]);
        if (dx * dx + dy * dy < bd)
        {
            bd = dx * dx + dy * dy;
            best = &mc;
        }
    }
    const centity_s *mcent = CG_GetEntity(localClientNum, (unsigned)best->ent);
    float out[2] = { best->button[0] - mcent->pose.origin[0], best->button[1] - mcent->pose.origin[1] };
    const float l = sqrtf(out[0] * out[0] + out[1] * out[1]);
    if (l > 1.0f)
    {
        out[0] /= l;
        out[1] /= l;
        const float yaw = atan2f(-out[1], -out[0]) * 180.0f / 3.14159265f;
        char cmd[128];
        snprintf(cmd, sizeof(cmd), "setviewpos %.0f %.0f %.0f %.0f\n", best->button[0] + out[0] * 22.0f,
                 best->button[1] + out[1] * 22.0f, mcent->pose.origin[2] + 24.0f, yaw);
        Cbuf_AddText(localClientNum, cmd);
        Com_Printf(8, "[vr] to the machine: %s", cmd);
    }
}

class EngineWorld : public World
{
public:
    void Spawn(int item, ItemKind kind, int data, const Pose &pose, const float vel[3]) override
    {
        Remove(item);
        InitPreset();
        Prop p = {};
        p.kind = kind;
        p.data = data;
        p.model = ModelFor(kind, data);
        ToWorld(pose.pos, p.pos);
        float axis[3][3];
        RotToWorldAxes(pose.rot, axis);
        AxisToQuat(axis, p.quat);
        DirToWorld(vel, p.vel);
        if (p.model)
        {
            float mins[3], maxs[3];
            XModelGetBounds(p.model, mins, maxs);
            if (mins[0] < maxs[0] && mins[1] < maxs[1] && mins[2] < maxs[2])
            {
                float spin[3] = { 0.0f, 0.0f, 0.0f };
                Sys_EnterCriticalSection(CRITSECT_PHYSICS);
                PhysObjUserData *u = DynEntPieces_SpawnPhysObj(p.model->name, 0, mins, maxs, p.pos, p.quat, p.vel,
                                                               spin, &s_preset);
                Sys_LeaveCriticalSection(CRITSECT_PHYSICS);
                p.physId = u ? (int)PTR32_ENCODE(u) : 0;
            }
        }
        s_props[item] = p;
        s_lastSpawn = item;
        Com_Printf(8, "[vr] prop %d: %s, %s, at %.0f %.0f %.0f moving %.0f %.0f %.0f\n", item,
                   p.model ? (const char *)p.model->name : "(no model)", p.physId ? "physics" : "simple fall", p.pos[0],
                   p.pos[1], p.pos[2], p.vel[0], p.vel[1], p.vel[2]);
    }
    bool GetPose(int item, Pose &pose) override
    {
        auto it = s_props.find(item);
        if (it == s_props.end())
            return false;
        const Prop &p = it->second;
        ToTracking(p.pos, pose.pos);
        float axis[3][3];
        UnitQuatToAxis(p.quat, axis);
        WorldAxesToRot(axis, pose.rot);
        return true;
    }
    void Remove(int item) override
    {
        auto it = s_props.find(item);
        if (it == s_props.end())
            return;
        if (it->second.physId)
        {
            Sys_EnterCriticalSection(CRITSECT_PHYSICS);
            Phys_ObjDestroy(0, it->second.physId);
            Sys_LeaveCriticalSection(CRITSECT_PHYSICS);
        }
        s_props.erase(it);
    }
    // the props' places this frame (physics objects read back; the rest fall to about the floor's height)
    void Tick(float dt)
    {
        for (auto it = s_props.begin(); it != s_props.end();)
        {
            Prop &p = it->second;
            ++p.age;
            if (p.age == 45)
                Com_Printf(8, "[vr] prop %d after 0.75 s: at %.0f %.0f %.0f\n", it->first, p.pos[0], p.pos[1], p.pos[2]);
            if (p.physId)
            {
                Sys_EnterCriticalSection(CRITSECT_PHYSICS);
                Phys_ObjGetInterpolatedState(p.physId, p.pos, p.quat);
                Sys_LeaveCriticalSection(CRITSECT_PHYSICS);
            }
            else
            {
                const float floorZ = s_eyeOrg[2] - 64.0f; // standing eye height above the floor
                p.vel[2] -= 386.0f * dt;
                for (int i = 0; i < 3; ++i)
                    p.pos[i] += p.vel[i] * dt;
                if (p.pos[2] < floorZ)
                {
                    p.pos[2] = floorZ;
                    p.vel[0] = p.vel[1] = p.vel[2] = 0.0f;
                }
            }
            // pins and empty bottles go after a while; anything fallen out of the world at once
            const bool old = (p.kind == ItemKind::Pin || p.kind == ItemKind::Magazine || (p.kind == ItemKind::Soda && p.data == 0)) &&
                             p.age > 60 * 20;
            if (old || p.pos[2] < s_viewOrg[2] - 4000.0f)
            {
                if (p.physId)
                {
                    Sys_EnterCriticalSection(CRITSECT_PHYSICS);
                    Phys_ObjDestroy(0, p.physId);
                    Sys_LeaveCriticalSection(CRITSECT_PHYSICS);
                }
                it = s_props.erase(it);
            }
            else
                ++it;
        }
    }
} s_world;

// what is drawn this frame besides the physics props: things held (not the gun in use) and things flying to a hand
struct DrawItem
{
    const XModel *model;
    float pos[3], quat[4];
    float scale = 1.0f;
};
std::vector<DrawItem> s_draw;
unsigned short s_drawLighting[64];

// a magazine drawn as rounds (no model of its own): true, and where its rounds go (along the magazine, staggered)
bool IsRoundStack(ItemKind kind, int data)
{
    if (kind != ItemKind::Magazine)
        return false;
    const int slot = data >= 0 && data < 3 ? data : 0;
    const WeaponDef *d = s_slotWeapon[slot] > 0 ? BG_GetWeaponDef(s_slotWeapon[slot]) : nullptr;
    return !(d && d->worldClipModel);
}
// a round in a magazine points along the gun (the case models' long axis is their y)
void RoundAxis(const float axis[3][3], float out[3][3])
{
    for (int k = 0; k < 3; ++k)
    {
        out[0][k] = -axis[1][k];
        out[1][k] = axis[0][k];
        out[2][k] = axis[2][k];
    }
}
void RoundStackOffset(int i, const float axis[3][3], float out[3])
{
    // stacked down the magazine (the model's -z), a round's width apart, staggered side to side
    const float down = i * 0.32f, side = (i & 1) ? 0.12f : -0.12f;
    for (int k = 0; k < 3; ++k)
        out[k] = -axis[2][k] * down + axis[1][k] * side;
}

// --------------------------------------------------------------------------------------------------------------------
// scripted gestures for the simulated hands

enum class Src : uint8_t
{
    Stay,    // where it is
    Rest,    // its rest place (arg 1: at the mouth, tipped; 2: held up in front of the eyes; 3: down at the feet)
    Zone,    // a holster (arg: the zone)
    GunPart, // a part of the gun in the other hand (arg: 0 magwell, 1 slide, 2 foregrip)
    Offset,  // from where the step began, along the other hand's gun's back axis (arg: centimetres)
    PointAt, // aim at the newest prop
    Lift,    // up and forward (arg: centimetres), moving fast (a throw); arg < 0: a sideways swing
    Button,  // the fingertip to the nearest machine's button (arg: centimetres short of it)
};

struct Step
{
    int frames;
    int hand; // 0 off hand, 1 gun hand, 2 both (the off hand moves; both triggers)
    Src src;
    int arg;
    float squeeze, trigger;
    bool b;
    bool a = false;
};

struct Script
{
    const char *name;
    std::vector<Step> steps;
};

// a scope on a gun's model: its eyepiece (the rear of the tube above the bore), how big, how long; inches, the model at
// rest. None: a gun without a tube above its bore
struct ScopeGeom
{
    bool ok = false;
    float lens[3] = {};
    float radius = 0.0f, length = 0.0f;
};
const ScopeGeom &MeasureScope(const XModel *xm, const unsigned *hidden = nullptr)
{
    // (the parts the weapon hides left out: another scope's, an attachment it doesn't have)
    static std::map<std::pair<const XModel *, unsigned>, ScopeGeom> s_cache;
    unsigned key = 0;
    for (int i = 0; hidden && i < 5; ++i)
        key = key * 31u + hidden[i];
    auto it = s_cache.find({ xm, key });
    if (it != s_cache.end())
        return it->second;
    ScopeGeom &g = s_cache[{ xm, key }];
    // the bore's height: its flash tag's
    float bore = 0.0f;
    if (const DObjAnimMat *base = XModelGetBasePose(xm))
        for (int b = 0; b < xm->numBones && b < 160; ++b)
            if (!strcmp(BoneName(xm, b), "tag_flash"))
                bore = base[b].trans[2];
    XSurface *surfs = nullptr;
    const int n = XModelGetSurfaces(xm, &surfs, 0);
    std::vector<std::array<float, 3>> pts;
    for (int si = 0; surfs && si < n; ++si)
    {
        const XSurface &sf = surfs[si];
        const GfxPackedVertex *vx = sf.verts0;
        const XRigidVertList *vl = sf.vertList;
        if (!vx || !vl)
            continue;
        for (int li = 0; li < sf.vertListCount; ++li)
        {
            const int b = vl[li].boneOffset >> 6;
            bool off = false;
            for (int a = b; hidden && a >= 0 && a < xm->numBones && a < 160 && !off;
                 a = a < xm->numRootBones ? -1 : a - xm->parentList[a - xm->numRootBones])
                off = (hidden[a >> 5] & (0x80000000u >> (a & 31))) != 0;
            for (int k = 0; k < vl[li].vertCount; ++k, ++vx)
                if (!off && vx->xyz[2] > bore + 1.0f && fabsf(vx->xyz[1]) < 2.0f)
                    pts.push_back({ vx->xyz[0], vx->xyz[1], vx->xyz[2] });
        }
    }
    if (pts.size() < 30)
        return g;
    float top = -1e9f;
    for (const auto &q : pts)
        top = std::max(top, q[2]);
    // the tube: within two and a half inches of the top
    std::vector<float> xs;
    for (const auto &q : pts)
        if (q[2] > top - 2.5f)
            xs.push_back(q[0]);
    if (xs.size() < 20)
        return g;
    std::sort(xs.begin(), xs.end());
    const float rear = xs[xs.size() * 3 / 100], front = xs[xs.size() * 97 / 100];
    if (GunLogDvarOn())
    {
        // (testing, vr_gunLog: the tube's verts by inch, back to front: how many, how high, how wide)
        for (float x0 = std::floor(xs.front()); x0 <= xs.back(); x0 += 1.0f)
        {
            int c = 0;
            float lo = 1e9f, hi = -1e9f, wl = 1e9f, wh = -1e9f;
            for (const auto &q : pts)
                if (q[2] > top - 2.5f && q[0] >= x0 && q[0] < x0 + 1.0f)
                {
                    ++c;
                    lo = std::min(lo, q[2]);
                    hi = std::max(hi, q[2]);
                    wl = std::min(wl, q[1]);
                    wh = std::max(wh, q[1]);
                }
            if (c)
                Com_Printf(8, "[vr] scope slice %.0f: %d verts, z %.2f..%.2f, y %.2f..%.2f\n", x0, c, lo, hi, wl, wh);
        }
    }
    float zl = 1e9f, zh = -1e9f, yl = 1e9f, yh = -1e9f;
    for (const auto &q : pts)
        if (q[2] > top - 2.5f && q[0] < rear + 1.0f)
        {
            zl = std::min(zl, q[2]);
            zh = std::max(zh, q[2]);
            yl = std::min(yl, q[1]);
            yh = std::max(yh, q[1]);
        }
    if (zh < zl || front - rear < 3.0f)
        return g;
    g.lens[0] = rear + 0.4f; // (the glass sits a little inside the eyecup)
    g.lens[1] = (yl + yh) * 0.5f;
    g.lens[2] = (zl + zh) * 0.5f;
    g.radius = std::clamp((zh - zl) * 0.5f * 0.75f, 0.3f, 1.1f);
    g.length = front - rear;
    g.ok = true;
    Com_Printf(8, "[vr] %s's scope: eyepiece %.1f %.1f %.1f, radius %.2f, %.1f long\n", (const char *)xm->name, g.lens[0],
               g.lens[1], g.lens[2], g.radius, g.length);
    return g;
}

const std::vector<Script> &Scripts()
{
    static const std::vector<Script> s = {
        { "reload", {
            { 3, 1, Src::Stay, 0, 1, 0, true },                   // B: the magazine drops
            { 12, 0, Src::Zone, Body::ZoneHipLeft, 0, 0, false }, // to the hip
            { 3, 0, Src::Stay, 0, 1, 0, false },                  // take a magazine
            { 12, 0, Src::GunPart, 0, 1, 0, false },              // into the magwell
            { 3, 0, Src::Stay, 0, 0, 0, false },
            { 8, 0, Src::GunPart, 1, 0, 0, false },               // to the slide
            { 3, 0, Src::Stay, 0, 1, 0, false },                  // grip it
            { 6, 0, Src::Offset, 9, 1, 0, false },                // pull it back
            { 3, 0, Src::Stay, 0, 0, 0, false },                  // let go: racked
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
        { "shellhold", {                                          // (testing: a round or a shell held up to look at)
            { 12, 0, Src::Zone, Body::ZoneHipLeft, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 20, 0, Src::Rest, 2, 1, 0, false },
            { 600, 0, Src::Stay, 0, 1, 0, false },
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
        { "maghold", {                                            // (testing: a magazine held up to look at)
            { 12, 0, Src::Zone, Body::ZoneHipLeft, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 20, 0, Src::Rest, 2, 1, 0, false },
            { 600, 0, Src::Stay, 0, 1, 0, false },
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
        { "grenade", {
            { 12, 0, Src::Zone, Body::ZoneChest, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },                  // take one
            { 10, 0, Src::Rest, 0, 1, 0, false },
            { 3, 0, Src::Stay, 0, 1, 1, false },                  // the trigger pulls the pin
            { 5, 0, Src::Lift, 60, 1, 0, false },                 // up and out (10 m/s, a real throw)
            { 2, 0, Src::Lift, 60, 0, 0, false },                 // let go moving: thrown
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
        { "cook", {                                               // (testing) a grenade taken, its pin out, the lever let go (A),
                                                                  // held cooking, then thrown
            { 12, 0, Src::Zone, Body::ZoneChest, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 10, 0, Src::Rest, 2, 1, 0, false },
            { 3, 0, Src::Stay, 0, 1, 1, false },
            { 30, 0, Src::Stay, 0, 1, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false, true },
            { 150, 0, Src::Stay, 0, 1, 0, false },
            { 5, 0, Src::Lift, 60, 1, 0, false },
            { 2, 0, Src::Lift, 60, 0, 0, false },
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
        { "drop", {
            { 16, 1, Src::Rest, 0, 1, 0, false },                 // (looking down)
            { 4, 1, Src::Lift, 10, 1, 0, false },                 // tossed forward
            { 2, 1, Src::Lift, 10, 0, 0, false },                 // the gun hand opens: the gun flies
            { 90, 1, Src::Rest, 0, 0, 0, false },
            { 20, 0, Src::PointAt, 0, 0, 0, false },              // the off hand points at it (highlighted)
            { 3, 0, Src::PointAt, 0, 1, 0, false },               // squeeze: it flies over
            { 40, 0, Src::Rest, 0, 1, 0, false },
            { 6, 0, Src::Rest, 0, 1, 1, false },                  // fired left-handed
            { 3, 0, Src::Rest, 0, 1, 0, false } } },
        { "giveback", {                                           // the off hand's gun over the right shoulder, the gun hand takes it
            { 10, 0, Src::Zone, Body::ZoneShoulderRight, 1, 0, false },
            { 2, 0, Src::Stay, 0, 0, 0, false },
            { 10, 1, Src::Zone, Body::ZoneShoulderRight, 0, 0, false },
            { 3, 1, Src::Stay, 0, 1, 0, false },
            { 10, 1, Src::Rest, 0, 1, 0, false },
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
        { "drink", {                                             // the left hand's bottle to the mouth, drunk
            { 12, 0, Src::Rest, 1, 1, 0, false },
            { 160, 0, Src::Stay, 0, 1, 0, false },
            { 10, 0, Src::Rest, 0, 1, 0, false },
            { 2, 0, Src::Rest, 0, 0, 0, false } } },
        { "soda", {
            { 40, 0, Src::PointAt, 0, 0, 0, false },
            { 3, 0, Src::PointAt, 0, 1, 0, false },
            { 45, 0, Src::Rest, 0, 1, 0, false },
            { 10, 0, Src::Rest, 1, 1, 0, false },                 // to the mouth, tipped
            { 50, 0, Src::Stay, 0, 1, 0, false },
            { 10, 0, Src::Rest, 0, 1, 0, false },
            { 2, 0, Src::Rest, 0, 0, 0, false } } },              // the empty bottle drops
        { "dualfire", {                                           // the left hand takes the gun over the left shoulder
            { 12, 0, Src::Zone, Body::ZoneShoulderLeft, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 12, 0, Src::Rest, 2, 1, 0, false },                 // held up in front of the eyes
            { 120, 2, Src::Stay, 0, 1, 1, false },                // both triggers
            { 3, 2, Src::Stay, 0, 1, 0, false },
            { 12, 0, Src::Rest, 0, 1, 0, false } } },
        { "magshow", {                                            // a magazine out, held up a while, and in
            { 3, 1, Src::Stay, 0, 1, 0, true },
            { 12, 0, Src::Zone, Body::ZoneHipLeft, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 12, 0, Src::Rest, 2, 1, 0, false },                 // held up in front of the eyes
            { 300, 0, Src::Stay, 0, 1, 0, false },
            { 12, 0, Src::GunPart, 0, 1, 0, false },
            { 3, 0, Src::Stay, 0, 0, 0, false },
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
        { "leftreload", {                                         // (testing: left-handed) the long gun over the right shoulder
                                                                  // taken by the left hand, its magazine out (Y), the right
                                                                  // hand reloads and racks it, the left fires
            { 14, 0, Src::Zone, Body::ZoneShoulderRight, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 14, 0, Src::Rest, 2, 1, 0, false },                 // held up in front of the eyes
            { 20, 0, Src::Stay, 0, 1, 1, false },                 // a few shots
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, true },                   // Y: the magazine drops
            { 12, 1, Src::Zone, Body::ZoneHipLeft, 0, 0, false }, // the right hand to the hip
            { 3, 1, Src::Stay, 0, 1, 0, false },                  // a magazine
            { 12, 1, Src::GunPart, 0, 1, 0, false },              // into the magwell
            { 3, 1, Src::Stay, 0, 0, 0, false },
            { 8, 1, Src::GunPart, 1, 0, 0, false },               // to the charging handle
            { 3, 1, Src::Stay, 0, 1, 0, false },
            { 6, 1, Src::Offset, 9, 1, 0, false },
            { 3, 1, Src::Stay, 0, 0, 0, false },                  // let go: racked
            { 10, 1, Src::Rest, 0, 0, 0, false },
            { 30, 0, Src::Stay, 0, 1, 1, false },                 // fired left-handed again
            { 3, 0, Src::Stay, 0, 1, 0, false } } },
        { "holsterleft", {                                        // the left hand's gun back over the left shoulder
            { 12, 0, Src::Zone, Body::ZoneShoulderLeft, 1, 0, false },
            { 3, 0, Src::Stay, 0, 0, 0, false },
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
        { "bothfire", {                                           // the pistol away; the dual-wield pair: left shoulder and left hip
            { 10, 1, Src::Zone, Body::ZoneShoulderRight, 1, 0, false },
            { 2, 1, Src::Stay, 0, 0, 0, false },
            { 10, 1, Src::Zone, Body::ZoneShoulderLeft, 0, 0, false }, // the CZ75 took the MP40's slot
            { 3, 1, Src::Stay, 0, 1, 0, false },
            { 10, 1, Src::Rest, 0, 1, 0, false },
            { 10, 0, Src::Zone, Body::ZoneHipLeft, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 10, 0, Src::Rest, 2, 1, 0, false },                 // the left gun held up
            { 120, 2, Src::Stay, 0, 1, 1, false },
            { 3, 2, Src::Stay, 0, 1, 0, false },
            { 12, 0, Src::Rest, 0, 1, 0, false } } },
        { "press", {                                              // the left hand's fingertip onto a machine's button
            { 30, 0, Src::Button, 6, 0, 0, false },
            { 20, 0, Src::Button, -1, 0, 0, false },
            { 20, 0, Src::Button, 8, 0, 0, false },
            { 15, 0, Src::Rest, 0, 0, 0, false } } },
        { "monkey", {                                             // a tactical from the left of the chest, thrown
            { 12, 0, Src::Zone, Body::ZoneChestLeft, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 10, 0, Src::Rest, 0, 1, 0, false },
            { 5, 0, Src::Lift, 60, 1, 0, false },
            { 2, 0, Src::Lift, 60, 0, 0, false },
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
        { "leftbolt", {                                           // the left shoulder's gun, two pulls, no bolt worked
            { 12, 0, Src::Zone, Body::ZoneShoulderLeft, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 12, 0, Src::Rest, 2, 1, 0, false },
            { 30, 0, Src::Stay, 0, 1, 1, false },
            { 20, 0, Src::Stay, 0, 1, 0, false },
            { 30, 0, Src::Stay, 0, 1, 1, false },
            { 20, 0, Src::Stay, 0, 1, 0, false } } },
        { "slidehold", {                                          // the slide / handle taken and held back (to look at the hand)
            { 10, 0, Src::GunPart, 1, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 8, 0, Src::Offset, 6, 1, 0, false },
            { 150, 0, Src::Stay, 0, 1, 0, false },
            { 3, 0, Src::Stay, 0, 0, 0, false },
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
        { "breakopen", {                                          // the latch let go (A): the barrels / cylinder drop open
            { 3, 1, Src::Stay, 0, 1, 0, false, true },
            { 50, 1, Src::Stay, 0, 1, 0, false } } },
        { "breakload", {                                          // a shell from the hip into each barrel
            { 12, 0, Src::Zone, Body::ZoneHipLeft, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 12, 0, Src::GunPart, 0, 1, 0, false },
            { 3, 0, Src::Stay, 0, 0, 0, false },
            { 12, 0, Src::Zone, Body::ZoneHipLeft, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 12, 0, Src::GunPart, 0, 1, 0, false },
            { 3, 0, Src::Stay, 0, 0, 0, false },
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
        { "breakflick", {                                         // the gun hand flicked up: they swing shut
            { 6, 1, Src::Lift, 12, 1, 0, false },
            { 30, 1, Src::Stay, 0, 1, 0, false } } },
        { "breakhand", {                                          // the off hand takes the barrels, swings them half shut
            { 10, 0, Src::GunPart, 2, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 10, 0, Src::Offset, -4, 1, 0, false },
            { 20, 0, Src::Stay, 0, 1, 0, false } } },
        { "takelong", {                                           // the pistol to the right hip, the long gun from over the right shoulder
            { 10, 1, Src::Zone, Body::ZoneHipRight, 1, 0, false },
            { 2, 1, Src::Stay, 0, 0, 0, false },
            { 10, 1, Src::Zone, Body::ZoneShoulderRight, 0, 0, false },
            { 3, 1, Src::Stay, 0, 1, 0, false },
            { 10, 1, Src::Rest, 0, 1, 0, false } } },
        { "swapright", {                                          // the gun hand's pistol over the right shoulder, the left shoulder's gun taken
            { 10, 1, Src::Zone, Body::ZoneShoulderRight, 1, 0, false },
            { 2, 1, Src::Stay, 0, 0, 0, false },
            { 10, 1, Src::Zone, Body::ZoneShoulderLeft, 0, 0, false },
            { 3, 1, Src::Stay, 0, 1, 0, false },
            { 10, 1, Src::Rest, 0, 1, 0, false } } },
        { "stripper", {                                           // a bolt-action's bolt open, a stripper clip in at the top, the bolt home
            { 10, 0, Src::GunPart, 1, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 6, 0, Src::Offset, 10, 1, 0, false },               // drawn back
            { 3, 0, Src::Stay, 0, 0, 0, false },                  // let go: it stays open
            { 12, 0, Src::Zone, Body::ZoneHipLeft, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },                  // a clip
            { 12, 0, Src::GunPart, 1, 1, 0, false },              // to the top of the action
            { 3, 0, Src::Stay, 0, 0, 0, false },                  // in
            { 8, 0, Src::GunPart, 1, 0, 0, false },
            { 4, 0, Src::Offset, 10, 0, 0, false },               // to the open bolt
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 6, 0, Src::GunPart, 1, 1, 0, false },               // pushed home
            { 3, 0, Src::Stay, 0, 0, 0, false },
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
        { "boltwork", {                                           // the bolt back and home (a spent case out, a round in)
            { 10, 0, Src::GunPart, 1, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 6, 0, Src::Offset, 10, 1, 0, false },
            { 6, 0, Src::GunPart, 1, 1, 0, false },
            { 3, 0, Src::Stay, 0, 0, 0, false },
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
        { "pull8", {                                              // eight pulls of the gun hand's trigger
            { 8, 1, Src::Stay, 0, 1, 1, false }, { 8, 1, Src::Stay, 0, 1, 0, false },
            { 8, 1, Src::Stay, 0, 1, 1, false }, { 8, 1, Src::Stay, 0, 1, 0, false },
            { 8, 1, Src::Stay, 0, 1, 1, false }, { 8, 1, Src::Stay, 0, 1, 0, false },
            { 8, 1, Src::Stay, 0, 1, 1, false }, { 8, 1, Src::Stay, 0, 1, 0, false },
            { 8, 1, Src::Stay, 0, 1, 1, false }, { 8, 1, Src::Stay, 0, 1, 0, false },
            { 8, 1, Src::Stay, 0, 1, 1, false }, { 8, 1, Src::Stay, 0, 1, 0, false },
            { 8, 1, Src::Stay, 0, 1, 1, false }, { 8, 1, Src::Stay, 0, 1, 0, false },
            { 8, 1, Src::Stay, 0, 1, 1, false }, { 8, 1, Src::Stay, 0, 1, 0, false } } },
        { "watch", {                                              // the left forearm raised to look at, a while
            { 15, 0, Src::Rest, 4, 0, 0, false },
            { 1100, 0, Src::Stay, 0, 0, 0, false },
            { 15, 0, Src::Rest, 0, 0, 0, false } } },
        { "knife", {                                              // the knife from the waist, two slashes, back
            { 12, 0, Src::Zone, Body::ZoneKnife, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 12, 0, Src::Rest, 2, 1, 0, false },
            { 150, 0, Src::Stay, 0, 1, 0, false },
            { 3, 0, Src::Lift, -1, 1, 0, false },
            { 30, 0, Src::Rest, 2, 1, 0, false },
            { 3, 0, Src::Lift, -1, 1, 0, false },
            { 30, 0, Src::Rest, 2, 1, 0, false },
            { 12, 0, Src::Zone, Body::ZoneKnife, 1, 0, false },
            { 3, 0, Src::Stay, 0, 0, 0, false },
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
        { "mine", {                                               // a mine from the belt, set down in front of the feet
            { 12, 0, Src::Zone, Body::ZoneBelt, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 20, 0, Src::Rest, 3, 1, 0, false },
            { 3, 0, Src::Stay, 0, 0, 0, false },
            { 20, 0, Src::Rest, 0, 0, 0, false } } },
        { "enbloc", {                                             // a clip from the hip into the open action
            { 12, 0, Src::Zone, Body::ZoneHipLeft, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 12, 0, Src::GunPart, 1, 1, 0, false },
            { 3, 0, Src::Stay, 0, 0, 0, false },
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
        { "forebolt", {                                           // (testing) the left hand grips the forend, the right lets go of
                                                                  // the grip (the gun stays in the left), works the bolt, takes
                                                                  // the grip back
            { 20, 0, Src::GunPart, 2, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 40, 0, Src::Stay, 0, 1, 0, false },
            { 3, 1, Src::Stay, 0, 0, 0, false },
            { 30, 0, Src::Stay, 0, 1, 0, false },
            { 12, 1, Src::GunPart, 1, 0, 0, false },
            { 3, 1, Src::Stay, 0, 1, 0, false },
            { 8, 1, Src::Offset, 10, 1, 0, false },
            { 8, 1, Src::GunPart, 1, 1, 0, false },
            { 3, 1, Src::Stay, 0, 0, 0, false },
            { 40, 0, Src::Stay, 0, 1, 0, false } } },
        { "support", {                                            // the off hand onto the gun's foregrip: resting (soft), shots, gripped (firm), shots
            { 20, 0, Src::GunPart, 2, 0, 0, false },
            { 150, 0, Src::Stay, 0, 0, 0, false },
            { 6, 2, Src::Stay, 0, 0, 1, false }, { 14, 2, Src::Stay, 0, 0, 0, false },
            { 6, 2, Src::Stay, 0, 0, 1, false }, { 14, 2, Src::Stay, 0, 0, 0, false },
            { 6, 2, Src::Stay, 0, 0, 1, false }, { 14, 2, Src::Stay, 0, 0, 0, false },
            { 3, 0, Src::Stay, 0, 1, 0, false },
            { 150, 0, Src::Stay, 0, 1, 0, false },
            { 6, 2, Src::Stay, 0, 1, 1, false }, { 14, 2, Src::Stay, 0, 1, 0, false },
            { 6, 2, Src::Stay, 0, 1, 1, false }, { 14, 2, Src::Stay, 0, 1, 0, false },
            { 6, 2, Src::Stay, 0, 1, 1, false }, { 14, 2, Src::Stay, 0, 1, 0, false },
            { 3, 0, Src::Stay, 0, 0, 0, false },
            { 20, 0, Src::Rest, 0, 0, 0, false } } },
        { "scope", {                                              // the gun hand's gun aimed down its scope
            { 20, 1, Src::Rest, 5, 1, 0, false },
            { 900, 1, Src::Stay, 0, 1, 0, false } } },
        { "rightfire", {
            { 20, 1, Src::Stay, 0, 1, 1, false },
            { 3, 1, Src::Stay, 0, 1, 0, false } } },
        { "melee", {
            { 3, 0, Src::Lift, -1, 0, 0, false },
            { 10, 0, Src::Rest, 0, 0, 0, false } } },
    };
    return s;
}

void Later(int frames, const char *cmd);
int s_script = -1, s_step, s_stepFrame;
float s_stepFrom[2][3];

void StartScript(const char *name)
{
    const auto &ss = Scripts();
    for (int i = 0; i < (int)ss.size(); ++i)
        if (!strcmp(name, ss[i].name))
        {
            if (!strcmp(name, "soda"))
                s_body.SpawnSoda(s_in, s_world, 'J');
            if (!strcmp(name, "drop"))
            {
                // (a test: look down at the floor in front, where the gun lands, and back up at the end)
                Cbuf_AddText(0, "+lookdown\n");
                Later(14, "-lookdown\n");
                Later(200, "+lookup\n");
                Later(214, "-lookup\n");
            }
            s_script = i;
            s_step = s_stepFrame = 0;
            Com_Printf(8, "[vr] gesture: %s\n", name);
            return;
        }
    Com_Printf(0, "vr_simGesture reload | grenade | drop | giveback | soda | melee\n");
}

void SimGesture_f()
{
    StartScript(Cmd_Argv(1));
}
cmd_function_s s_simGestureCmd;

// a rotation turning -z towards dir
void LookQuat(const float dir[3], float q[4])
{
    float d[3] = { dir[0], dir[1], dir[2] };
    const float l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    q[0] = q[1] = q[2] = 0.0f;
    q[3] = 1.0f;
    if (l < 1e-6f)
        return;
    for (float &v : d)
        v /= l;
    float r[4] = { d[1], -d[0], 0.0f, 1.0f - d[2] }; // (-z) x d, 1 + (-z).d
    const float rl = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2] + r[3] * r[3]);
    if (rl < 1e-6f)
    {
        q[1] = 1.0f; // straight back: half a turn
        q[3] = 0.0f;
        return;
    }
    for (int i = 0; i < 4; ++i)
        q[i] = r[i] / rl;
}

void QuatMulLocal(const float a[4], const float b[4], float o[4]);
const dvar_s *GripAnglesDvar();
#if defined(BO1Z_HAS_OPENXR)
bo1xr::Controllers s_xrc;

// a menu up (paused, the game's own menus): it's shown on the flat screen in front of the eyes (bo1_xr.cpp), the right
// controller points at it (the game's cursor where it points), its trigger clicks, B goes back
// a menu up (paused, the game's own menus): it's shown on the flat screen in front of the eyes (bo1_xr.cpp). Two ways
// to work it, swapped as they're used: a pointer (a controller points at it, the game's cursor where it points, its
// trigger clicks) taken up with either controller's grip (that one points); or the sticks (either: up / down / left /
// right step through it, A / X chooses) taken up by moving one. B / Y goes back in both.
void MenuPointer(int localClientNum, const bo1xr::Controllers &c)
{
    clientUIActive_t *clUI = CL_GetLocalClientUIGlobals(localClientNum);
    const int uiCatchers = Com_IsSPLevel() ? 0x50 : 0x10;
    const bool menu = clUI && (clUI->keyCatchers & uiCatchers) != 0;
    bo1xr::WantScreen(menu);
    static bool s_trig, s_b, s_a, s_grip[2], s_pointer = true;
    static int s_hand = 1, s_dir;
    static unsigned s_repeatAt;
    const unsigned now = (unsigned)Sys_Milliseconds();
    if (!menu)
    {
        s_trig = c.trigger[s_hand] > 0.5f;
        s_b = c.b[0] || c.b[1];
        s_a = c.a[0] || c.a[1];
        s_grip[0] = c.squeeze[0] > 0.6f;
        s_grip[1] = c.squeeze[1] > 0.6f;
        return;
    }
    // a grip pressed: that controller points
    for (int h = 0; h < 2; ++h)
    {
        const bool g = c.squeeze[h] > 0.6f;
        if (g && !s_grip[h] && c.active[h])
        {
            s_pointer = true;
            s_hand = h;
            s_trig = c.trigger[h] > 0.5f;
        }
        s_grip[h] = g;
    }
    // a stick moved: the sticks step through it (as the arrow keys), held: repeated
    int dir = 0;
    for (int h = 0; h < 2 && !dir; ++h)
    {
        const float x = c.stick[h][0], y = c.stick[h][1];
        if (fabsf(y) > 0.6f && fabsf(y) >= fabsf(x))
            dir = y > 0 ? K_UPARROW : K_DOWNARROW;
        else if (fabsf(x) > 0.6f)
            dir = x > 0 ? K_RIGHTARROW : K_LEFTARROW;
    }
    if (dir)
        s_pointer = false;
    if (dir != s_dir || (dir && now >= s_repeatAt))
    {
        if (s_dir && s_dir != dir)
            CL_KeyEvent(localClientNum, s_dir, 0, now);
        if (dir)
        {
            CL_KeyEvent(localClientNum, dir, 1, now);
            CL_KeyEvent(localClientNum, dir, 0, now);
            s_repeatAt = now + (dir == s_dir ? 120 : 400);
        }
        s_dir = dir;
    }
    // A / X: chooses what the sticks are on
    const bool a = c.a[0] || c.a[1];
    if (a != s_a && !s_pointer)
        CL_KeyEvent(localClientNum, K_ENTER, a ? 1 : 0, now);
    s_a = a;
    float sp[3], sr[4], size[2];
    if (s_pointer && c.active[s_hand] && bo1xr::ScreenPose(sp, sr, size))
    {
        const bo1xr::View &g = c.grip[s_hand];
        float fwd[3], n[3];
        // (a hand points along its controller's forward, tilted down a little from the grip as a pointer is held)
        const float kF[3] = { 0.0f, -0.5f, -0.87f }, kN[3] = { 0.0f, 0.0f, 1.0f };
        RotateByQuat(g.rot, kF, fwd);
        RotateByQuat(sr, kN, n);
        const float denom = fwd[0] * n[0] + fwd[1] * n[1] + fwd[2] * n[2];
        if (fabsf(denom) > 1e-3f)
        {
            const float d[3] = { sp[0] - g.pos[0], sp[1] - g.pos[1], sp[2] - g.pos[2] };
            const float t = (d[0] * n[0] + d[1] * n[1] + d[2] * n[2]) / denom;
            if (t > 0.0f)
            {
                const float hit[3] = { g.pos[0] + fwd[0] * t - sp[0], g.pos[1] + fwd[1] * t - sp[1],
                                       g.pos[2] + fwd[2] * t - sp[2] };
                float local[3];
                InvRot(sr, hit, local);
                const float u = local[0] / size[0] + 0.5f, v = 0.5f - local[1] / size[1];
                const double k = ScrPlace_HiResGetScale();
                UI_MouseEvent(localClientNum, (int)(u * 640.0f * k * scrPlaceFull.scaleVirtualToFull[0]),
                              (int)(v * 480.0f * k * scrPlaceFull.scaleVirtualToFull[1]));
            }
        }
    }
    // the pointing controller's trigger clicks
    const bool trig = s_pointer && c.trigger[s_hand] > 0.5f;
    if (trig != s_trig)
        CL_KeyEvent(localClientNum, K_MOUSE1, trig ? 1 : 0, now);
    s_trig = trig;
    const bool b = c.b[0] || c.b[1];
    if (b != s_b)
        CL_KeyEvent(localClientNum, K_ESCAPE, b ? 1 : 0, now);
    s_b = b;
}

// the headset's head and controllers into the body's input; the sticks' clicks and the menu into the game's commands
void Simulate();

// testing: the headset's poses recorded as they're played (main/vr_poses.txt: a line a frame, the head and each
// controller's hand pose, trigger and grip), and played back in vr_xrSim ("vr_replay <frame>" holds that frame), so
// what was seen in the headset can be looked at again from here
struct PoseFrame
{
    float head[7];
    float grip[2][7];
    float trig[2], sq[2];
    int tracked[2];
};
std::vector<PoseFrame> s_replay;
int s_replayAt = -1;
cmd_function_s s_replayCmd;
cmd_function_s s_recenterCmd;

void Replay_f()
{
    if (Cmd_Argc() < 2)
        return;
    s_replayAt = atoi(Cmd_Argv(1));
    if (s_replayAt >= 0 && s_replay.empty())
    {
        const char *gd = getenv("BO1_GAME_DIR");
        const std::string path = std::string(gd && *gd ? gd : ".") + "/main/vr_poses.txt";
        if (FILE *f = fopen(path.c_str(), "r"))
        {
            PoseFrame p;
            while (fscanf(f, "%f %f %f %f %f %f %f", &p.head[0], &p.head[1], &p.head[2], &p.head[3], &p.head[4],
                          &p.head[5], &p.head[6]) == 7)
            {
                bool ok = true;
                for (int h = 0; h < 2 && ok; ++h)
                    ok = fscanf(f, " %d %f %f %f %f %f %f %f %f %f", &p.tracked[h], &p.grip[h][0], &p.grip[h][1],
                                &p.grip[h][2], &p.grip[h][3], &p.grip[h][4], &p.grip[h][5], &p.grip[h][6], &p.trig[h],
                                &p.sq[h]) == 10;
                if (!ok)
                    break;
                s_replay.push_back(p);
            }
            fclose(f);
        }
        Com_Printf(8, "[vr] replay: %d frames from %s\n", (int)s_replay.size(), path.c_str());
    }
    if (s_replayAt >= (int)s_replay.size())
        s_replayAt = s_replay.empty() ? -1 : (int)s_replay.size() - 1;
}

void RecordPoses()
{
    static FILE *s_f;
    static size_t s_bytes;
    static bool s_failed;
    if (s_failed || s_bytes > (40u << 20))
        return;
    if (!s_f)
    {
        const char *gd = getenv("BO1_GAME_DIR");
        const std::string path = std::string(gd && *gd ? gd : ".") + "/main/vr_poses.txt";
        s_f = fopen(path.c_str(), "w");
        if (!s_f)
        {
            s_failed = true;
            return;
        }
    }
    const Pose &hd = s_in.head;
    int n = fprintf(s_f, "%.4f %.4f %.4f %.4f %.4f %.4f %.4f", hd.pos[0], hd.pos[1], hd.pos[2], hd.rot[0], hd.rot[1],
                    hd.rot[2], hd.rot[3]);
    for (int h = 0; h < 2; ++h)
    {
        const HandInput &hi = s_in.hand[h];
        n += fprintf(s_f, " %d %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.2f %.2f", hi.tracked ? 1 : 0, hi.grip.pos[0],
                     hi.grip.pos[1], hi.grip.pos[2], hi.grip.rot[0], hi.grip.rot[1], hi.grip.rot[2], hi.grip.rot[3],
                     hi.trigger, hi.squeeze);
    }
    n += fprintf(s_f, "\n");
    s_bytes += n > 0 ? (size_t)n : 0;
    static int s_flush;
    if (++s_flush % 72 == 0)
        fflush(s_f);
}

void XrInput(int localClientNum)
{
    if (XrSimDvar()->current.enabled)
    {
        Simulate();
        if (s_replayAt >= 0 && s_replayAt < (int)s_replay.size())
        {
            const PoseFrame &p = s_replay[s_replayAt];
            for (int h = 0; h < 2; ++h)
            {
                HandInput &hi = s_in.hand[h];
                hi.tracked = p.tracked[h] != 0;
                memcpy(hi.grip.pos, p.grip[h], sizeof(float) * 3);
                memcpy(hi.grip.rot, p.grip[h] + 3, sizeof(float) * 4);
                hi.trigger = p.trig[h];
                hi.squeeze = p.sq[h];
                memset(hi.vel, 0, sizeof(hi.vel));
            }
        }
        Pose head;
        if (XrHead(head))
            s_in.head = head;
        return;
    }
    XrUpdate(false);
    Pose head;
    if (XrHead(head))
        s_in.head = head;
    bo1xr::Controllers c;
    const bool ok = bo1xr::ReadControllers(c);
    if (!ok)
        memset(&c, 0, sizeof(c));
    for (int h = 0; h < 2; ++h)
    {
        HandInput &hi = s_in.hand[h];
        hi.tracked = c.active[h];
        if (c.active[h])
        {
            memcpy(hi.grip.pos, c.grip[h].pos, sizeof(hi.grip.pos));
            // the runtime's grip pose to the hands' (-z out of the front of the fist, as a gun's barrel; y up through
            // the back of the hand): turned by vr_gripAngles (pitch, yaw, roll, degrees)
            const float *ga = GripAnglesDvar()->current.vector;
            const float k = 3.14159265f / 360.0f;
            const float qx[4] = { sinf(ga[0] * k), 0.0f, 0.0f, cosf(ga[0] * k) };
            const float qy[4] = { 0.0f, sinf(ga[1] * k), 0.0f, cosf(ga[1] * k) };
            const float qz[4] = { 0.0f, 0.0f, sinf(ga[2] * k), cosf(ga[2] * k) };
            float t1[4], t2[4];
            QuatMulLocal(c.grip[h].rot, qx, t1);
            QuatMulLocal(t1, qy, t2);
            QuatMulLocal(t2, qz, hi.grip.rot);
            // a hand holding a gun: its muzzle a little lower than the fist points (vr_gunPitch, degrees; the kick's
            // sense: negative is down), the gun, its aim and its parts together
            static const dvar_s *s_gunPitch;
            if (!s_gunPitch)
                s_gunPitch = _Dvar_RegisterFloat("vr_gunPitch", -5.0f, -30.0f, 30.0f, 1u,
                                                 "VR: a held gun's aim against the hand's, degrees (negative lowers it)");
            if (s_have && s_out.hands[h].item >= 0 && s_out.hands[h].kind == ItemKind::Gun && s_gunPitch->current.value != 0.0f)
            {
                const float a = s_gunPitch->current.value * k;
                const float qp[4] = { sinf(a), 0.0f, 0.0f, cosf(a) };
                float t3[4];
                QuatMulLocal(hi.grip.rot, qp, t3);
                memcpy(hi.grip.rot, t3, sizeof(t3));
            }
            memcpy(hi.vel, c.vel[h], sizeof(hi.vel));
        }
        hi.trigger = c.trigger[h];
        hi.squeeze = c.squeeze[h];
        hi.buttonA = c.a[h];
        hi.buttonB = c.b[h];
    }
    // the right stick up: jump; down: crouch (and stand); its click: use; the left stick's click: sprint; menu: pause
    auto edge = [&](bool now, bool &was, const char *down, const char *up) {
        if (now && !was && down)
            Cbuf_AddText(localClientNum, down);
        if (!now && was && up)
            Cbuf_AddText(localClientNum, up);
        was = now;
    };
    if (ClassicControlsOn())
    {
        // A on the gun hand: the game's reload; the bumpers: its throws
        static bool s_ca, s_bump[2];
        const bool gunR = s_out.hands[1].item >= 0 && s_out.hands[1].kind == ItemKind::Gun;
        if (gunR && c.a[1] && !s_ca)
            s_classicReload = true;
        if (gunR)
            s_in.hand[1].buttonA = false;
        s_ca = c.a[1];
        edge(c.bumper[1], s_bump[1], "+frag\n", "-frag\n");
        edge(c.bumper[0], s_bump[0], "+smoke\n", "-smoke\n");
    }
    static bool s_jump, s_crouch, s_use, s_sprint, s_menu;
    edge(c.stick[1][1] > 0.7f, s_jump, "+gostand\n", "-gostand\n");
    edge(c.stick[1][1] < -0.7f, s_crouch, "togglecrouch\n", nullptr);
    edge(c.stickClick[1], s_use, "+activate\n", "-activate\n");
    edge(c.stickClick[0], s_sprint, "+breath_sprint\n", "-breath_sprint\n");
    // the menu button: as the keyboard's Escape (the game's own pause, and back out of its menus)
    if (c.menu != s_menu)
    {
        CL_KeyEvent(localClientNum, K_ESCAPE, c.menu ? 1 : 0, (unsigned)Sys_Milliseconds());
        s_menu = c.menu;
    }
    MenuPointer(localClientNum, c);
    s_xrc = c;
    static int s_n;
    if (s_n % 300 == 0 && c.active[1])
    {
        // (the right controller's axes as the runtime gives them, relative to the head: for vr_gripAngles)
        float ax[3][3];
        static const float kAx[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, -1 } };
        for (int a = 0; a < 3; ++a)
        {
            float v[3];
            RotateByQuat(c.grip[1].rot, kAx[a], v);
            InvRot(s_in.head.rot, v, ax[a]);
        }
        Com_Printf(8, "[vr] right grip in the head's frame: x %.2f %.2f %.2f, y %.2f %.2f %.2f, -z %.2f %.2f %.2f\n",
                   ax[0][0], ax[0][1], ax[0][2], ax[1][0], ax[1][1], ax[1][2], ax[2][0], ax[2][1], ax[2][2]);
    }
    if (++s_n % 300 == 1)
        Com_Printf(8, "[vr] controllers: %s; left %s (%.2f %.2f %.2f) trigger %.2f grip %.2f, right %s (%.2f %.2f %.2f) "
                      "trigger %.2f grip %.2f; head %.2f %.2f %.2f\n",
                   ok ? "read" : "not read", c.active[0] ? "tracked" : "lost", c.grip[0].pos[0], c.grip[0].pos[1],
                   c.grip[0].pos[2], c.trigger[0], c.squeeze[0], c.active[1] ? "tracked" : "lost", c.grip[1].pos[0],
                   c.grip[1].pos[1], c.grip[1].pos[2], c.trigger[1], c.squeeze[1], s_in.head.pos[0], s_in.head.pos[1],
                   s_in.head.pos[2]);
}
#endif

void QuatMulLocal(const float a[4], const float b[4], float o[4])
{
    o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}

const dvar_s *GripAnglesDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterVec3("vr_gripAngles", -55.0f, 0.0f, 0.0f, -180.0f, 180.0f, 0,
                               "VR: the controllers' grip pose turned into the hands' (pitch, yaw, roll, degrees)");
    return d;
}

const dvar_s *TurnDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_turn", 0.0f, 0.0f, 360.0f, 1u,
                                "VR: turning with the right stick: 0 snaps 45 degrees at a time; else smooth, this many "
                                "degrees a second");
    return d;
}

void Simulate()
{
    BodyInput &in = s_in;
    in.head = { { 0.0f, 1.7f, 0.0f }, { 0.0f, 0.0f, 0.0f, 1.0f } };
    const float rest[2][3] = { { -0.12f, 1.38f, -0.32f }, { 0.17f, 1.42f, -0.38f } };
    for (int h = 0; h < 2; ++h)
    {
        in.hand[h].tracked = true;
        memset(in.hand[h].vel, 0, sizeof(in.hand[h].vel));
        in.hand[h].buttonB = false;
    }
    if (s_script < 0)
    {
        const float yaw = PreviewGunYawDvar()->current.value * 3.14159265f / 180.0f;
        for (int h = 0; h < 2; ++h)
        {
            memcpy(in.hand[h].grip.pos, rest[h], sizeof(rest[h]));
            in.hand[h].grip.rot[0] = in.hand[h].grip.rot[2] = 0.0f;
            in.hand[h].grip.rot[1] = sinf(yaw * 0.5f);
            in.hand[h].grip.rot[3] = cosf(yaw * 0.5f);
            in.hand[h].trigger = 0.0f;
            // a hand keeps its grip on what it holds (letting go would drop it)
            in.hand[h].squeeze = s_body.HeldItem(h) >= 0 ? 1.0f : 0.0f;
        }
        if (HandsDvar()->current.integer == 5)
        {
            // (testing the hands: both held up in front of the eyes, turning slowly; 3 s each: open, fists, the right
            // hand's gun with the left open, the left hand on its foregrip)
            static int s_f;
            ++s_f;
            const int phase = (s_f / 180) % 4;
            const float t = s_f / 60.0f;
            for (int h = 0; h < 2; ++h)
            {
                const float side = h == 0 ? -1.0f : 1.0f;
                const float p[3] = { side * 0.13f, 1.55f, -0.36f };
                memcpy(in.hand[h].grip.pos, p, sizeof(p));
                // turning: a yaw towards the middle and a roll that sweeps back and forth
                const float yawH = -side * 0.25f, roll = 0.6f * sinf(t * 0.9f + h);
                const float qy[4] = { 0.0f, sinf(yawH * 0.5f), 0.0f, cosf(yawH * 0.5f) };
                const float qr[4] = { 0.0f, 0.0f, sinf(roll * 0.5f), cosf(roll * 0.5f) };
                // q = qy * qr
                float *q = in.hand[h].grip.rot;
                q[3] = qy[3] * qr[3] - qy[0] * qr[0] - qy[1] * qr[1] - qy[2] * qr[2];
                q[0] = qy[3] * qr[0] + qy[0] * qr[3] + qy[1] * qr[2] - qy[2] * qr[1];
                q[1] = qy[3] * qr[1] - qy[0] * qr[2] + qy[1] * qr[3] + qy[2] * qr[0];
                q[2] = qy[3] * qr[2] + qy[0] * qr[1] - qy[1] * qr[0] + qy[2] * qr[3];
                const bool holds = s_body.HeldItem(h) >= 0;
                in.hand[h].squeeze = holds ? 1.0f : phase == 1 ? 1.0f : 0.0f;
            }
            if (phase == 3)
            {
                // the left hand on the right hand's gun's foregrip
                const GunProfile &gp = ProfileFor(in, in.activeSlot >= 0 && in.activeSlot < 3 ? in.activeSlot : 0);
                GunPoint(in.hand[1].grip, false, gp.foregrip, in.hand[0].grip.pos);
                memcpy(in.hand[0].grip.rot, in.hand[1].grip.rot, sizeof(float) * 4);
                in.hand[0].squeeze = 1.0f;
            }
        }
        return;
    }
    const Script &sc = Scripts()[s_script];
    if (s_step >= (int)sc.steps.size())
    {
        s_script = -1;
        return;
    }
    const Step &st = sc.steps[s_step];
    const bool both = st.hand == 2; // both hands: the left moves, both triggers
    const int h = both ? 0 : st.hand, o = 1 - h;
    HandInput &hi = in.hand[h];
    if (s_stepFrame == 0)
        memcpy(s_stepFrom[h], hi.grip.pos, sizeof(s_stepFrom[h]));
    const float t = std::fmin(1.0f, (s_stepFrame + 1) / (float)st.frames);
    float target[3];
    memcpy(target, hi.grip.pos, sizeof(target));
    const GunProfile &gp = ProfileFor(in, in.activeSlot >= 0 && in.activeSlot < 3 ? in.activeSlot : 0);
    switch (st.src)
    {
    case Src::Stay: break;
    case Src::Rest:
        memcpy(target, rest[h], sizeof(target));
        if (st.arg == 1)
        {
            const float q[4] = { sinf(0.7f), 0.0f, 0.0f, cosf(0.7f) };
            memcpy(hi.grip.rot, q, sizeof(q));
            float top[3];
            const float kTop[3] = { 0.0f, 0.10f, 0.0f };
            RotateByQuat(q, kTop, top);
            target[0] = -top[0];
            target[1] = 1.7f - 0.09f - top[1];
            target[2] = -0.07f - top[2];
        }
        else
        {
            hi.grip.rot[0] = hi.grip.rot[1] = hi.grip.rot[2] = 0.0f;
            hi.grip.rot[3] = 1.0f;
            if (st.arg == 2)
            {
                // held up in front of the eyes, a little to the side
                target[0] = h == 0 ? -0.07f : 0.07f;
                target[1] = 1.62f;
                target[2] = -0.32f;
            }
            else if (st.arg == 4)
            {
                // the left forearm raised and turned to the eyes, as to look at a watch
                const float q[4] = { sinf(0.44f), 0.0f, 0.0f, cosf(0.44f) };
                memcpy(hi.grip.rot, q, sizeof(q));
                target[0] = -0.05f;
                target[1] = 1.66f; // (high: the preview's view doesn't look down at it)
                target[2] = -0.34f;
            }
            else if (st.arg == 5)
            {
                // aimed down a scope: its eyepiece 8 cm in front of the right eye
                target[0] = 0.032f;
                target[1] = 1.7f;
                target[2] = -0.08f;
                const int sw = s_slotWeapon[std::clamp(s_out.hands[h].data, 0, 2)];
                const WeaponDef *sd = sw > 0 ? BG_GetWeaponDef((unsigned)sw) : nullptr;
                const XModel *sx = sd && sd->gunXModel ? (const XModel *)sd->gunXModel[0] : nullptr;
                if (sx && MeasureScope(sx).ok)
                {
                    const ScopeGeom &sg = MeasureScope(sx);
                    float m[3] = { sg.lens[0], sg.lens[1], sg.lens[2] };
                    const float *go = GunOffsetDvar()->current.vector;
                    for (int k = 0; k < 3; ++k)
                        m[k] += go[k];
                    if (const GameHold *gh = GameHoldFor(sw))
                        for (int k = 0; k < 3; ++k)
                            m[k] -= gh->palm[k];
                    // (the model's forward, left, up: the hand's -z, -x, +y)
                    target[0] -= -m[1] * 0.0254f;
                    target[1] -= m[2] * 0.0254f;
                    target[2] -= -m[0] * 0.0254f;
                }
            }
            else if (st.arg == 3)
            {
                // down at the feet (crouched, reaching to the floor in front)
                target[0] = h == 0 ? -0.10f : 0.10f;
                target[1] = 0.35f;
                target[2] = -0.45f;
            }
        }
        break;
    case Src::Zone: s_body.ZonePoint(in.head, (Body::Zone)st.arg, target); break;
    case Src::GunPart:
    {
        // (the gun as drawn: one held by its forend has its grip away from that hand)
        const bool fore = s_out.hands[o].foreHeld;
        GunPoint(fore ? s_out.hands[o].pose : in.hand[o].grip, fore ? false : o == 0,
                 st.arg == 0 ? gp.magwell : st.arg == 1 ? gp.slide : gp.foregrip, target);
        break;
    }
    case Src::Offset:
    {
        float back[3];
        const float kBack[3] = { 0.0f, 0.0f, st.arg * 0.01f };
        RotateByQuat(in.hand[o].grip.rot, kBack, back);
        for (int i = 0; i < 3; ++i)
            target[i] = s_stepFrom[h][i] + back[i];
        break;
    }
    case Src::PointAt:
    {
        const int newest = s_lastSpawn; // the thing let go of last
        Pose p;
        if (newest >= 0 && s_world.GetPose(newest, p))
        {
            const float d[3] = { p.pos[0] - hi.grip.pos[0], p.pos[1] - hi.grip.pos[1], p.pos[2] - hi.grip.pos[2] };
            LookQuat(d, hi.grip.rot);
            // (the palm to it, not the knuckles: turned a quarter about the fist's top, the left hand's +x and the
            // right's -x onto where it pointed)
            const float hs = (h == 0 ? 1.0f : -1.0f) * 0.70710678f;
            const float qy[4] = { 0.0f, hs, 0.0f, 0.70710678f };
            const float *a = hi.grip.rot;
            const float r[4] = { a[3] * qy[0] + a[0] * qy[3] + a[1] * qy[2] - a[2] * qy[1],
                                 a[3] * qy[1] - a[0] * qy[2] + a[1] * qy[3] + a[2] * qy[0],
                                 a[3] * qy[2] + a[0] * qy[1] - a[1] * qy[0] + a[2] * qy[3],
                                 a[3] * qy[3] - a[0] * qy[0] - a[1] * qy[1] - a[2] * qy[2] };
            memcpy(hi.grip.rot, r, sizeof(r));
        }
        break;
    }
    case Src::Button:
    {
        // the nearest machine button, the fingertip (9 cm ahead of the grip) on it, short of it by arg centimetres
        float best = 1e30f;
        for (const Machine &mc : s_machines)
        {
            float t[3];
            ToTracking(mc.button, t);
            const float d = (t[0] - hi.grip.pos[0]) * (t[0] - hi.grip.pos[0]) + (t[2] - hi.grip.pos[2]) * (t[2] - hi.grip.pos[2]);
            if (d < best)
            {
                best = d;
                target[0] = t[0];
                target[1] = t[1];
                target[2] = t[2] + 0.09f + st.arg * 0.01f;
            }
        }
        hi.grip.rot[0] = hi.grip.rot[1] = hi.grip.rot[2] = 0.0f;
        hi.grip.rot[3] = 1.0f;
        break;
    }
    case Src::Lift:
        if (st.arg < 0)
            hi.vel[0] = h == 1 ? 3.5f : -3.5f;
        else
        {
            // a throw: 5 m/s up and out at arg 30, faster for more (a real overarm throw is 8-12 m/s)
            const float k = st.arg / 30.0f;
            hi.vel[1] = 3.0f * k;
            hi.vel[2] = -4.0f * k;
            target[1] = s_stepFrom[h][1] + st.arg * 0.01f;
            target[2] = s_stepFrom[h][2] - st.arg * 0.01f;
        }
        break;
    }
    if (st.src != Src::Stay && st.src != Src::PointAt)
        for (int i = 0; i < 3; ++i)
            hi.grip.pos[i] = s_stepFrom[h][i] + (target[i] - s_stepFrom[h][i]) * t;
    hi.squeeze = st.squeeze;
    hi.trigger = st.trigger;
    hi.buttonB = st.b;
    hi.buttonA = st.a;
    // the other hand keeps its grip on what it holds
    in.hand[o].squeeze = s_body.HeldItem(o) >= 0 ? 1.0f : 0.0f;
    in.hand[o].trigger = both ? st.trigger : 0.0f;
    if (++s_stepFrame >= st.frames)
    {
        ++s_step;
        s_stepFrame = 0;
    }
}

// --------------------------------------------------------------------------------------------------------------------
// the events, as the game's commands

// a gun in a hand that isn't the game's weapon in use, being fired (through the server)
struct OffFire
{
    int weapon = 0, slot = 0;
    bool dwLeft = false, automatic = false, held = false;
    int intervalMs = 100, nextMs = 0;
} s_offFire[2];

// a shot of a gun that isn't the game's: the server fires it where it points; its sound, flash and case here
void OffShot(int localClientNum, int hand)
{
    OffFire &f = s_offFire[hand];
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    const playerState_s *ps = &cg->predictedPlayerState;
    if (BG_GetAmmoInClip(ps, f.weapon) <= 0)
    {
        f.held = false;
        return;
    }
    const Pose &g = s_out.hands[hand].pose;
    float axis[3][3], a[3];
    RotToWorldAxes(g.rot, axis);
    AxisToAngles(axis, a);
    char cmd[80];
    snprintf(cmd, sizeof(cmd), "bo1_vrfire %d %.2f %.2f", f.weapon, a[0], a[1]);
    CL_AddReliableCommand(localClientNum, cmd);
    const WeaponDef *d = BG_GetWeaponDef(f.weapon);
    if (!d)
        return;
    const GunProfile &gp = ProfileFor(s_in, f.slot);
    float muzzle[3], wp[3], local[3] = { 0.0f, gp.port[1], gp.foregrip[2] - 0.15f };
    GunPoint(g, hand == 0, local, muzzle);
    ToWorld(muzzle, wp);
    if (d->fireSound)
        CG_PlaySound(localClientNum, wp, 0, false, 1.0f, (const char *)d->fireSound);
    if (d->viewFlashEffect)
        FX_PlayOrientedEffect(localClientNum, d->viewFlashEffect, cg->time, wp, axis);
    float port[3], ej[3][3];
    GunPoint(g, hand == 0, gp.port, port);
    ToWorld(port, wp);
    for (int i = 0; i < 3; ++i)
    {
        ej[0][i] = axis[1][i] * (hand == 0 ? 1.0f : -1.0f);
        ej[1][i] = axis[0][i];
        ej[2][i] = axis[2][i];
    }
    if (d->viewShellEjectEffect)
        FX_PlayOrientedEffect(localClientNum, d->viewShellEjectEffect, cg->time, wp, ej);
}

void OffFireFrame(int localClientNum)
{
    if (s_minePlantAt > 0)
    {
        // a mine going down: the trigger once the mine weapon is up, then back to the gun (4 s at the most)
        const playerState_s *ps = &CG_GetLocalClientGlobals(localClientNum)->predictedPlayerState;
        const int t = s_minePlantAt++;
        if (s_mineWeapon > 0 && (int)ps->weapon == s_mineWeapon && ps->weaponstate == WEAPON_READY && t < 1000)
        {
            Cbuf_AddText(localClientNum, "+attack\n");
            Later(6, "-attack\n");
            s_minePlantAt = 1000;
        }
        else if (t >= 1000 && t < 1240 && ps->weaponstate == WEAPON_READY && (int)ps->weapon != s_mineWeapon)
            s_minePlantAt = 0; // the game went back to the gun itself
        else if ((t >= 1060 && ps->weaponstate == WEAPON_READY) || (t > 240 && t < 1000) || t >= 1240)
        {
            if (s_minePrev > 0 && (int)ps->weapon != s_minePrev)
                CG_SelectWeaponIndex(localClientNum, (unsigned)s_minePrev);
            s_minePlantAt = 0;
        }
    }
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    for (int h = 0; h < 2; ++h)
    {
        OffFire &f = s_offFire[h];
        if (!f.held || f.weapon <= 0)
            continue;
        if (s_out.hands[h].item < 0 || s_out.hands[h].kind != ItemKind::Gun)
        {
            f.held = false;
            continue;
        }
        if (f.nextMs == 0 || (f.automatic && cg->time >= f.nextMs))
        {
            OffShot(localClientNum, h);
            // full-auto again at its rate while held; anything else one shot a pull
            f.nextMs = f.automatic ? cg->time + f.intervalMs : 0x7FFFFFFF;
        }
    }
}

struct Delayed
{
    int frames;
    std::string cmd;
};
std::vector<Delayed> s_delayed;

void Later(int frames, const char *cmd)
{
    s_delayed.push_back({ frames, cmd });
}

int s_burpAt; // (the burp after a perk drunk, when)
bool s_cookHeld; // (a cooked grenade: the game's +frag held since its lever went)
int s_cookStart;  // (when its lever went: the game's time)
// Speed Cola's reload (B held): the game's own reload let run (ManualReloads off for it), from its start until the weapon is
// out of its reload states; the left hand eased onto the game's animated one meanwhile (s_autoBlend, 0..1)
bool s_autoReload, s_autoReloadSeen;
int s_autoReloadAt;
float s_autoBlend;
void AutoReloadFrame(cg_s *cg)
{
    if (s_autoReload)
    {
        const int st = cg->predictedPlayerState.weaponstate;
        const bool reloading = st >= WEAPON_RELOADING_RIGHT && st <= WEAPON_RELOAD_QUICK_EMPTY;
        if (reloading)
            s_autoReloadSeen = true;
        const int age = cg->time - s_autoReloadAt;
        if ((s_autoReloadSeen && !reloading) || age > 8000 || (!s_autoReloadSeen && age > 1200) || age < 0)
        {
            s_autoReload = false;
            Com_Printf(8, "[vr] auto reload done (%s, %d ms)\n", s_autoReloadSeen ? "the game's reload ran" : "none ran", age);
        }
    }
    const float dt = std::max(0.004f, std::min(0.05f, s_in.dt));
    s_autoBlend += ((s_autoReload ? 1.0f : 0.0f) - s_autoBlend) * std::min(1.0f, dt * 8.0f);
}
// ---- handling: a held gun's motion, once a frame (its parts' sounds as it's moved and settles; its dangling parts) ----
struct GunMotion
{
    bool have = false;
    int weapon = 0, slot = -1;
    float pos[3] = {}, vel[3] = {}, acc[3] = {}; // world, metres (the player's own movement in it too: walking swings)
    float q[4] = { 0, 0, 0, 1 };
    float speed = 0.0f, accMag = 0.0f, angSpeed = 0.0f, peakSpeed = 0.0f;
    float gLocal[3] = { 0.0f, 0.0f, -1.0f }; // the gravity a hanging part feels (less the gun's acceleration), gun axes
    int nextRattle = 0, nextSettle = 0;
};
GunMotion s_gunMotion[2];

bool HandlingSoundsOn()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_handlingSounds", 0.0f, 0.0f, 3.0f, 0,
                                "VR: the volume of a held gun's parts rattling and settling as it is moved (0 off)");
    return d->current.value > 0.0f;
}
float HandlingVolume()
{
    HandlingSoundsOn();
    static const dvar_s *d;
    if (!d)
        d = Dvar_FindVar("vr_handlingSounds");
    return d ? d->current.value : 1.0f;
}

// a gun's handling sound (its own parts' foley where its animations have it, else its working parts, quietly)
unsigned HandlingAlias(int weapon, int slot, bool settle)
{
    auto f = s_gunSounds.find(weapon);
    if (f != s_gunSounds.end())
    {
        const GunSounds &g = f->second;
        const ReloadType rt = slot >= 0 && slot < 3 ? s_in.reload[slot] : ReloadType::Magazine;
        const bool mag = rt == ReloadType::Magazine || rt == ReloadType::MagazineBolt;
        const unsigned order[2][5] = {
            // shaken: the loose parts first (a magazine in its well, a bolt, a cylinder)
            { g.rattle, mag ? g.magIn : g.close, g.home, g.close, g.lift },
            // settling: the gun's own pick-up foley, else a part coming to rest
            { g.lift, g.rattle, mag ? g.magIn : g.close, g.home, g.close },
        };
        for (unsigned id : order[settle ? 1 : 0])
            if (id)
                return id;
    }
    // a gun the game hasn't shown yet: its raise sound (cloth and metal)
    const WeaponDef *wd = weapon > 0 ? BG_GetWeaponDef(weapon) : nullptr;
    const char *an = wd ? (const char *)wd->raiseSound : nullptr;
    return an && *an ? (unsigned)SND_FindAliasId((char *)an) : 0u;
}

// a gun's dangling parts' bones (slings, rings, chains, ...), by model, found once
const std::vector<int> &DangleBones(const DObj *obj)
{
    static std::map<const void *, std::vector<int>> s_found;
    static const std::vector<int> s_none;
    if (!obj || !obj->models)
        return s_none;
    const void *key = obj->numModels > 1 ? (const void *)obj->models[1] : (const void *)obj->models[0];
    auto f = s_found.find(key);
    if (f != s_found.end())
        return f->second;
    std::vector<int> &out = s_found[key];
    std::string names;
    int base = 0;
    for (int m = 0; m < obj->numModels; ++m)
    {
        const XModel *xm = (const XModel *)obj->models[m];
        if (!xm)
            continue;
        for (int b = 0; b < xm->numBones; ++b)
        {
            const char *n = BoneName(xm, b);
            if (!n || !*n)
                continue;
            char l[64];
            int i = 0;
            for (; n[i] && i < 63; ++i)
                l[i] = (char)tolower((unsigned char)n[i]);
            l[i] = 0;
            auto has = [&](const char *k) { return strstr(l, k) != nullptr; };
            // (a ring: not a spring, a firing pin or a crossbow's string)
            // (a ring: not a spring, a firing pin, a crossbow's string or the arms' ring fingers, j_ring_le_0 ...)
            const bool ring = (has("_ring") || has("ring_")) && !has("spring") && !has("firing") && !has("string") &&
                              !has("j_ring") && !has("ringpalm") && !has("_le_") && !has("_ri_") &&
                              strcmp(l + std::max(0, (int)strlen(l) - 3), "_le") && strcmp(l + std::max(0, (int)strlen(l) - 3), "_ri");
            if (has("flamer"))
                continue; // (an attachment point, nothing hangs there)
            if (has("sling") || has("strap") || has("swivel") || has("lanyard") || has("tassel") || has("dangle") ||
                has("chain") || has("charm") || has("_tag_dog") || has("dogtag") || has("_pin_ring") || ring)
            {
                out.push_back(base + b);
                names += " ";
                names += n;
            }
        }
        base += xm->numBones;
    }
    Com_Printf(8, "[vr] dangling parts of %s:%s\n",
               key ? (const char *)((const XModel *)key)->name : "?", names.empty() ? " none" : names.c_str());
    return out;
}

// a dangling part's swing: a damped pendulum on two axes, hanging along the gravity the gun feels (by hand and bone)
struct Dangle
{
    float ang[2] = {}, vel[2] = {}; // pitch (about the gun's left), roll (about its barrel), radians
    int frame = -1;
};
std::map<std::pair<int, int>, Dangle> s_dangle;
int s_dangleFrame;

void DangleParts(const DObj *obj, int *partBits, int hand)
{
    if (hand < 0 || hand > 1 || !s_gunMotion[hand].have)
        return;
    const std::vector<int> &bones = DangleBones(obj);
    if (bones.empty())
        return;
    const GunMotion &m = s_gunMotion[hand];
    // where it hangs: the gun's own "down" leaned toward the felt gravity (a part at rest in the model hangs straight down
    // the gun upright)
    const float gx = m.gLocal[0], gy = m.gLocal[1], gz = std::min(-0.05f, m.gLocal[2]);
    const float target[2] = { -atan2f(gx, -gz), atan2f(gy, -gz) };
    const float lim = 1.2f; // (about 70 degrees: past it, it rides on the gun)
    const float dt = std::max(0.004f, std::min(0.05f, s_in.dt));
    const float w = 2.0f * 3.14159265f * 1.3f, zeta = 0.12f; // a short sling's swing, lightly damped
    for (int b : bones)
    {
        Dangle &d = s_dangle[{ hand, b }];
        if (d.frame != s_dangleFrame)
        {
            d.frame = s_dangleFrame;
            for (int st = 0; st < 2; ++st)
                for (int k = 0; k < 2; ++k)
                {
                    const float t = std::max(-lim, std::min(lim, target[k]));
                    d.vel[k] += (w * w * (t - d.ang[k]) - 2.0f * zeta * w * d.vel[k]) * dt * 0.5f;
                    d.ang[k] += d.vel[k] * dt * 0.5f;
                    if (d.ang[k] > lim || d.ang[k] < -lim)
                    {
                        d.ang[k] = std::max(-lim, std::min(lim, d.ang[k]));
                        d.vel[k] *= -0.3f; // (knocks against the gun)
                    }
                }
        }
        const float zero[3] = { 0.0f, 0.0f, 0.0f };
        const float ang[3] = { d.ang[0] * 57.2958f, 0.0f, d.ang[1] * 57.2958f };
        DObjSetLocalTag(obj, partBits, (unsigned)b, zero, ang);
    }
}

// ---- spent cases landing: a faint tink where they fall (the engine's own case effects make no sound of their own) ----
struct CaseFall
{
    int at;
    float pos[3];
    unsigned id;
    float vol;
};
std::vector<CaseFall> s_caseFalls;

// a case's landing sound for a weapon: the eject effect's own impact sound if it has one (then the engine plays it),
// else a brass / shell alias the loaded zones have (0: none, silent)
unsigned CaseSound(int weapon, bool *engineDoesIt)
{
    *engineDoesIt = false;
    const WeaponDef *wd = weapon > 0 ? BG_GetWeaponDef(weapon) : nullptr;
    const WeaponVariantDef *vd = weapon > 0 ? BG_GetWeaponVariantDef(weapon) : nullptr;
    if (!wd)
        return 0;
    static std::map<const WeaponDef *, std::pair<unsigned, bool>> s_cache;
    auto f = s_cache.find(wd);
    if (f != s_cache.end())
    {
        *engineDoesIt = f->second.second;
        return f->second.first;
    }
    bool engine = false;
    std::string impactSounds;
    if (const FxEffectDef *fx = wd->viewShellEjectEffect)
    {
        const int n = fx->elemDefCountLooping + fx->elemDefCountOneShot + fx->elemDefCountEmission;
        const FxElemDef *el = fx->elemDefs;
        for (int i = 0; el && i < n && i < 32; ++i)
        {
            // (the case's own spawn sound: the engine plays it as the effect starts)
            if (const char *own = el[i].spawnSound.spawnSound)
                if (*own)
                {
                    engine = true;
                    impactSounds += " ";
                    impactSounds += own;
                }
            const FxEffectDef *imp = el[i].effectOnImpact.handle;
            if (!imp)
                continue;
            const int m = imp->elemDefCountLooping + imp->elemDefCountOneShot + imp->elemDefCountEmission;
            const FxElemDef *ie = imp->elemDefs;
            for (int j = 0; ie && j < m && j < 32; ++j)
                if (const char *snd = ie[j].spawnSound.spawnSound)
                    if (*snd)
                    {
                        engine = true;
                        impactSounds += " ";
                        impactSounds += snd;
                    }
        }
    }
    unsigned id = 0;
    if (!engine)
    {
        // the game's own case sounds (sound/aliases: wpn_shell_eject, its rifle and large calibres, and a default)
        GunType gt;
        ReloadType grt;
        Classify((unsigned)weapon, gt, grt);
        const char *own = gt == GunType::Pistol || gt == GunType::Smg || gt == GunType::Revolver ? "wpn_shell_eject"
                          : gt == GunType::Rifle || gt == GunType::BoltSniper                    ? "wpn_shell_eject_rifle"
                          : gt == GunType::Mg                                                    ? "wpn_shell_eject_large"
                                                                                                 : "wpn_shell_default";
        for (const char *nm : { own, "wpn_shell_eject", "wpn_shell_default" })
        {
            const unsigned hh = (unsigned)SND_HashName(nm);
            if (!id && hh && SND_FindAliasFromId(hh))
                id = hh;
        }
        // (shotgun shells: plastic and brass, a duller knock; else brass)
        const bool shell = wd->weapClass == WEAPCLASS_SPREAD;
        static const char *const kBrass[] = { "fly_shell_casing", "fly_brass", "fly_shell_brass", "fly_casing",
                                              "wpn_shell_casing", "wpn_brass", "bullet_casing", "fly_shell_drop",
                                              "fly_shells_drop", "fly_brass_concrete", "fly_shell_casing_concrete",
                                              "prj_brass", "brass_bounce", "fly_shell_bounce", "fly_bullet_casing" };
        static const char *const kShell[] = { "fly_shotgun_shell", "fly_shell_shotgun", "fly_shotgun_shell_drop",
                                              "wpn_shotgun_shell", "fly_shell_plastic" };
        for (int pass = 0; pass < 2 && !id; ++pass)
        {
            const char *const *list = pass == 0 && shell ? kShell : kBrass;
            const int cnt = pass == 0 && shell ? (int)(sizeof(kShell) / sizeof(*kShell)) : (int)(sizeof(kBrass) / sizeof(*kBrass));
            for (int i = 0; i < cnt && !id; ++i)
            {
                const unsigned h = (unsigned)SND_HashName(list[i]);
                if (h && SND_FindAliasFromId(h))
                    id = h;
            }
        }
        // (once: every likely brass / shell alias name the loaded zones have, logged, to find the game's own)
        static bool s_probed;
        if (!s_probed)
        {
            s_probed = true;
            static const char *const kPre[] = { "fly_", "wpn_", "prj_", "" };
            static const char *const kMid[] = { "shell", "shells", "brass", "casing", "casings", "shell_casing",
                                                "shell_casings", "bullet_casing", "bullet_shell", "shell_drop",
                                                "shell_bounce", "shell_impact", "brass_impact", "casing_impact",
                                                "shellcasing", "brass_drop", "brass_bounce", "shell_eject", "eject",
                                                "shotgun_shell", "shell_shotgun", "brass_ground", "shell_land" };
            static const char *const kSuf[] = { "", "_plr", "_npc", "_concrete", "_metal", "_wood", "_dirt", "_default",
                                                "_mtl", "_cnc", "_shotgun", "_pistol", "_rifle", "_small", "_large", "_lp" };
            std::string hits;
            char nm[96];
            for (const char *a : kPre)
                for (const char *b : kMid)
                    for (const char *c : kSuf)
                    {
                        snprintf(nm, sizeof(nm), "%s%s%s", a, b, c);
                        const unsigned hh = (unsigned)SND_HashName(nm);
                        if (hh && SND_FindAliasFromId(hh))
                        {
                            hits += " ";
                            hits += nm;
                        }
                    }
            Com_Printf(8, "[vr] case sound aliases found:%s\n", hits.empty() ? " none" : hits.c_str());
        }
        // none by name: the quietest metal the guns have (a revolver's or a break-action's cases out), any weapon
        // (a revolver's or break-action's whole cylinder of cases is too much for one case: those guns only)
        if (!id)
        {
            auto own = s_gunSounds.find(weapon);
            if (own != s_gunSounds.end() && own->second.cases && !own->second.magIn)
                id = own->second.cases;
        }
    }
    Com_Printf(8, "[vr] case sound of %s: %s%s\n", vd && vd->szInternalName ? (const char *)vd->szInternalName : "?",
               engine ? "the effect's own on impact:" : id ? "ours" : "none", impactSounds.c_str());
    s_cache[wd] = { id, engine };
    *engineDoesIt = engine;
    return id;
}

void QueueCaseFall(int localClientNum, int weapon, const float portWorld[3], const float outDir[3], int now)
{
    bool engine;
    const unsigned id = CaseSound(weapon, &engine);
    if (!id || engine || s_caseFalls.size() > 24)
        return;
    const cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    // it lands about where the player stands' floor is, a little out from the port; falling from the port's height
    const float floorZ = cg->predictedPlayerState.origin[2];
    const float h = std::max(0.1f, (portWorld[2] - floorZ) / kIn);
    const float t = sqrtf(2.0f * (h + 0.15f) / 9.81f) + 0.12f; // (tossed up first)
    CaseFall c;
    c.at = now + (int)(t * 1000.0f);
    for (int k = 0; k < 2; ++k)
        c.pos[k] = portWorld[k] + outDir[k] * 22.0f;
    c.pos[2] = floorZ + 1.0f;
    c.id = id;
    c.vol = 0.7f; // (the game's case sound has its own bounces in it)
    s_caseFalls.push_back(c);
}

void CaseFallsFrame(int localClientNum, int now)
{
    for (size_t i = 0; i < s_caseFalls.size();)
        if (now >= s_caseFalls[i].at)
        {
            if (s_caseFalls[i].vol > 0.01f)
                CG_PlaySound(localClientNum, ENTITYNUM_NONE, s_caseFalls[i].pos, 0, false, s_caseFalls[i].vol, s_caseFalls[i].id);
            s_caseFalls[i] = s_caseFalls.back();
            s_caseFalls.pop_back();
        }
        else
            ++i;
}

// (testing, env BO1_VR_WEAPONSTATS: every loaded weapon's damage, pellets, kick and rate, once)
void WeaponStatsDump()
{
    static bool s_done;
    if (s_done || !getenv("BO1_VR_WEAPONSTATS"))
        return;
    s_done = true;
    const unsigned n = BG_GetNumWeapons();
    for (unsigned w = 1; w < n; ++w)
    {
        const WeaponDef *d = BG_GetWeaponDef(w);
        const WeaponVariantDef *v = BG_GetWeaponVariantDef(w);
        if (!d || !v)
            continue;
        GunType t;
        ReloadType r;
        Classify(w, t, r);
        Com_Printf(8, "[vr] wstat %s type %d dmg %d pellets %d hipkick %.2f-%.2f adskick %.2f-%.2f firetime %d power %.2f\n",
                   v->szInternalName ? (const char *)v->szInternalName : "?", (int)t, d->damage, d->shotCount,
                   d->fHipViewKickPitchMin, d->fHipViewKickPitchMax, d->fAdsViewKickPitchMin, d->fAdsViewKickPitchMax,
                   d->iFireTime, WeaponPower(w, t));
        bool engine;
        CaseSound((int)w, &engine);
    }
}

void GunMotionFrame(int localClientNum, cg_s *cg)
{
    WeaponStatsDump();
    ++s_dangleFrame;
    const float dt = std::max(0.004f, std::min(0.05f, s_in.dt));
    const bool sounds = HandlingSoundsOn() && StereoMode() != 0;
    for (int h = 0; h < 2; ++h)
    {
        GunMotion &m = s_gunMotion[h];
        const HandView &v = s_out.hands[h];
        if (v.item < 0 || v.kind != ItemKind::Gun || v.data < 0 || v.data > 2)
        {
            m.have = false;
            continue;
        }
        const int weapon = v.dwLeft ? s_slotLeftWeapon[v.data] : s_slotWeapon[v.data];
        float wp[3], ax[3][3];
        ToWorld(v.pose.pos, wp);
        RotToWorldAxes(v.pose.rot, ax);
        for (float &c : wp)
            c /= kIn;
        const bool fresh = !m.have || m.weapon != weapon;
        float jump2 = 0.0f;
        for (int k = 0; k < 3; ++k)
            jump2 += (wp[k] - m.pos[k]) * (wp[k] - m.pos[k]);
        if (fresh || jump2 > 1.0f)
        {
            // (just taken up, or the player moved a long way at once: no swing from it)
            m = GunMotion();
            m.have = true;
            m.weapon = weapon;
            m.slot = v.data;
            memcpy(m.pos, wp, sizeof(wp));
            memcpy(m.q, v.pose.rot, sizeof(m.q));
            m.nextRattle = m.nextSettle = cg->time + 400;
            continue;
        }
        float nv[3], acc2 = 0.0f, sp2 = 0.0f;
        for (int k = 0; k < 3; ++k)
        {
            nv[k] = (wp[k] - m.pos[k]) / dt;
            const float a = (nv[k] - m.vel[k]) / dt;
            m.acc[k] += (std::max(-80.0f, std::min(80.0f, a)) - m.acc[k]) * 0.5f;
            m.vel[k] = nv[k];
            m.pos[k] = wp[k];
            acc2 += m.acc[k] * m.acc[k];
            sp2 += nv[k] * nv[k];
        }
        float dq = fabsf(m.q[0] * v.pose.rot[0] + m.q[1] * v.pose.rot[1] + m.q[2] * v.pose.rot[2] + m.q[3] * v.pose.rot[3]);
        dq = std::min(1.0f, dq);
        const float ang = 2.0f * acosf(dq) / dt;
        m.angSpeed += (ang - m.angSpeed) * 0.5f;
        memcpy(m.q, v.pose.rot, sizeof(m.q));
        m.accMag = sqrtf(acc2);
        m.speed = sqrtf(sp2);
        m.slot = v.data;
        const float g[3] = { -m.acc[0], -m.acc[1], -9.81f - m.acc[2] };
        float gl[3], l = 0.0f;
        for (int i = 0; i < 3; ++i)
        {
            gl[i] = g[0] * ax[i][0] + g[1] * ax[i][1] + g[2] * ax[i][2];
            l += gl[i] * gl[i];
        }
        l = sqrtf(l);
        for (int i = 0; i < 3; ++i)
            m.gLocal[i] = l > 1e-3f ? gl[i] / l : (i == 2 ? -1.0f : 0.0f);
        if (!sounds || weapon <= 0)
            continue;
        float at[3];
        ToWorld(v.pose.pos, at);
        // shaken hard (a jerk of the arm, a snap turn of the wrist): its loose parts knock
        const float jolt = std::max(m.accMag / 30.0f, m.angSpeed / 10.0f);
        if (jolt > 1.0f && cg->time >= m.nextRattle)
        {
            if (const unsigned id = HandlingAlias(weapon, m.slot, false))
            {
                const float vol = std::min(0.4f, 0.1f + (jolt - 1.0f) * 0.2f) * HandlingVolume();
                CG_PlaySound(localClientNum, ENTITYNUM_NONE, at, 0, false, vol, id);
            }
            m.nextRattle = cg->time + 280 + rand() % 140;
        }
        // brought to rest after a sweep: it settles in the hands
        m.peakSpeed = std::max(m.peakSpeed * (1.0f - dt * 0.8f), m.speed);
        if (m.speed < 0.15f && m.peakSpeed > 1.4f && cg->time >= m.nextSettle)
        {
            if (const unsigned id = HandlingAlias(weapon, m.slot, true))
                CG_PlaySound(localClientNum, ENTITYNUM_NONE, at, 0, false,
                             std::min(0.3f, 0.08f + (m.peakSpeed - 1.4f) * 0.08f) * HandlingVolume(), id);
            m.peakSpeed = 0.0f;
            m.nextSettle = cg->time + 700;
        }
    }
    CaseFallsFrame(localClientNum, cg->time);
}

// the gun in use in the right hand: the game's own reload, animated on the game's gun (the left hand follows the game's
// left hand: s_autoBlend); any other gun: loaded at once
void GameReload(int localClientNum, cg_s *cg, int weapon)
{
    const playerState_s *ps = &cg->predictedPlayerState;
    if (weapon > 0 && weapon == (int)ps->weapon && s_gameModelHand == 1)
    {
        s_autoReload = true;
        s_autoReloadSeen = false;
        s_autoReloadAt = cg->time;
        Cbuf_AddText(localClientNum, "+reload\n");
        Later(6, "-reload\n");
    }
    else if (weapon > 0 && weapon == (int)ps->weapon && ClassicControlsOn())
    {
        // (the game's reload, its time and sounds, on a gun drawn as our own model)
        Cbuf_AddText(localClientNum, "+reload\n");
        Later(6, "-reload\n");
    }
    else if (weapon > 0)
    {
        char cmd[64];
        snprintf(cmd, sizeof(cmd), "bo1_vrreload %d -1", weapon);
        CL_AddReliableCommand(localClientNum, cmd);
    }
}

void Apply(int localClientNum)
{
    for (size_t i = 0; i < s_delayed.size();)
        if (--s_delayed[i].frames <= 0)
        {
            Cbuf_AddText(localClientNum, s_delayed[i].cmd.c_str());
            s_delayed.erase(s_delayed.begin() + i);
        }
        else
            ++i;
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    AutoReloadFrame(cg);
    if (s_classicReload)
    {
        s_classicReload = false;
        const HandView &rh = s_out.hands[1];
        if (rh.item >= 0 && rh.kind == ItemKind::Gun && rh.data >= 0 && rh.data < 3)
            GameReload(localClientNum, cg, rh.dwLeft ? s_slotLeftWeapon[rh.data] : s_slotWeapon[rh.data]);
    }
    GunMotionFrame(localClientNum, cg);
    if (GunLogDvarOn())
    {
        // (testing: a held bottle's top against the mouth, and how far it's tipped, as the body judges the drink)
        static int s_n;
        for (int h = 0; h < 2; ++h)
            if (s_out.hands[h].item >= 0 && s_out.hands[h].kind == ItemKind::Soda && ++s_n % 20 == 0)
            {
                float mouth[3], top[3], up[3];
                const float kMouth[3] = { 0.0f, -0.09f, -0.07f }, kTop[3] = { 0.0f, 0.10f, 0.0f }, kUp[3] = { 0, 1, 0 };
                RotateByQuat(s_in.head.rot, kMouth, mouth);
                RotateByQuat(s_in.hand[h].grip.rot, kTop, top);
                RotateByQuat(s_in.hand[h].grip.rot, kUp, up);
                float d2 = 0.0f;
                for (int k = 0; k < 3; ++k)
                {
                    const float dd = (s_in.hand[h].grip.pos[k] + top[k]) - (s_in.head.pos[k] + mouth[k]);
                    d2 += dd * dd;
                }
                Com_Printf(8, "[vr] hand %d bottle: top %.3f m from the mouth (drinks within 0.10), up %.2f (under 0.5), squeeze %.2f, "
                              "drinking %.2f s, dt %.3f\n",
                           h, sqrtf(d2), up[1], s_in.hand[h].squeeze, s_out.hands[h].drink, s_in.dt);
            }
    }
    if (s_burpAt && cg->time >= s_burpAt)
    {
        s_burpAt = 0;
        if (const unsigned id = SND_FindAliasId((char *)"evt_belch"))
            CG_PlaySound(localClientNum, cg->clientNum, nullptr, 0, 0, 1.0f, id);
    }
    for (const BodyEvent &e : s_out.events)
    {
        // a gun's effects the game's own gun model doesn't make here: a live round out of the port (racking), and for
        // the left-handed gun (drawn without the game's animated model) the flash and the empty case
        const WeaponDef *wd = e.slot >= 0 && e.slot < 3 && s_slotWeapon[e.slot] > 0 ? BG_GetWeaponDef(s_slotWeapon[e.slot]) : nullptr;
        const int gunHand = e.type == BodyEventType::RoundEjected ? 1 - e.hand : e.hand;
        // (a round going off: every gun but the game's own in the right hand, whose animated model ejects its cases)
        const bool shotHere = e.type == BodyEventType::Shot &&
                              !(e.hand == 1 && s_gameModelHand == 1 && e.slot == s_in.activeSlot && !e.dwLeft);
        if (wd && (e.type == BodyEventType::RoundEjected || shotHere) &&
            s_out.hands[gunHand].item >= 0 && s_out.hands[gunHand].kind == ItemKind::Gun)
        {
            const Pose &g = s_out.hands[gunHand].pose;
            const GunProfile &gp = ProfileFor(s_in, e.slot);
            float port[3], axis[3][3], wp[3];
            GunPoint(g, gunHand == 0, gp.port, port);
            ToWorld(port, wp);
            RotToWorldAxes(g.rot, axis);
            // the case flies out to the right (left for a left hand), up and back
            float ej[3][3];
            for (int i = 0; i < 3; ++i)
            {
                ej[0][i] = axis[1][i] * (gunHand == 0 ? 1.0f : -1.0f);
                ej[2][i] = axis[2][i];
                ej[1][i] = axis[0][i];
            }
            if (wd->viewShellEjectEffect)
            {
                FX_PlayOrientedEffect(localClientNum, wd->viewShellEjectEffect, cg->time, wp, ej);
                const int ew = e.dwLeft ? s_slotLeftWeapon[e.slot] : s_slotWeapon[e.slot];
                QueueCaseFall(localClientNum, ew > 0 ? ew : s_slotWeapon[e.slot], wp, ej[0], cg->time);
            }
            if (shotHere && wd->viewFlashEffect)
            {
                float muzzle[3], local[3] = { 0.0f, gp.port[1], gp.foregrip[2] - 0.15f };
                GunPoint(g, true, local, muzzle);
                ToWorld(muzzle, wp);
                FX_PlayOrientedEffect(localClientNum, wd->viewFlashEffect, cg->time, wp, axis);
            }
        }
        if (e.type == BodyEventType::Shot && !shotHere && wd && wd->viewShellEjectEffect && e.hand >= 0 && e.hand < 2 &&
            s_out.hands[e.hand].item >= 0 && s_out.hands[e.hand].kind == ItemKind::Gun)
        {
            // the game's own animated gun threw its case: it lands too
            const Pose &g = s_out.hands[e.hand].pose;
            const GunProfile &gp = ProfileFor(s_in, e.slot);
            float port[3], axis[3][3], wp[3], out[3];
            GunPoint(g, e.hand == 0, gp.port, port);
            ToWorld(port, wp);
            RotToWorldAxes(g.rot, axis);
            for (int i = 0; i < 3; ++i)
                out[i] = axis[1][i] * (e.hand == 0 ? 1.0f : -1.0f);
            QueueCaseFall(localClientNum, s_slotWeapon[e.slot], wp, out, cg->time);
        }
        if (e.type == BodyEventType::Shot)
        {
            static int s_shots;
            if (s_shots++ < 40)
            {
                const HandView &sv = s_out.hands[1 - e.hand];
                Com_Printf(8, "[vr] shot: hand %d, slot %d; the other hand's hold %.2f%s\n", e.hand, e.slot, sv.hold,
                           sv.hold > 0.0f ? (sv.firmHold ? " (firm)" : " (soft)") : "");
            }
        }
        // the game's weapon in use fires as usual, once the game has it up; until then (just drawn, being put away,
        // mid-reload) its shots go through the server like any other gun's, so a shot is never lost
        const bool inUse = e.slot == s_in.activeSlot && !e.dwLeft;
        const playerState_s *eps = &cg->predictedPlayerState;
        const int st = (int)eps->weaponstate;
        const bool gameReady = st == WEAPON_READY || st == WEAPON_FIRING || st == WEAPON_CONT_FIRE_IN ||
                               st == WEAPON_CONT_FIRE_LOOP || st == WEAPON_CONT_FIRE_OUT;
        // (a special weapon in use: the right hand's gun is it)
        const bool special = s_specialWeapon && e.hand == 1 && !e.dwLeft;
        const bool gameGun =
            special || (inUse && e.slot >= 0 && e.slot < 3 && (int)eps->weapon == s_slotWeapon[e.slot] && gameReady);
        const int weapon = e.slot >= 0 && e.slot < 3 ? (e.dwLeft ? s_slotLeftWeapon[e.slot] : s_slotWeapon[e.slot]) : 0;
        // a working part's sound, from the gun in that hand (louder the harder it was worked: e.vel[0], 0..1)
        auto partSound = [&](unsigned GunSounds::*which, float how) {
            auto f = s_gunSounds.find(weapon);
            if (f == s_gunSounds.end() || !(f->second.*which))
                return;
            const int gh = e.hand >= 0 && e.hand < 2 && s_out.hands[e.hand].item >= 0 &&
                                   s_out.hands[e.hand].kind == ItemKind::Gun
                               ? e.hand
                               : 1 - std::max(0, std::min(1, e.hand));
            float at[3];
            ToWorld(s_out.hands[gh].pose.pos, at);
            const float vol = 0.3f + 0.7f * std::max(0.0f, std::min(1.0f, how));
            CG_PlaySound(localClientNum, ENTITYNUM_NONE, at, 0, false, vol, f->second.*which);
        };
        switch (e.type)
        {
        case BodyEventType::DryFire:
            // the hammer falls on nothing: the gun's own empty click, unless the game clicks it itself (its weapon in
            // use, with nothing in it)
            if (weapon > 0 && (LoadedRounds(weapon) > 0 ||
                               weapon != (int)CG_GetLocalClientGlobals(localClientNum)->predictedPlayerState.weapon))
            {
                const WeaponDef *wd = BG_GetWeaponDef(weapon);
                const char *an = wd ? (const char *)wd->emptyFireSoundPlayer : nullptr;
                if (!an || !*an)
                    an = wd ? (const char *)wd->emptyFireSound : nullptr;
                const unsigned id = an && *an ? SND_FindAliasId((char *)an) : 0;
                if (id)
                {
                    float at[3];
                    ToWorld(s_out.hands[e.hand >= 0 && e.hand < 2 ? e.hand : 1].pose.pos, at);
                    CG_PlaySound(localClientNum, ENTITYNUM_NONE, at, 0, false, 1.0f, id);
                }
            }
            break;
        case BodyEventType::SlideBack:
            partSound(&GunSounds::back, e.vel[0]);
            break;
        case BodyEventType::Rack:
            partSound(&GunSounds::home, e.vel[0] > 0.0f ? e.vel[0] : 1.0f);
            break;
        case BodyEventType::Opened:
            partSound(&GunSounds::open, e.vel[0] > 0.0f ? e.vel[0] : 0.6f);
            break;
        case BodyEventType::HingeStop:
            if (s_in.reload[e.slot >= 0 && e.slot < 3 ? e.slot : 0] == ReloadType::Revolver)
                partSound(&GunSounds::cases, e.vel[0]);
            else
                partSound(&GunSounds::open, e.vel[0] * 0.6f);
            break;
        case BodyEventType::CasesOut:
            if (weapon > 0)
            {
                // the gun emptied: its rounds back to the reserve (the spent ones gone)
                char cmd[64];
                snprintf(cmd, sizeof(cmd), "bo1_vrreload %d -5", weapon);
                CL_AddReliableCommand(localClientNum, cmd);
            }
            break;
        case BodyEventType::Closed:
            partSound(&GunSounds::close, e.vel[0] > 0.0f ? e.vel[0] : 0.8f);
            break;
        case BodyEventType::Fire:
            if (gameGun)
                Cbuf_AddText(localClientNum, "+attack\n");
            else if (weapon > 0)
            {
                // any other gun in a hand: fired by the server, from where it points (held: again at its rate)
                OffFire &f = s_offFire[e.hand];
                f.weapon = weapon;
                f.slot = e.slot;
                f.dwLeft = e.dwLeft;
                const WeaponDef *fd = BG_GetWeaponDef(weapon);
                f.automatic = fd && fd->fireType == WEAPON_FIRETYPE_FULLAUTO;
                f.intervalMs = fd ? std::max(50, fd->iFireTime) : 100;
                f.nextMs = 0;
                f.held = true;
            }
            break;
        case BodyEventType::FireRelease:
            if (inUse || special)
                Later(1, "-attack\n");
            s_offFire[e.hand].held = false;
            break;
        case BodyEventType::SelectSlot:
            if (e.slot >= 0 && e.slot < 3 && s_slotWeapon[e.slot] > 0)
                CG_SelectWeaponIndex(localClientNum, (unsigned)s_slotWeapon[e.slot]);
            break;
        case BodyEventType::MinePlaced:
            if (s_mineWeapon > 0)
            {
                // where it was set down to the server, then the game's own plant: the mine weapon up, fired
                float p[3];
                ToWorld(e.vel, p);
                char cmd[96];
                snprintf(cmd, sizeof(cmd), "bo1_vrplant %.0f %.0f %.0f", p[0], p[1], p[2]);
                CL_AddReliableCommand(localClientNum, cmd);
                s_minePrev = (int)cg->predictedPlayerState.weapon;
                CG_SelectWeaponIndex(localClientNum, (unsigned)s_mineWeapon);
                s_minePlantAt = 1;
                Com_Printf(8, "[vr] mine set down at %.0f %.0f %.0f\n", p[0], p[1], p[2]);
            }
            break;
        case BodyEventType::MagEject:
            partSound(&GunSounds::magOut, 0.8f);
            if (weapon > 0 && e.slot >= 0 && e.slot < 3 &&
                (s_in.reload[e.slot] == ReloadType::Magazine || s_in.reload[e.slot] == ReloadType::MagazineBolt))
            {
                // a magazine out: its rounds go with it (back to the reserve), but for the one in the chamber
                const bool chambered = e.hand >= 0 && e.hand < 2 && s_out.hands[e.hand].chambered;
                char cmd[64];
                snprintf(cmd, sizeof(cmd), "bo1_vrreload %d %d", weapon, chambered ? -4 : -5);
                CL_AddReliableCommand(localClientNum, cmd);
            }
            if (weapon > 0 && e.slot >= 0 && e.slot < 3 && s_in.reload[e.slot] == ReloadType::EnBloc)
            {
                // an en-bloc clip out: whatever it still held goes back to the reserve (the game has no clip out)
                char cmd[64];
                snprintf(cmd, sizeof(cmd), "bo1_vrreload %d -2", weapon);
                CL_AddReliableCommand(localClientNum, cmd);
            }
            break;
        case BodyEventType::SodaDrunk:
        {
            // the bottle's sounds (held from the game's own drink: HoldDrinkSounds) now, as it's drunk by hand
            cg_s *cgd = CG_GetLocalClientGlobals(localClientNum);
            // drunk: the swallow now, the burp after it; the game's drink let go (the perk given as it ends)
            for (const char *a : { "evt_perk_swallow", "evt_bottle_break" })
                if (const unsigned id = SND_FindAliasId((char *)a))
                    CG_PlaySound(localClientNum, cgd->clientNum, nullptr, 0, 0, 1.0f, id);
            s_burpAt = cgd->time + 900;
            s_drinkRelease = true;
            s_drinkSounds.clear();
            Com_Printf(8, "[vr] soda drunk: the game's drink let go\n");
            break;
        }
        case BodyEventType::MagInsert:
        case BodyEventType::ShellInsert:
            if (e.type == BodyEventType::ShellInsert)
                partSound(&GunSounds::shellIn, e.vel[0] > 0.0f ? e.vel[0] : 0.6f);
            else
                partSound(&GunSounds::magIn, e.vel[0] > 0.0f ? e.vel[0] : 0.9f);
            if (weapon > 0)
            {
                // loaded by hand: the rounds go in at once (the server moves them from the reserve), no animation
                char cmd[64];
                // a stripper clip: five rounds (no more than there is room for)
                const bool strip = e.slot >= 0 && e.slot < 3 && s_in.reload[e.slot] == ReloadType::StripperBolt;
                const bool magFed = e.slot >= 0 && e.slot < 3 &&
                                    (s_in.reload[e.slot] == ReloadType::Magazine ||
                                     s_in.reload[e.slot] == ReloadType::MagazineBolt);
                // (a full magazine behind a round already chambered: one more than the clip, -3)
                snprintf(cmd, sizeof(cmd), "bo1_vrreload %d %d", weapon,
                         e.type == BodyEventType::ShellInsert ? 1 : strip ? 5 : magFed ? -3 : -1);
                CL_AddReliableCommand(localClientNum, cmd);
            }
            break;
        case BodyEventType::AltMode:
            // to the gun's second mode (its underbarrel), or back from it: the game's switch to that weapon
            if (e.slot >= 0 && e.slot < 3 && s_slotWeapon[e.slot] > 0)
            {
                const WeaponVariantDef *av = BG_GetWeaponVariantDef((unsigned)s_slotWeapon[e.slot]);
                const unsigned alt = av ? av->altWeaponIndex : 0;
                const unsigned now = cg->predictedPlayerState.weapon;
                const unsigned to = now == alt ? (unsigned)s_slotWeapon[e.slot] : alt;
                if (to)
                    CG_SelectWeaponIndex(localClientNum, to);
                Com_Printf(8, "[vr] alt mode: %s\n", to == alt ? "on" : "off");
            }
            break;
        case BodyEventType::GrenadeThrow:
        {
            // the throw's velocity to the server (game/g_weapon.cpp gives it to the grenade this throw makes), then
            // the game's own throw, held long enough for it to start
            float v[3];
            DirToWorld(e.vel, v);
            const float k = ThrowScaleDvar()->current.value;
            // (and where the hand let it go)
            float rp[3] = {};
            const bool haveRp = e.hand >= 0 && e.hand < 2 && s_in.hand[e.hand].tracked;
            if (haveRp)
                ToWorld(s_in.hand[e.hand].grip.pos, rp);
            char cmd[160];
            if (haveRp)
                snprintf(cmd, sizeof(cmd), "bo1_vrthrow %.0f %.0f %.0f %.1f %.1f %.1f", v[0] * k, v[1] * k, v[2] * k, rp[0],
                         rp[1], rp[2]);
            else
                snprintf(cmd, sizeof(cmd), "bo1_vrthrow %.0f %.0f %.0f", v[0] * k, v[1] * k, v[2] * k);
            CL_AddReliableCommand(localClientNum, cmd);
            // a lethal is the game's frag throw, a tactical (monkey bomb, Gersh device, QED, dolls) its tactical one
            const bool tactical = e.slot >= 0 && e.slot < (int)s_body.items.size() && s_body.items[e.slot].data == 1;
            if (s_cookHeld && !tactical)
            {
                // cooked: the game's throw already held since the lever went (its fuse counting): let it go now
                Cbuf_AddText(localClientNum, "-frag\n");
                s_cookHeld = false;
            }
            else
            {
                Cbuf_AddText(localClientNum, tactical ? "+smoke\n" : "+frag\n");
                Later(20, tactical ? "-smoke\n" : "-frag\n");
            }
            {
                const playerState_s *ps = &cg->predictedPlayerState;
                const WeaponVariantDef *ov = ps->offHandIndex > 0 ? BG_GetWeaponVariantDef(ps->offHandIndex) : nullptr;
                Com_Printf(8, "[vr] throw: offhand %d (%s), %d left, weapon state %d\n", ps->offHandIndex,
                           ov && ov->szInternalName ? (const char *)ov->szInternalName : "none",
                           ps->offHandIndex > 0 ? BG_WeaponAmmo(ps, ps->offHandIndex) : 0, (int)ps->weaponstate);
            }
            break;
        }
        case BodyEventType::AutoReload:
            GameReload(localClientNum, cg, weapon);
            break;
        case BodyEventType::GrenadeCook:
            // the lever gone: the game's grenade throw begun and held (its cooking: the fuse counts from now, as the
            // flat game's held throw does), let go when the hand throws it
            Cbuf_AddText(localClientNum, "+frag\n");
            s_cookHeld = true;
            s_cookStart = cg->time;
            break;
        case BodyEventType::Melee:
            // (a fast swing: what it strikes is found where the hand, the blade or the gun goes: VrStrikes)
            break;
        default: break;
        }
        static const char *const kNames[] = { "fire", "fire release", "dry fire", "select slot", "magazine out",
                                              "magazine in (reload)", "shell in", "racked", "live round ejected",
                                              "grenade taken", "pin pulled", "grenade thrown", "soda drunk",
                                              "dropped", "grabbed", "pull started", "holstered", "melee",
                                              "holster reached", "opened", "closed", "alt mode", "mine set down",
                                              "shot", "slide back", "hinge stop", "cases out", "auto reload",
                                              "grenade cooking" };
        static_assert(sizeof(kNames) / sizeof(kNames[0]) == (size_t)BodyEventType::Count, "an event without a name");
        if (e.type != BodyEventType::ZoneEnter && e.type != BodyEventType::Shot && (int)e.type < (int)BodyEventType::Count)
            Com_Printf(8, "[vr] %s (hand %d, %d)\n", kNames[(int)e.type], e.hand, e.slot);
    }
}

// what is drawn besides the gun in use and the props: held things, things flying to a hand
// the glow on a thing a hand points at (the telekinetic grab's highlight): a small light on it while pointed at
unsigned s_hoverFx[2];
int s_hoverFxItem[2] = { -1, -1 };

void HoverHighlight(int localClientNum)
{
    static const FxEffectDef *s_glow;
    static bool s_tried;
    if (!s_tried)
    {
        s_tried = true;
        for (const char *n : { "misc/fx_theater_mode_camera_head_glow_white", "misc/fx_zombie_powerup_solo_on",
                               "misc/fx_zombie_powerup_on" })
            if ((s_glow = FxNamed(n)) != nullptr)
            {
                Com_Printf(8, "[vr] highlight: %s\n", n);
                break;
            }
    }
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    for (int h = 0; h < 2; ++h)
    {
        const int want = s_have ? s_out.hands[h].hover : -1;
        auto it = want >= 0 ? s_props.find(want) : s_props.end();
        const int now = it != s_props.end() ? want : -1;
        if (now == s_hoverFxItem[h])
            continue;
        if (s_hoverFx[h])
            FX_ThroughWithEffect(localClientNum, s_hoverFx[h], true);
        s_hoverFx[h] = 0;
        s_hoverFxItem[h] = now;
        if (GunLogDvarOn())
            Com_Printf(8, "[vr] hand %d highlights %d\n", h, now);
        if (now >= 0 && s_glow)
        {
            const float axis[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
            float org[3] = { it->second.pos[0], it->second.pos[1], it->second.pos[2] + 3.0f };
            s_hoverFx[h] = FX_PlayOrientedEffect(localClientNum, s_glow, cg->time, org, axis);
        }
    }
}

// every gun in a hand that isn't the game's own view model: its own engine object, so it is drawn as the game draws
// the gun in use (the weapon's hidden parts hidden, its camo and options, its slide / bolt / pump moving), not a bare
// model. Client object handles past the networked entity numbers' range (1536 the view model, 1537.. mod entities).
} // namespace
void SetGunBones(const DObj *obj, int *partBits, const HandView &v, int slot, bool cycle = true, float trigger = 0.0f,
                 int hand = -1);
bool GunSlide(const DObj *obj, const HandView &v, int slot, bool cycle, int *boneOut, float *travel);
int FindBoneAll(const DObj *obj, const char *name);
bool GunHinge(const DObj *obj, const HandView &v, int slot, int *boneOut, float angles[3]);
void MeasureSlideHome(const XModel *xm, int weapon);
extern int s_restHingeBone;
extern float s_restHingeAngles[3];
void WriteRestSkeleton(const XModel *model, const cpose_t &pose, DObjAnimMat *mm, int movedBone, const float moved[3]);
namespace
{
struct HandGun
{
    int weapon = 0;
    unsigned char model = 0;
    bool drawn = false;
    HandView view; // (for its moving part: GunControllers)
    int slot = 0;
    const DObj *obj = nullptr;
    cpose_t pose;
    unsigned hideBase[5] = {}; // (the weapon's own hidden parts)
    bool magHidden = false;
    int shells = -1; // (the live rounds its shells are drawn for)
    float axis[3][3] = {}; // (its axes in the world: forward, left, up)
};
HandGun s_handGun[2];
// (the hands' things' client object handles are also their scene entity numbers: the renderer finds a skinned
// object's DObj by its entity number when it draws its shadow; under the scene's 1536, above the game's entities)
constexpr unsigned kHandGunHandle[2] = { 1535, 1534 };
// (drawn skinned: render flag 4, not as a static model in its rest pose, so their bones show)

void FreeHandGun(int localClientNum, int h)
{
    if (s_handGun[h].weapon && Com_GetClientDObj(kHandGunHandle[h], localClientNum))
        Com_SafeClientDObjFree(kHandGunHandle[h], localClientNum);
    s_handGun[h].weapon = 0;
}

// the parts a weapon hides (the attachments it doesn't have): its hide tags, found by name in the object's models
// a break-action's shells drawn only for the live rounds in it (an emptied gun shows empty chambers): the bottom
// barrel's for the first, the top's for the second; bits of the model's own bones from 'base'
// a revolver's rounds in the cylinder: their own part beside the speedloader's (they go with it: out when it's out)
int MagRoundsBone(const XModel *xm, int mb)
{
    if (!xm || mb < 0 || strcmp(BoneName(xm, mb), "tag_speedloader"))
        return -1;
    for (int b = 0; b < xm->numBones && b < 160; ++b)
        if (!strcmp(BoneName(xm, b), "tag_bullets"))
            return b;
    return -1;
}

void ShellBits(const XModel *xm, int base, int loaded, unsigned bits[5])
{
    static const char *const kShells[] = { "j_shell_bottom", "j_shell_top" };
    for (int s = 0; s < 2; ++s)
    {
        if (loaded > s)
            continue;
        for (int b = 0; xm && b < xm->numBones && base + b < 160; ++b)
            if (!strcmp(BoneName(xm, b), kShells[s]))
                bits[(base + b) >> 5] |= 0x80000000u >> ((base + b) & 31);
    }
}

int LoadedRounds(int weapon)
{
    if (weapon <= 0)
        return 0;
    const playerState_s *ps = &CG_GetLocalClientGlobals(s_lc)->predictedPlayerState;
    return BG_GetAmmoInClip(ps, weapon);
}

int HideWeaponParts(const DObj *obj, const WeaponVariantDef *vd, unsigned bits[5])
{
    int n = 0;
    for (int t = 0; vd && t < 32 && vd->hideTags[t]; ++t)
    {
        const char *name = SL_ConvertToString(vd->hideTags[t], SCRIPTINSTANCE_SERVER);
        const int b = name && *name ? FindBoneAll(obj, name) : -1;
        unsigned char bone = 254;
        if (b < 0 && DObjGetBoneIndex(obj, vd->hideTags[t], &bone, -1))
            bits[bone >> 5] |= 0x80000000u >> (bone & 31), ++n;
        else if (b >= 0)
            bits[b >> 5] |= 0x80000000u >> (b & 31), ++n;
    }
    return n;
}

// a gun let go of (on the floor, or flying to a hand): drawn as it's held (the model in the hand, its parts hidden as
// the weapon hides them: no attachments it doesn't have), not as the weapon's world model with every part on
struct DroppedGun
{
    int prop = -1, weapon = 0;
    cpose_t pose;
};
DroppedGun s_dropped[4];
constexpr unsigned kDroppedHandle[4] = { 1531, 1530, 1529, 1528 };
std::set<int> s_droppedDrawn; // (the props drawn so: AddPropDrawSurfs leaves them)

void AddDroppedGuns(int localClientNum)
{
    s_droppedDrawn.clear();
    int used = 0;
    bool keep[4] = {};
    for (auto &kv : s_props)
    {
        const Prop &p = kv.second;
        if (p.kind != ItemKind::Gun || used >= 4 || p.data < 0 || p.data >= 3)
            continue;
        const int w = s_slotWeapon[p.data];
        const WeaponDef *d = w > 0 ? BG_GetWeaponDef((unsigned)w) : nullptr;
        const XModel *xm = d && d->gunXModel ? (const XModel *)d->gunXModel[0] : nullptr;
        if (!xm)
            continue;
        // its slot: the one it had, else a free one
        int k = -1;
        for (int i = 0; i < 4 && k < 0; ++i)
            if (s_dropped[i].prop == kv.first)
                k = i;
        for (int i = 0; i < 4 && k < 0; ++i)
            if (!keep[i] && (s_dropped[i].prop < 0 || !s_props.count(s_dropped[i].prop)))
                k = i;
        if (k < 0)
            continue;
        keep[k] = true;
        ++used;
        DroppedGun &dg = s_dropped[k];
        DObj *obj = Com_GetClientDObj(kDroppedHandle[k], localClientNum);
        if (dg.prop != kv.first || dg.weapon != w || !obj)
        {
            if (obj)
                Com_SafeClientDObjFree(kDroppedHandle[k], localClientNum);
            DObjModel_s m = {};
            m.model = (XModel *)xm;
            obj = Com_ClientDObjCreate(&m, 1, nullptr, kDroppedHandle[k], localClientNum);
            if (!obj)
            {
                dg.prop = -1;
                continue;
            }
            dg.prop = kv.first;
            dg.weapon = w;
            memset(&dg.pose, 0, sizeof(dg.pose));
            dg.pose.eType = 21;
            dg.pose.localClientNum = (unsigned char)localClientNum;
            unsigned bits[5] = {};
            HideWeaponParts(obj, BG_GetWeaponVariantDef((unsigned)w), bits);
            DObjSetHidePartBits(obj, bits);
        }
        Vec3Copy(p.pos, dg.pose.origin);
        float axis[3][3];
        UnitQuatToAxis(p.quat, axis);
        AxisToAngles(axis, dg.pose.angles);
        DObjLock(obj);
        DObjClearSkel(obj);
        DObjUnlock(obj);
        {
            int all[5] = { -1, -1, -1, -1, -1 };
            DObjAnimMat *mats = CG_DObjCalcPose(&dg.pose, obj, all);
            const float none[3] = { 0.0f, 0.0f, 0.0f };
            WriteRestSkeleton(xm, dg.pose, mats, -1, none);
        }
        float lighting[3] = { p.pos[0], p.pos[1], p.pos[2] + 4.0f };
        R_AddDObjToScene(obj, &dg.pose, kDroppedHandle[k], 0x400004u, lighting, 0.0f, 0.0f, 0.0f, 0.0f, -1, -1, nullptr,
                         nullptr, 0.0f, 1.0f);
        s_droppedDrawn.insert(kv.first);
    }
    for (int i = 0; i < 4; ++i)
        if (!keep[i] && s_dropped[i].prop >= 0)
        {
            if (Com_GetClientDObj(kDroppedHandle[i], localClientNum))
                Com_SafeClientDObjFree(kDroppedHandle[i], localClientNum);
            s_dropped[i].prop = -1;
        }
}

// a magazine in a hand: the gun's own magazine (its part of the gun's model: the bones under its magazine bone shown,
// the rest hidden), held at the palm as it sits in the gun, the gun's way up as the hand is turned; not loose rounds
constexpr unsigned kMagHandle[2] = { 1527, 1526 };
struct HeldMag
{
    int weapon = 0;
    bool drawn = false;
    int magBone = -1;
    cpose_t pose;
};
HeldMag s_heldMag[2];
bool s_vmMagHidden; // (the game's gun's magazine hidden by us: it's out)

// how a magazine, a clip or a round sits in the hand holding it, by the kind of loading (the hand's frame: y up
// through the top of the fist, -z out of its front): a magazine (a cell) in the fist with its top just out of the top
// of it, ready to go in; a stripper or en-bloc clip, a speedloader, a shell or a single round between the thumb and
// fingertips, pointing ahead
void HeldInHand(ItemKind kind, int slot, Pose &p)
{
    if (kind == ItemKind::Grenade)
    {
        // a grenade sits in the palm with most of it above the fist, its top (the pin) up where the other hand takes it,
        // not sunk into the fingers: its own middle (its bounds', not its model's origin) put there
        const XModel *m = ModelFor(kind, slot);
        if (!m)
            return;
        float mins[3], maxs[3];
        XModelGetBounds(m, mins, maxs);
        // (the model's x, y, z are the hand's ahead (-z), left (-x), up (+y): its middle in the hand's frame, metres)
        const float c[3] = { -0.5f * (mins[1] + maxs[1]) * 0.0254f, 0.5f * (mins[2] + maxs[2]) * 0.0254f,
                             -0.5f * (mins[0] + maxs[0]) * 0.0254f };
        const float want[3] = { 0.0f, 0.03f, -0.015f };
        float local[3], w[3];
        for (int k = 0; k < 3; ++k)
            local[k] = want[k] - c[k];
        RotateByQuat(p.rot, local, w);
        for (int k = 0; k < 3; ++k)
            p.pos[k] += w[k];
        return;
    }
    if (kind != ItemKind::Magazine && kind != ItemKind::Shell)
        return;
    const ReloadType rt = slot >= 0 && slot < 3 ? s_in.reload[slot] : ReloadType::Magazine;
    float local[3] = { 0.0f, 0.025f, -0.01f };
    if (kind == ItemKind::Shell)
    {
        local[1] = 0.03f;
        local[2] = -0.075f;
    }
    else if (rt == ReloadType::StripperBolt || rt == ReloadType::EnBloc)
    {
        local[1] = 0.035f;
        local[2] = -0.065f;
    }
    else if (rt == ReloadType::Revolver)
    {
        local[1] = 0.02f;
        local[2] = -0.07f;
    }
    float w[3];
    RotateByQuat(p.rot, local, w);
    for (int k = 0; k < 3; ++k)
        p.pos[k] += w[k];
}

int MagazineBone(const XModel *m)
{
    // (a revolver: its speedloader, not the cylinder's crane)
    for (int b = 0; m && b < m->numBones; ++b)
        if (!strcmp(BoneName(m, b), "tag_speedloader"))
            return b;
    static const char *const kNames[] = { "j_mag", "j_mag1", "j_magazine", "tag_clip", "j_clip", "tag_mag", "j_ammo" };
    for (const char *n : kNames)
        for (int b = 0; m && b < m->numBones; ++b)
            if (!strcmp(BoneName(m, b), n))
                return b;
    return -1;
}

// a magazine's own size, from its vertices in the gun's model (they're kept as the model rests): its base's middle and
// its top's middle (the lowest and highest sixth of it), in the model's inches; measured once a model
struct MagShape
{
    bool ok = false;
    float base[3], top[3];
};
std::map<const XModel *, MagShape> s_magShapes;
const MagShape &MeasureMag(const XModel *xm, int mb)
{
    auto f = s_magShapes.find(xm);
    if (f != s_magShapes.end())
        return f->second;
    {
        // (testing: the model's bones that carry vertices, and their parents)
        std::map<int, int> per;
        XSurface *sf0 = nullptr;
        const int ns = XModelGetSurfaces(xm, &sf0, 0);
        for (int si = 0; sf0 && si < ns; ++si)
            for (int li = 0; sf0[si].vertList && li < sf0[si].vertListCount; ++li)
                per[sf0[si].vertList[li].boneOffset >> 6] += sf0[si].vertList[li].vertCount;
        std::string line;
        for (auto &kv : per)
        {
            const int b = kv.first;
            const int par = b < xm->numRootBones || b >= xm->numBones ? -1 : b - xm->parentList[b - xm->numRootBones];
            char t[96];
            snprintf(t, sizeof(t), " %s(%d)<%s", BoneName(xm, b), kv.second, par >= 0 ? BoneName(xm, par) : "-");
            line += t;
        }
        Com_Printf(8, "[vr] %s's skinned bones:%s\n", (const char *)xm->name, line.c_str());
    }
    MagShape &ms = s_magShapes[xm];
    std::vector<std::array<float, 3>> pts;
    XSurface *surfs = nullptr;
    const int n = XModelGetSurfaces(xm, &surfs, 0);
    for (int si = 0; surfs && si < n; ++si)
    {
        const XSurface &sf = surfs[si];
        const GfxPackedVertex *vx = sf.verts0;
        const XRigidVertList *vl = sf.vertList;
        if (!vx || !vl)
            continue;
        for (int li = 0; li < sf.vertListCount; ++li)
        {
            const int b = vl[li].boneOffset >> 6;
            bool under = false;
            for (int a = b; a >= 0 && a < xm->numBones && !under;
                 a = a < xm->numRootBones ? -1 : a - xm->parentList[a - xm->numRootBones])
                under = a == mb;
            for (int k = 0; k < vl[li].vertCount; ++k, ++vx)
                if (under)
                    pts.push_back({ vx->xyz[0], vx->xyz[1], vx->xyz[2] });
        }
    }
    if (pts.size() < 8)
        return ms;
    float lo = 1e9f, hi = -1e9f;
    for (const auto &q : pts)
    {
        lo = std::min(lo, q[2]);
        hi = std::max(hi, q[2]);
    }
    const float len = hi - lo;
    if (len < 1.0f || len > 30.0f) // (not a magazine's size, in inches)
        return ms;
    float b[3] = {}, t[3] = {};
    int nb = 0, nt = 0;
    for (const auto &q : pts)
    {
        if (q[2] < lo + len / 6.0f)
        {
            for (int k = 0; k < 3; ++k)
                b[k] += q[k];
            ++nb;
        }
        else if (q[2] > hi - len / 6.0f)
        {
            for (int k = 0; k < 3; ++k)
                t[k] += q[k];
            ++nt;
        }
    }
    if (!nb || !nt)
        return ms;
    for (int k = 0; k < 3; ++k)
    {
        ms.base[k] = b[k] / nb;
        ms.top[k] = t[k] / nt;
    }
    ms.ok = true;
    {
        const DObjAnimMat *bp = XModelGetBasePose(xm);
        Com_Printf(8, "[vr] %s's magazine: %.1f in long, base %.1f %.1f %.1f, top %.1f %.1f %.1f, its bone at %.1f %.1f %.1f\n",
                   (const char *)xm->name, len, ms.base[0], ms.base[1], ms.base[2], ms.top[0], ms.top[1], ms.top[2],
                   bp[mb].trans[0], bp[mb].trans[1], bp[mb].trans[2]);
    }
    return ms;
}

// where a gun's magazine goes into it, in its model (inches): its magazine's middle along where it rises into the gun,
// low for one that sits inside the grip (all of it is in), higher for one standing below the receiver ahead of the
// grip (the gun's origin is at the grip: a magazine more than a couple of inches ahead of it isn't in the handle)
bool MagOpening(const XModel *xm, float out[3])
{
    const int mb = xm ? MagazineBone(xm) : -1;
    if (mb < 0 || !strcmp(BoneName(xm, mb), "tag_speedloader"))
        return false;
    const MagShape &ms = MeasureMag(xm, mb);
    if (!ms.ok)
        return false;
    const bool handle = fabsf(ms.top[0]) < 2.5f;
    const float t = handle ? 0.85f : 0.4f;
    for (int k = 0; k < 3; ++k)
        out[k] = ms.top[k] + (ms.base[k] - ms.top[k]) * t;
    Com_Printf(8, "[vr] %s's magazine goes in at %.1f %.1f %.1f (%s)\n", (const char *)xm->name, out[0], out[1], out[2],
               handle ? "in the grip" : "ahead of the grip");
    return true;
}

bool GameGunTag(float tagPos[3], float tagAxes[3][3], bool palmToGrip);
// a break-action's chambers: the two mouths on its barrels' rear face (over and under, or side by side), in its barrel
// bone's own frame (inches), measured once a model from the vertices the barrels move with
struct Chambers
{
    bool ok = false;
    float at[2][3];
};
const Chambers &MeasureChambers(const XModel *xm, int bolt)
{
    static std::map<const XModel *, Chambers> s_c;
    auto f = s_c.find(xm);
    if (f != s_c.end())
        return f->second;
    Chambers &c = s_c[xm];
    std::vector<std::array<float, 3>> pts;
    XSurface *surfs = nullptr;
    const int n = XModelGetSurfaces(xm, &surfs, 0);
    for (int si = 0; surfs && si < n; ++si)
    {
        const XSurface &sf = surfs[si];
        const GfxPackedVertex *vx = sf.verts0;
        const XRigidVertList *vl = sf.vertList;
        if (!vx || !vl)
            continue;
        for (int li = 0; li < sf.vertListCount; ++li)
        {
            const int b = vl[li].boneOffset >> 6;
            bool under = false;
            for (int a = b; a >= 0 && a < xm->numBones && !under;
                 a = a < xm->numRootBones ? -1 : a - xm->parentList[a - xm->numRootBones])
                under = a == bolt;
            for (int k = 0; k < vl[li].vertCount; ++k, ++vx)
                if (under)
                    pts.push_back({ vx->xyz[0], vx->xyz[1], vx->xyz[2] });
        }
    }
    if (pts.size() < 16)
        return c;
    float minx = 1e9f;
    for (const auto &q : pts)
        minx = std::min(minx, q[0]);
    // the rear face (the last half inch), above the hinge (the forend under it is lower): its two bores' middles
    std::vector<std::array<float, 3>> face;
    for (const auto &q : pts)
        if (q[0] < minx + 0.5f)
            face.push_back(q);
    float lo[3] = { 1e9f, 1e9f, 1e9f }, hi[3] = { -1e9f, -1e9f, -1e9f };
    for (const auto &q : face)
        for (int k = 0; k < 3; ++k)
        {
            lo[k] = std::min(lo[k], q[k]);
            hi[k] = std::max(hi[k], q[k]);
        }
    // over and under (taller than wide) or side by side: the two halves' middles along the longer way
    const int split = hi[2] - lo[2] >= hi[1] - lo[1] ? 2 : 1;
    const float mid = (lo[split] + hi[split]) * 0.5f;
    float sum[2][3] = {};
    int cnt[2] = {};
    for (const auto &q : face)
    {
        const int i = q[split] >= mid ? 0 : 1;
        for (int k = 0; k < 3; ++k)
            sum[i][k] += q[k];
        ++cnt[i];
    }
    if (!cnt[0] || !cnt[1])
        return c;
    const DObjAnimMat *bp = XModelGetBasePose(xm);
    float R[3][3];
    UnitQuatToAxis(bp[bolt].quat, R);
    for (int i = 0; i < 2; ++i)
    {
        float m[3];
        for (int k = 0; k < 3; ++k)
            m[k] = sum[i][k] / cnt[i] - bp[bolt].trans[k];
        for (int r = 0; r < 3; ++r)
            c.at[i][r] = m[0] * R[r][0] + m[1] * R[r][1] + m[2] * R[r][2];
    }
    c.ok = true;
    Com_Printf(8, "[vr] %s's chambers: %.1f %.1f %.1f and %.1f %.1f %.1f from its barrels' hinge\n", (const char *)xm->name,
               c.at[0][0], c.at[0][1], c.at[0][2], c.at[1][0], c.at[1][1], c.at[1][2]);
    return c;
}

// a break-action's chambers' mouths, between the two, in its model as it rests (shut; inches)
bool ChamberRest(const XModel *xm, float out[3])
{
    int bolt = -1;
    for (int b = 0; xm && b < xm->numBones && b < 160 && bolt < 0; ++b)
        if (!strcmp(BoneName(xm, b), "j_bolt"))
            bolt = b;
    if (bolt < 0)
        return false;
    const Chambers &c = MeasureChambers(xm, bolt);
    if (!c.ok)
        return false;
    const DObjAnimMat *bp = XModelGetBasePose(xm);
    float R[3][3];
    UnitQuatToAxis(bp[bolt].quat, R);
    for (int k = 0; k < 3; ++k)
        out[k] = bp[bolt].trans[k];
    for (int r = 0; r < 3; ++r)
    {
        const float l = (c.at[0][r] + c.at[1][r]) * 0.5f;
        for (int k = 0; k < 3; ++k)
            out[k] += l * R[r][k];
    }
    return true;
}

// the open break-action in use (the game's own gun, in the right hand): its chambers' mouths in the world and the way
// into them (along the barrels), as the barrels are swung now
bool ChamberMouths(float mouth[2][3], float into[3])
{
    if (s_gameModelHand != 1)
        return false;
    const HandView &g = s_out.hands[1];
    if (g.item < 0 || g.kind != ItemKind::Gun || !g.open || g.data < 0 || g.data >= 3 ||
        s_in.reload[g.data] != ReloadType::BreakAction)
        return false;
    const int w = s_slotWeapon[g.data];
    const WeaponDef *d = w > 0 ? BG_GetWeaponDef((unsigned)w) : nullptr;
    const XModel *xm = d && d->gunXModel ? (const XModel *)d->gunXModel[0] : nullptr;
    int bolt = -1;
    for (int b = 0; xm && b < xm->numBones && b < 160 && bolt < 0; ++b)
        if (!strcmp(BoneName(xm, b), "j_bolt"))
            bolt = b;
    if (bolt < 0)
        return false;
    const Chambers &c = MeasureChambers(xm, bolt);
    float tagPos[3], tagAx[3][3], bp[3], br[3][3];
    if (!c.ok || !GameGunTag(tagPos, tagAx, true) || !ViewModelBoneInTag("j_bolt", bp, br))
        return false;
    auto toWorld = [&](const float t[3], float o[3]) {
        for (int k = 0; k < 3; ++k)
            o[k] = tagPos[k] + t[0] * tagAx[0][k] + t[1] * tagAx[1][k] + t[2] * tagAx[2][k];
    };
    for (int i = 0; i < 2; ++i)
    {
        float t[3];
        for (int k = 0; k < 3; ++k)
            t[k] = bp[k] + c.at[i][0] * br[0][k] + c.at[i][1] * br[1][k] + c.at[i][2] * br[2][k];
        toWorld(t, mouth[i]);
    }
    for (int k = 0; k < 3; ++k)
        into[k] = br[0][0] * tagAx[0][k] + br[0][1] * tagAx[1][k] + br[0][2] * tagAx[2][k];
    return Vec3Normalize(into) > 0.5f;
}

// magazines lying in the world or flying to a hand: the gun's own magazine (its model with all but the magazine
// hidden), as held ones are, not a stack of rounds (Kino's guns have no magazine models of their own)
constexpr unsigned kDroppedMagHandle[4] = { 1525, 1524, 1523, 1522 };
struct DroppedMag
{
    int prop = -1, weapon = 0;
    cpose_t pose;
};
DroppedMag s_droppedMag[4];
void AddDroppedMags(int localClientNum)
{
    bool keep[4] = {};
    int used = 0;
    for (auto &kv : s_props)
    {
        const Prop &p = kv.second;
        if (p.kind != ItemKind::Magazine || used >= 4 || p.data < 0 || p.data >= 3)
            continue;
        const int w = s_slotWeapon[p.data];
        const WeaponDef *d = w > 0 ? BG_GetWeaponDef((unsigned)w) : nullptr;
        if (d && d->worldClipModel)
            continue; // (its own model: drawn as is)
        const XModel *xm = d && d->gunXModel ? (const XModel *)d->gunXModel[0] : nullptr;
        const int mb = xm ? MagazineBone(xm) : -1;
        if (mb < 0 || !strcmp(BoneName(xm, mb), "tag_speedloader"))
            continue;
        int k = -1;
        for (int i = 0; i < 4 && k < 0; ++i)
            if (s_droppedMag[i].prop == kv.first)
                k = i;
        for (int i = 0; i < 4 && k < 0; ++i)
            if (!keep[i] && (s_droppedMag[i].prop < 0 || !s_props.count(s_droppedMag[i].prop)))
                k = i;
        if (k < 0)
            continue;
        keep[k] = true;
        ++used;
        DroppedMag &dm = s_droppedMag[k];
        DObj *obj = Com_GetClientDObj(kDroppedMagHandle[k], localClientNum);
        if (dm.prop != kv.first || dm.weapon != w || !obj)
        {
            if (obj)
                Com_SafeClientDObjFree(kDroppedMagHandle[k], localClientNum);
            DObjModel_s m = {};
            m.model = (XModel *)xm;
            obj = Com_ClientDObjCreate(&m, 1, nullptr, kDroppedMagHandle[k], localClientNum);
            if (!obj)
            {
                dm.prop = -1;
                continue;
            }
            dm.prop = kv.first;
            dm.weapon = w;
            memset(&dm.pose, 0, sizeof(dm.pose));
            dm.pose.eType = 21;
            dm.pose.localClientNum = (unsigned char)localClientNum;
            unsigned bits[5] = {};
            for (int b = 0; b < xm->numBones && b < 160; ++b)
            {
                bool under = false;
                for (int a = b; a >= 0 && !under; a = a < xm->numRootBones ? -1 : a - xm->parentList[a - xm->numRootBones])
                    under = a == mb;
                if (!under)
                    bits[b >> 5] |= 0x80000000u >> (b & 31);
            }
            DObjSetHidePartBits(obj, bits);
        }
        // the magazine's middle where the prop is, the prop's axes the gun's
        float axis[3][3];
        UnitQuatToAxis(p.quat, axis);
        const MagShape &ms = MeasureMag(xm, mb);
        const DObjAnimMat *base = XModelGetBasePose(xm);
        float mid[3];
        for (int c = 0; c < 3; ++c)
            mid[c] = ms.ok ? (ms.top[c] + ms.base[c]) * 0.5f : base[mb].trans[c];
        for (int c = 0; c < 3; ++c)
            dm.pose.origin[c] = p.pos[c] - (mid[0] * axis[0][c] + mid[1] * axis[1][c] + mid[2] * axis[2][c]);
        AxisToAngles(axis, dm.pose.angles);
        DObjLock(obj);
        DObjClearSkel(obj);
        DObjUnlock(obj);
        {
            int all[5] = { -1, -1, -1, -1, -1 };
            DObjAnimMat *mats = CG_DObjCalcPose(&dm.pose, obj, all);
            const float none[3] = { 0.0f, 0.0f, 0.0f };
            WriteRestSkeleton(xm, dm.pose, mats, -1, none);
        }
        float lighting[3] = { p.pos[0], p.pos[1], p.pos[2] + 4.0f };
        R_AddDObjToScene(obj, &dm.pose, kDroppedMagHandle[k], 0x400004u, lighting, 0.0f, 0.0f, 0.0f, 0.0f, -1, -1, nullptr,
                         nullptr, 0.0f, 1.0f);
        s_droppedDrawn.insert(kv.first);
    }
    for (int i = 0; i < 4; ++i)
        if (!keep[i] && s_droppedMag[i].prop >= 0)
        {
            if (Com_GetClientDObj(kDroppedMagHandle[i], localClientNum))
                Com_SafeClientDObjFree(kDroppedMagHandle[i], localClientNum);
            s_droppedMag[i].prop = -1;
        }
}

void AddHeldMags(int localClientNum)
{
    for (int h = 0; h < 2; ++h)
    {
        HeldMag &hm = s_heldMag[h];
        hm.drawn = false;
        const HandView &v = s_out.hands[h];
        int w = 0;
        if (s_have && v.item >= 0 && v.kind == ItemKind::Magazine && v.data >= 0 && v.data < 3)
            w = s_slotWeapon[v.data];
        const WeaponDef *d = w > 0 ? BG_GetWeaponDef((unsigned)w) : nullptr;
        const XModel *xm = d && d->gunXModel ? (const XModel *)d->gunXModel[0] : nullptr;
        const int mb = xm ? MagazineBone(xm) : -1;
        DObj *obj = Com_GetClientDObj(kMagHandle[h], localClientNum);
        if (mb < 0)
        {
            if (obj)
                Com_SafeClientDObjFree(kMagHandle[h], localClientNum);
            hm.weapon = 0;
            continue;
        }
        if (hm.weapon != w || !obj)
        {
            if (obj)
                Com_SafeClientDObjFree(kMagHandle[h], localClientNum);
            DObjModel_s m = {};
            m.model = (XModel *)xm;
            obj = Com_ClientDObjCreate(&m, 1, nullptr, kMagHandle[h], localClientNum);
            if (!obj)
            {
                hm.weapon = 0;
                continue;
            }
            hm.weapon = w;
            hm.magBone = mb;
            memset(&hm.pose, 0, sizeof(hm.pose));
            hm.pose.eType = 21;
            hm.pose.localClientNum = (unsigned char)localClientNum;
            // every bone hidden but the magazine's and those under it (a speedloader: its rounds too)
            int mb2 = -1;
            if (!strcmp(BoneName(xm, mb), "tag_speedloader"))
                for (int b = 0; b < xm->numBones && b < 160; ++b)
                    if (!strcmp(BoneName(xm, b), "tag_bullets"))
                        mb2 = b;
            unsigned bits[5] = {};
            for (int b = 0; b < xm->numBones && b < 160; ++b)
            {
                bool under = false;
                for (int a = b; a >= 0 && !under; a = a < xm->numRootBones ? -1 : a - xm->parentList[a - xm->numRootBones])
                    under = a == mb || a == mb2;
                if (!under)
                    bits[b >> 5] |= 0x80000000u >> (b & 31);
            }
            DObjSetHidePartBits(obj, bits);
            Com_Printf(8, "[vr] hand %d magazine: %s's (bone %s)\n", h, (const char *)xm->name, BoneName(xm, mb));
        }
        // the magazine's bone (its top) where the hand holds it, the gun's axes the hand's
        const DObjAnimMat *base = XModelGetBasePose(xm);
        float hand[3], axis[3][3];
        Pose held = v.pose;
        HeldInHand(ItemKind::Magazine, v.data, held);
        ToWorld(held.pos, hand);
        RotToWorldAxes(v.pose.rot, axis);
        const ReloadType mrt = v.data >= 0 && v.data < 3 ? s_in.reload[v.data] : ReloadType::Magazine;
        static const dvar_s *s_magPalm;
        if (!s_magPalm)
            s_magPalm = _Dvar_RegisterBool("vr_magPalm", 1, 1u, "VR: a box magazine held base in the palm (0: hanging through the fist)");
        static const MagShape kNone{};
        const MagShape &ms = mrt == ReloadType::Magazine && s_magPalm->current.enabled ? MeasureMag(xm, mb) : kNone;
        if (ms.ok)
        {
            // a box magazine as it's held to go in: its base in the palm, the rest of it standing up out of the top
            // of the fist and leaning a little forward, its rounds facing ahead (the index finger along its front)
            float palm[3], upW[3], aheadW[3];
            {
                const float lp[3] = { 0.0f, -0.02f, 0.0f };
                float w[3], q[3];
                RotateByQuat(v.pose.rot, lp, w);
                for (int k = 0; k < 3; ++k)
                    q[k] = v.pose.pos[k] + w[k];
                ToWorld(q, palm);
                const float up[3] = { 0.0f, 0.966f, -0.259f }; // (15 degrees ahead of the fist's top)
                for (int k = 0; k < 3; ++k)
                    q[k] = v.pose.pos[k];
                float a[3], wu[3];
                RotateByQuat(v.pose.rot, up, wu);
                for (int k = 0; k < 3; ++k)
                    a[k] = q[k] + wu[k];
                float h0[3], h1[3];
                ToWorld(q, h0);
                ToWorld(a, h1);
                for (int k = 0; k < 3; ++k)
                    upW[k] = h1[k] - h0[k];
                Vec3Normalize(upW);
                (void)aheadW;
            }
            // the magazine's own base-to-top in the world as the hand's axes hold it, turned onto that
            float m[3], magW[3];
            for (int k = 0; k < 3; ++k)
                m[k] = ms.top[k] - ms.base[k];
            for (int k = 0; k < 3; ++k)
                magW[k] = m[0] * axis[0][k] + m[1] * axis[1][k] + m[2] * axis[2][k];
            Vec3Normalize(magW);
            float ax[3];
            Vec3Cross(magW, upW, ax);
            const float sn = Vec3Length(ax), cs = Vec3Dot(magW, upW);
            if (sn > 1e-4f)
            {
                for (int k = 0; k < 3; ++k)
                    ax[k] /= sn;
                const float ang = atan2f(sn, cs);
                // (Rodrigues: each axis turned about ax by ang)
                for (int i = 0; i < 3; ++i)
                {
                    float c[3], r[3];
                    Vec3Cross(ax, axis[i], c);
                    const float d = Vec3Dot(ax, axis[i]);
                    for (int k = 0; k < 3; ++k)
                        r[k] = axis[i][k] * cosf(ang) + c[k] * sinf(ang) + ax[k] * d * (1.0f - cosf(ang));
                    memcpy(axis[i], r, sizeof(r));
                }
            }
            for (int k = 0; k < 3; ++k)
                hm.pose.origin[k] = palm[k] - (ms.base[0] * axis[0][k] + ms.base[1] * axis[1][k] +
                                               ms.base[2] * axis[2][k]);
        }
        else
            for (int k = 0; k < 3; ++k)
                hm.pose.origin[k] = hand[k] - (base[mb].trans[0] * axis[0][k] + base[mb].trans[1] * axis[1][k] +
                                               base[mb].trans[2] * axis[2][k]);
        if (GunLogDvarOn())
        {
            static unsigned s_magLogAt;
            if (Sys_Milliseconds() - s_magLogAt > 1000)
            {
                s_magLogAt = Sys_Milliseconds();
                Com_Printf(8, "[vr] held magazine at %.1f %.1f %.1f (hand %.1f %.1f %.1f), up %.2f %.2f %.2f\n",
                           hm.pose.origin[0], hm.pose.origin[1], hm.pose.origin[2], hand[0], hand[1], hand[2],
                           axis[2][0], axis[2][1], axis[2][2]);
            }
        }
        AxisToAngles(axis, hm.pose.angles);
        DObjLock(obj);
        DObjClearSkel(obj);
        DObjUnlock(obj);
        {
            int all[5] = { -1, -1, -1, -1, -1 };
            DObjAnimMat *mats = CG_DObjCalcPose(&hm.pose, obj, all);
            const float none[3] = { 0.0f, 0.0f, 0.0f };
            WriteRestSkeleton(xm, hm.pose, mats, -1, none);
        }
        R_AddDObjToScene(obj, &hm.pose, kMagHandle[h], 0x400004u, hand, 0.0f, 0.0f, 0.0f, 0.0f, -1, -1, nullptr, nullptr,
                         0.0f, 1.0f);
        hm.drawn = true;
    }
}

// a magazine carried at a hip: the gun's own magazine part (its model with every other part hidden) at the gun's true
// size, standing upright as it rides in a pouch, its rounds facing ahead (the one the hand takes is this one)
constexpr unsigned kHipMagHandle[2] = { 1521, 1520 };
struct HipMagObj
{
    int weapon = 0, magBone = -1;
    cpose_t pose;
    bool used = false;
};
HipMagObj s_hipMag[2];

bool DrawHipMag(int side, int slot, const Pose &zp)
{
    if (side < 0 || side > 1 || slot < 0 || slot > 2)
        return false;
    const int localClientNum = s_lc;
    const int w = s_slotWeapon[slot];
    const WeaponDef *d = w > 0 ? BG_GetWeaponDef((unsigned)w) : nullptr;
    const XModel *xm = d && d->gunXModel ? (const XModel *)d->gunXModel[0] : nullptr;
    const int mb = xm ? MagazineBone(xm) : -1;
    if (mb < 0)
        return false;
    HipMagObj &hm = s_hipMag[side];
    DObj *obj = Com_GetClientDObj(kHipMagHandle[side], localClientNum);
    if (hm.weapon != w || !obj)
    {
        if (obj)
            Com_SafeClientDObjFree(kHipMagHandle[side], localClientNum);
        DObjModel_s m = {};
        m.model = (XModel *)xm;
        obj = Com_ClientDObjCreate(&m, 1, nullptr, kHipMagHandle[side], localClientNum);
        if (!obj)
        {
            hm.weapon = 0;
            return false;
        }
        hm.weapon = w;
        hm.magBone = mb;
        memset(&hm.pose, 0, sizeof(hm.pose));
        hm.pose.eType = 21;
        hm.pose.localClientNum = (unsigned char)localClientNum;
        int mb2 = -1;
        if (!strcmp(BoneName(xm, mb), "tag_speedloader"))
            for (int b = 0; b < xm->numBones && b < 160; ++b)
                if (!strcmp(BoneName(xm, b), "tag_bullets"))
                    mb2 = b;
        unsigned bits[5] = {};
        for (int b = 0; b < xm->numBones && b < 160; ++b)
        {
            bool under = false;
            for (int a = b; a >= 0 && !under; a = a < xm->numRootBones ? -1 : a - xm->parentList[a - xm->numRootBones])
                under = a == mb || a == mb2;
            if (!under)
                bits[b >> 5] |= 0x80000000u >> (b & 31);
        }
        DObjSetHidePartBits(obj, bits);
        Com_Printf(8, "[vr] hip %d magazine: %s's (bone %s)\n", side, (const char *)xm->name, BoneName(xm, mb));
    }
    // the gun's axes the body's (upright, ahead): its magazine stands as it hangs under the gun, base down
    float axis[3][3], hip[3];
    RotToWorldAxes(zp.rot, axis);
    ToWorld(zp.pos, hip);
    const MagShape &ms = MeasureMag(xm, mb);
    const DObjAnimMat *base = XModelGetBasePose(xm);
    // (its middle at the hip: half in the pouch; without a measured shape, its top an inch and a half above)
    float anchor[3];
    for (int k = 0; k < 3; ++k)
        anchor[k] = ms.ok ? 0.5f * (ms.base[k] + ms.top[k]) : base[mb].trans[k] - (k == 2 ? 1.5f : 0.0f);
    for (int k = 0; k < 3; ++k)
        hm.pose.origin[k] = hip[k] - (anchor[0] * axis[0][k] + anchor[1] * axis[1][k] + anchor[2] * axis[2][k]);
    AxisToAngles(axis, hm.pose.angles);
    DObjLock(obj);
    DObjClearSkel(obj);
    DObjUnlock(obj);
    {
        int all[5] = { -1, -1, -1, -1, -1 };
        DObjAnimMat *mats = CG_DObjCalcPose(&hm.pose, obj, all);
        const float none[3] = { 0.0f, 0.0f, 0.0f };
        WriteRestSkeleton(xm, hm.pose, mats, -1, none);
    }
    R_AddDObjToScene(obj, &hm.pose, kHipMagHandle[side], 0x400004u, hip, 0.0f, 0.0f, 0.0f, 0.0f, -1, -1, nullptr, nullptr,
                     0.0f, 1.0f);
    hm.used = true;
    return true;
}

// (after the draw list: a hip's magazine not drawn this frame let go)
void HipMagsEndFrame()
{
    for (int side = 0; side < 2; ++side)
    {
        if (!s_hipMag[side].used && s_hipMag[side].weapon)
        {
            if (Com_GetClientDObj(kHipMagHandle[side], s_lc))
                Com_SafeClientDObjFree(kHipMagHandle[side], s_lc);
            s_hipMag[side].weapon = 0;
        }
        s_hipMag[side].used = false;
    }
}

void AddHandGuns(int localClientNum)
{
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    playerState_s *ps = &cg->predictedPlayerState;
    for (int h = 0; h < 2; ++h)
    {
        HandGun &g = s_handGun[h];
        g.drawn = false;
        const HandView &v = s_out.hands[h];
        int w = 0, slot = 0;
        if (s_have && v.item >= 0 && v.kind == ItemKind::Gun && v.data >= 0 && v.data < 3 &&
            !(h == 1 && h == s_gameModelHand))
        {
            slot = v.data;
            w = v.dwLeft ? s_slotLeftWeapon[slot] : s_slotWeapon[slot];
        }
        const WeaponDef *d = w > 0 ? BG_GetWeaponDef((unsigned)w) : nullptr;
        // its model and options are the ones the player holds it with (a dual-wield left gun: its weapon's)
        PlayerHeldWeapon *held = d ? BG_GetHeldWeapon(ps, (unsigned)(v.dwLeft ? s_slotWeapon[slot] : w)) : nullptr;
        const unsigned char model = held ? held->model : 0;
        const XModel *xm = d && d->gunXModel ? (const XModel *)d->gunXModel[model < 16 ? model : 0] : nullptr;
        if (!xm)
        {
            if (g.weapon)
                FreeHandGun(localClientNum, h);
            continue;
        }
        DObj *obj = Com_GetClientDObj(kHandGunHandle[h], localClientNum);
        if (g.weapon != w || g.model != model || !obj)
        {
            FreeHandGun(localClientNum, h);
            DObjModel_s m = {};
            m.model = (XModel *)xm;
            obj = Com_ClientDObjCreate(&m, 1, nullptr, kHandGunHandle[h], localClientNum);
            if (!obj)
                continue;
            g.weapon = w;
            g.model = model;
            memset(&g.pose, 0, sizeof(g.pose));
            g.pose.eType = 21;
            g.pose.localClientNum = (unsigned char)localClientNum;
            // the parts the weapon hides (attachments it doesn't have)
            const WeaponVariantDef *vd = BG_GetWeaponVariantDef((unsigned)w);
            unsigned bits[5] = {};
            const int hidden = HideWeaponParts(obj, vd, bits);
            DObjSetHidePartBits(obj, bits);
            memcpy(g.hideBase, bits, sizeof(bits));
            g.magHidden = false;
            g.shells = -1;
            Com_Printf(8, "[vr] hand %d gun: %s (%s), %d parts hidden\n", h, vd ? (const char *)vd->szInternalName : "?",
                       (const char *)xm->name, hidden);
            // (testing, vr_gunLog: its bones, where they rest, once per model)
            static std::set<std::string> s_dumped;
            if (GunLogDvarOn() && s_dumped.insert((const char *)xm->name).second)
            {
                const DObjAnimMat *bp = XModelGetBasePose(xm);
                for (int b = 0; b < xm->numBones && b < 160; ++b)
                {
                    const int par = b < xm->numRootBones ? -1 : b - xm->parentList[b - xm->numRootBones];
                    Com_Printf(8, "[vr] bone %s %d %s parent %s at %.2f %.2f %.2f\n", (const char *)xm->name, b,
                               BoneName(xm, b), par >= 0 ? BoneName(xm, par) : "-", bp[b].trans[0], bp[b].trans[1],
                               bp[b].trans[2]);
                }
            }
        }
        MeasureSlideHome(xm, w);
        // its magazine gone while it's out; a break-action's shells only for its live rounds
        const int shells = v.data >= 0 && v.data < 3 && s_in.reload[v.data] == ReloadType::BreakAction ? LoadedRounds(w) : -1;
        if (g.magHidden != !v.magIn || g.shells != shells)
        {
            unsigned bits[5];
            memcpy(bits, g.hideBase, sizeof(bits));
            if (shells >= 0)
                ShellBits(xm, 0, shells, bits);
            g.shells = shells;
            const int mb = MagazineBone(xm), mb2 = MagRoundsBone(xm, mb);
            if (!v.magIn && mb >= 0)
                for (int b = 0; b < xm->numBones && b < 160; ++b)
                {
                    bool under = false;
                    for (int a = b; a >= 0 && !under; a = a < xm->numRootBones ? -1 : a - xm->parentList[a - xm->numRootBones])
                        under = a == mb || a == mb2;
                    if (under)
                        bits[b >> 5] |= 0x80000000u >> (b & 31);
                }
            DObjSetHidePartBits(obj, bits);
            g.magHidden = !v.magIn;
        }
        // where the hand holds it: its grip in the palm as the game holds it (measured from the game's own arms: its
        // tag_weapon that far from the palm; a left hand's mirrored across), else its origin at the grip
        float axis[3][3];
        ToWorld(v.pose.pos, g.pose.origin);
        RotToWorldAxes(v.pose.rot, axis);
        AxisToAngles(axis, g.pose.angles);
        memcpy(g.axis, axis, sizeof(axis));
        if (const GameHold *gh = v.foreHeld ? nullptr : GameHoldFor(v.dwLeft ? s_slotLeftWeapon[slot] : w))
        {
            const float *o = GunOffsetDvar()->current.vector;
            const float palm[3] = { gh->palm[0], h == 0 ? -gh->palm[1] : gh->palm[1], gh->palm[2] };
            const float oo[3] = { o[0], h == 0 ? -o[1] : o[1], o[2] };
            for (int i = 0; i < 3; ++i)
                g.pose.origin[i] += (oo[0] - palm[0]) * axis[0][i] + (oo[1] - palm[1]) * axis[1][i] + (oo[2] - palm[2]) * axis[2][i];
        }
        DObjLock(obj);
        DObjClearSkel(obj);
        DObjUnlock(obj);
        g.view = v;
        g.slot = slot;
        const WeaponVariantDef *ovd = BG_GetWeaponVariantDef((unsigned)(v.dwLeft ? s_slotWeapon[slot] : w));
        const int textureOverride = held && ovd ? CG_SetupWeaponOptionsRender(localClientNum, nullptr, ovd, held->options,
                                                                             &g.pose.constantSet, nullptr)
                                                : -1;
        g.obj = obj;
        {
            int all[5] = { -1, -1, -1, -1, -1 };
            DObjAnimMat *mats = CG_DObjCalcPose(&g.pose, obj, all); // (as the arms': AddArms)
            // its skeleton written from its rest pose, the slide or bolt back as it's worked (drawn skinned)
            int bone = -1;
            float travel = 0.0f;
            GunSlide(obj, v, slot, true, &bone, &travel);
            const float moved[3] = { travel, 0.0f, 0.0f };
            int hb = -1;
            if (GunHinge(obj, v, slot, &hb, s_restHingeAngles))
                s_restHingeBone = hb;
            WriteRestSkeleton(xm, g.pose, mats, bone, moved);
            s_restHingeBone = -1;
        }
        float lighting[3] = { g.pose.origin[0], g.pose.origin[1], g.pose.origin[2] };
        R_AddDObjToScene(obj, &g.pose, kHandGunHandle[h], 0x400004u, lighting, 0.0f, 0.0f, 0.0f, 0.0f, -1, textureOverride,
                         &g.pose.constantSet, nullptr, 0.0f, 1.0f);
        g.drawn = true;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// the machines: a perk machine's or the Pack-a-Punch's button, pressed with a fingertip (an empty hand), or the
// Pack-a-Punch reached into and gripped. Each press is the player's "use" of that machine on the host (bo1_vruse,
// game_mp/player_use_mp.cpp), so the game's own rules decide, the same for VR and flatscreen players.

void ScanMachines(int localClientNum)
{
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    const snapshot_s *snap = cg->snap;
    cgs_t *cgs = CG_GetLocalClientStaticGlobals(localClientNum);
    if (!snap || !cgs)
        return;
    std::vector<Machine> found;
    for (int i = 0; i < snap->numEntities; ++i)
    {
        const entityState_s &es = snap->entities[i];
        if ((int)es.eType != 6 || es.index.brushmodel <= 0 || es.index.brushmodel >= 512)
            continue;
        const XModel *m = cgs->gameModels[es.index.brushmodel];
        const char *name = m && m->name ? (const char *)m->name : "";
        if (strncmp(name, "zombie_vending_", 15))
            continue;
        const centity_s *cent = CG_GetEntity(localClientNum, (unsigned)es.number);
        Machine mc;
        mc.ent = es.number;
        mc.pap = strstr(name, "packapunch") != nullptr;
        // the button: on the face of the machine nearest the player (its front: the back is against a wall), at
        // chest height, a little proud of the face
        float axis[3][3];
        AnglesToAxis(cent->pose.angles, axis);
        const float *o = cent->pose.origin;
        float mins[3], maxs[3];
        XModelGetBounds(m, mins, maxs);
        if (!(mins[0] < maxs[0] && mins[1] < maxs[1]))
            continue; // (not a machine: no size)
        mc.name = name;
        const float *eye = s_viewOrg;
        float best = 1e30f;
        for (int a = 0; a < 2; ++a)
            for (int sgn = -1; sgn <= 1; sgn += 2)
            {
                const float ext = sgn > 0 ? maxs[a] : mins[a];
                float c[3];
                for (int k = 0; k < 3; ++k)
                    c[k] = o[k] + axis[a][k] * (ext + sgn * 1.0f);
                c[2] = o[2] + (mc.pap ? 38.0f : 44.0f);
                // a face against a wall has no room in front of it: the open face (traced 30 in out) wins, then the
                // one nearest the player
                float far_[3] = { c[0] + axis[a][0] * sgn * 30.0f, c[1] + axis[a][1] * sgn * 30.0f, c[2] };
                trace_t tr;
                CG_LocationalTrace(&tr, c, far_, es.number, 1, false, nullptr);
                const float dx = c[0] - eye[0], dy = c[1] - eye[1];
                const float d2 = dx * dx + dy * dy + (tr.fraction < 0.9f ? 1e9f : 0.0f);
                if (d2 < best)
                {
                    best = d2;
                    memcpy(mc.button, c, sizeof(c));
                }
            }
        for (const Machine &old : s_machines)
            if (old.ent == mc.ent)
            {
                mc.glow = old.glow;
                mc.lastPress = old.lastPress;
                mc.armed = old.armed;
            }
        found.push_back(mc);
    }
    // a machine gone (out of the snapshot): its glow too
    for (const Machine &old : s_machines)
    {
        bool still = false;
        for (const Machine &f : found)
            still |= f.ent == old.ent;
        if (!still && old.glow)
            FX_ThroughWithEffect(localClientNum, old.glow, true);
    }
    s_machines.swap(found);
}

void MachineButtons(int localClientNum)
{
    static int s_frame;
    if (s_frame++ % 15 == 0)
        ScanMachines(localClientNum);
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    static const FxEffectDef *s_glowFx;
    static bool s_tried;
    if (!s_tried)
    {
        s_tried = true;
        s_glowFx = FxNamed("misc/fx_theater_mode_camera_head_glow_white");
    }
    for (Machine &mc : s_machines)
    {
        // the nearest fingertip of an empty hand (a hand holding a gun can grip the Pack-a-Punch's: taking the gun)
        float nearest = 1e30f;
        bool gripPress = false;
        for (int h = 0; h < 2; ++h)
        {
            const HandView &v = s_out.hands[h];
            const bool empty = v.item < 0;
            if (!empty && !mc.pap)
                continue;
            const float tipLocal[3] = { 0.0f, 0.0f, empty ? -0.09f : 0.0f };
            float tip[3], w[3];
            const Pose &g = v.pose;
            RotateByQuat(g.rot, tipLocal, tip);
            for (int k = 0; k < 3; ++k)
                tip[k] += g.pos[k];
            ToWorld(tip, w);
            const float d[3] = { w[0] - mc.button[0], w[1] - mc.button[1], w[2] - mc.button[2] };
            const float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            nearest = std::min(nearest, dist);
            if (mc.pap && dist < 8.0f && s_in.hand[h].squeeze > 0.7f && empty)
                gripPress = true;
        }
        // the button glows while a hand is near it
        const bool isNear = nearest < 30.0f;
        if (isNear && !mc.glow && s_glowFx)
        {
            const float axis[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
            mc.glow = FX_PlayOrientedEffect(localClientNum, s_glowFx, cg->time, mc.button, axis);
        }
        else if (!isNear && mc.glow)
        {
            FX_ThroughWithEffect(localClientNum, mc.glow, true);
            mc.glow = 0;
        }
        if (nearest > 8.0f)
            mc.armed = true;
        if (mc.armed && (nearest < 3.5f || gripPress) && cg->time - mc.lastPress > 1200)
        {
            mc.armed = false;
            mc.lastPress = cg->time;
            char cmd[96];
            snprintf(cmd, sizeof(cmd), "bo1_vruse %.1f %.1f %.1f", mc.button[0], mc.button[1], mc.button[2]);
            CL_AddReliableCommand(localClientNum, cmd);
            for (int h = 0; h < 2; ++h)
                if (s_out.hands[h].item < 0)
                    s_out.haptic[h] = std::max(s_out.haptic[h], 0.6f);
            Com_Printf(8, "[vr] pressed the %s's button (entity %d)\n", mc.pap ? "Pack-a-Punch" : "perk machine", mc.ent);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// the arms: the game's own first-person arms model (the hands the player's weapons are held with), one copy for each
// hand not shown by the game's view model, showing that side's forearm and hand only, the wrist where the controller
// is (the left always: the view model's left arm is hidden in VR, cgame/cg_weapons.cpp; the right while the game's
// view model isn't in it)
struct ArmObj
{
    const XModel *model = nullptr;
    unsigned char wrist = 0, elbow = 0, knuckle = 0, otherRoot = 0, clavicle = 0, thumb = 0, tag = 0;
    float curl = 0.0f;                                     // (all the fingers alike: the preview's)
    float curlIndex = 0.0f, curlGrip = 0.0f, curlThumb = 0.0f; // each finger its own (the headset's)
    bool ok = false;
    const DObj *obj = nullptr; // (its object: how its bones' controllers know it)
    cpose_t pose;
};
ArmObj s_arm[2];
constexpr unsigned kArmHandle[2] = { 1533, 1532 };

const XModel *ArmsModel(int localClientNum)
{
    // the hands of the game's own view model (the player's character's), else the weapon's
    ViewModelInfo *vmi = CG_GetLocalClientViewModelInfo(localClientNum);
    const DObj *vm = vmi ? (const DObj *)vmi->viewModelDObj.get() : nullptr;
    if (vm && vm->models && vm->models[0])
        return vm->models[0];
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    const unsigned w = cg->predictedPlayerState.weapon;
    if (w)
    {
        weaponInfo_s *wi = CG_GetLocalClientWeaponInfo(localClientNum, (int)w);
        if (wi && wi->handModel)
            return wi->handModel;
        const WeaponDef *d = BG_GetWeaponDef(w);
        if (d && d->handXModel)
            return d->handXModel;
    }
    return nullptr;
}

} // namespace
int FindBone(const DObj *obj, const char *name);
int FindBoneAll(const DObj *obj, const char *name);
namespace
{
// a bone of one side (CoD rigs: j_wrist_le, j_index_ri_1 ...): "_le" / "_ri" at the end or followed by "_" (not
// inside a word: j_ringpalm_le is a left bone)
bool SideBone(const char *n, bool left)
{
    const char *tag = left ? "_le" : "_ri";
    for (const char *p = strstr(n, tag); p; p = strstr(p + 1, tag))
        if (p[3] == 0 || p[3] == '_')
            return true;
    return false;
}

const char *BoneName(const XModel *m, int b)
{
    return SL_ConvertToString(m->boneNames[b], SCRIPTINSTANCE_SERVER);
}

// a bone of one side's forearm or hand (CoD rigs: j_elbow_le, j_wrist_le, j_wristtwist_le, j_index_le_1 ...)
bool ForearmBone(const char *n, bool left)
{
    if (!SideBone(n, left))
        return false;
    return !strstr(n, "shoulder") && !strstr(n, "clavicle");
}

void FreeArm(int localClientNum, int h)
{
    if (s_arm[h].ok && Com_GetClientDObj(kArmHandle[h], localClientNum))
        Com_SafeClientDObjFree(kArmHandle[h], localClientNum);
    s_arm[h].ok = false;
    s_arm[h].model = nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------
// the headset's arms: ONE arms model (both arms, as the game's view model has them), standing at the head and turned
// with the body, each arm reaching its controller (two-bone IK: the shoulder and the elbow turned, the elbow bending
// down and out), each hand turned as its controller is and its fingers curled. (Two models, one per hand, each had to
// get rid of its other arm, and no way of doing that left nothing in view.) Each set bone is given the turn that
// takes it from where its parent leaves it to where it is wanted; how the engine reads a set bone's angles (in the
// model's axes or the bone's own) is vr_ikMode's, and each frame's miss (the wrist and the knuckles from where they
// were wanted) is logged.
const dvar_s *s_ikTestDvar;
struct IkSet
{
    int bone;
    float angles[3];
};
std::vector<IkSet> s_ikSets;
bool s_ikActive;
float s_ikWant[2][2][3]; // each hand's wanted wrist and middle knuckle, in the world
bool s_ikWanted[2];
// where each hand's thumb and index fingertips pinch (the world, after the arms are posed), and the way out of the hand
// through them (from the wrist): a round, a shell or a clip held there, clear of the fingers
float s_pinch[2][3], s_pinchDir[2][3];
bool s_pinchValid[2];
// what a hand holds between its fingertips rather than in its fist: a round, a shell, a stripper or en-bloc clip, a
// speedloader
bool PinchHeld(const HandView &v)
{
    if (v.item < 0)
        return false;
    if (v.kind == ItemKind::Shell)
        return true;
    if (v.kind != ItemKind::Magazine)
        return false;
    const ReloadType rt = v.data >= 0 && v.data < 3 ? s_in.reload[v.data] : ReloadType::Magazine;
    return rt == ReloadType::Revolver || rt == ReloadType::StripperBolt || rt == ReloadType::EnBloc;
}

const dvar_s *IkModeDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterInt("vr_ikMode", 4, 0, 4, 0,
                              "VR: how a set arm bone's angles are read: 0 a turn in the model's axes after its parent's, "
                              "1 a turn in the bone's own axes, 2 a turn in the model's axes from the rest pose, 3 the "
                              "bone's whole turn from its parent's (in the model's axes, in place of its own rest one), 4 the bone's "
                              "whole turn from its parent's in the parent's axes, in place of its rest one (as "
                              "xanim/dobj_skel.cpp works out a bone set with DObjSetLocalTag)");
    return d;
}

const dvar_s *FingerTrackDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_fingerTracking", true, 1u,
                               "VR: each finger posed as the runtime tracks it (hand tracking, or the controllers' own "
                               "finger sensing), where it does");
    return d;
}

const dvar_s *IkCurlAxisDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterInt("vr_ikCurlAxis", 2, 0, 2, 0, "VR: the finger joints' own axis they curl about (0 x, 1 y, 2 z)");
    return d;
}

const dvar_s *IkCurlSignDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_ikCurlSign", 1.0f, -1.0f, 1.0f, 0, "VR: the fingers' curl's direction (1 or -1)");
    return d;
}

const dvar_s *AimParallaxDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_aimFromEye", true, 0,
                               "VR: the shot aimed from the eye at what the gun's barrel points at (it lands where the "
                               "barrel points), not along the barrel's direction from the eye");
    return d;
}

const dvar_s *ForearmTwistDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_forearmTwist", 85.0f, 20.0f, 180.0f, 1u,
                                "VR: how far (degrees) a forearm twists on the upper arm either way; beyond, the elbow "
                                "swings round and the upper arm rolls");
    return d;
}

const dvar_s *WristLimitDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_wristLimit", true, 0,
                               "VR: the hands bend at the wrist only as far as a wrist does, their twist taken by the "
                               "forearm");
    return d;
}

// the gun's and the wrist's read-outs shown all the time (not only when looked at)
const dvar_s *HudPersistentDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_hudPersistent", false, 1u,
                               "VR: the guns' rounds and the wrist's panel always shown (not only when looked at)");
    return d;
}

const dvar_s *AmmoPoseDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_ammoOnInspect", true, 0,
                               "VR: a gun's name and rounds shown only while it's held up and turned on its side");
    return d;
}

const dvar_s *CrosshairDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_crosshair", false, 0, "VR: a crosshair where each gun points");
    return d;
}

const dvar_s *ArmFollowDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_armFollow", 0.6f, 0.0f, 1.0f, 0,
                                "VR: how far the arms' shoulders turn toward where the hands are (0 none, 1 all the way)");
    return d;
}

const dvar_s *TwoArmModelsDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_armsTwoModels", false, 0,
                               "VR: each hand its own arms model (the old way), not one model reaching both controllers");
    return d;
}

const dvar_s *ArmDropDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterVec3("vr_armRoot", -1.0f, 0.0f, -6.0f, -40.0f, 40.0f, 0,
                               "VR: the one arms model's origin from the eyes (forward, left, up; inches; turned with "
                               "the body)");
    return d;
}

namespace ik
{
void Sub(const float a[3], const float b[3], float o[3]) { for (int k = 0; k < 3; ++k) o[k] = a[k] - b[k]; }
float Dot(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
float Len(const float a[3]) { return sqrtf(Dot(a, a)); }
void Cross(const float a[3], const float b[3], float o[3])
{
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}
bool Norm(float a[3])
{
    const float l = Len(a);
    if (l < 1e-6f)
        return false;
    for (int k = 0; k < 3; ++k)
        a[k] /= l;
    return true;
}
// (rotations here act on column vectors; a bone's axes are rows)
void Arc(const float u[3], const float v[3], float m[3][3])
{
    float ax[3];
    Cross(u, v, ax);
    const float c = Dot(u, v), sn = Len(ax);
    if (sn < 1e-6f)
    {
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                m[i][j] = i == j ? 1.0f : 0.0f;
        return;
    }
    for (int k = 0; k < 3; ++k)
        ax[k] /= sn;
    const float t = 1.0f - c;
    m[0][0] = c + ax[0] * ax[0] * t;
    m[0][1] = ax[0] * ax[1] * t - ax[2] * sn;
    m[0][2] = ax[0] * ax[2] * t + ax[1] * sn;
    m[1][0] = ax[1] * ax[0] * t + ax[2] * sn;
    m[1][1] = c + ax[1] * ax[1] * t;
    m[1][2] = ax[1] * ax[2] * t - ax[0] * sn;
    m[2][0] = ax[2] * ax[0] * t - ax[1] * sn;
    m[2][1] = ax[2] * ax[1] * t + ax[0] * sn;
    m[2][2] = c + ax[2] * ax[2] * t;
}
void Apply(const float m[3][3], const float v[3], float o[3])
{
    for (int i = 0; i < 3; ++i)
        o[i] = m[i][0] * v[0] + m[i][1] * v[1] + m[i][2] * v[2];
}
void Mul(const float a[3][3], const float b[3][3], float o[3][3])
{
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            o[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
}
void MulT(const float a[3][3], const float b[3][3], float o[3][3]) // a^T b
{
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            o[i][j] = a[0][i] * b[0][j] + a[1][i] * b[1][j] + a[2][i] * b[2][j];
}
void MulBT(const float a[3][3], const float b[3][3], float o[3][3]) // a b^T
{
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            o[i][j] = a[i][0] * b[j][0] + a[i][1] * b[j][1] + a[i][2] * b[j][2];
}
bool Frame(const float a[3], const float b[3], float f[3][3])
{
    memcpy(f[0], a, sizeof(float) * 3);
    if (!Norm(f[0]))
        return false;
    const float d = Dot(b, f[0]);
    for (int k = 0; k < 3; ++k)
        f[1][k] = b[k] - d * f[0][k];
    if (!Norm(f[1]))
        return false;
    Cross(f[0], f[1], f[2]);
    return true;
}
// the rotation by angle about a unit axis (acting on column vectors)
void AxisAngle(const float ax[3], float a, float m[3][3])
{
    const float c = cosf(a), sn = sinf(a), t = 1.0f - c;
    m[0][0] = c + ax[0] * ax[0] * t;
    m[0][1] = ax[0] * ax[1] * t - ax[2] * sn;
    m[0][2] = ax[0] * ax[2] * t + ax[1] * sn;
    m[1][0] = ax[1] * ax[0] * t + ax[2] * sn;
    m[1][1] = c + ax[1] * ax[1] * t;
    m[1][2] = ax[1] * ax[2] * t - ax[0] * sn;
    m[2][0] = ax[2] * ax[0] * t - ax[1] * sn;
    m[2][1] = ax[2] * ax[1] * t + ax[0] * sn;
    m[2][2] = c + ax[2] * ax[2] * t;
}
void Turned(const float m[3][3], const float rest[3][3], float out[3][3])
{
    for (int r = 0; r < 3; ++r)
        Apply(m, rest[r], out[r]);
}
} // namespace ik

int BoneIndex(const XModel *m, const char *name)
{
    for (int b = 0; m && b < m->numBones && b < 160; ++b)
        if (!strcmp(BoneName(m, b), name))
            return b;
    return -1;
}

// the solve's bones: their rest axes (rows, in the model) and the axes they're given
struct IkPose
{
    const XModel *m;
    const DObjAnimMat *base;
    float got[160][3][3];
    bool set[160];
    void Rest(int b, float r[3][3]) const { UnitQuatToAxis(base[b].quat, r); }
    int Parent(int b) const { return b < m->numRootBones ? -1 : b - m->parentList[b - m->numRootBones]; }
    // where a bone's parent leaves it (rows): its rest axes, turned as its parent has been from its rest
    void Inherited(int b, float out[3][3]) const
    {
        float r[3][3];
        Rest(b, r);
        int p = Parent(b);
        while (p >= 0 && !set[p])
            p = Parent(p); // (an unset bone between keeps its rest place under the nearest set one)
        if (p < 0)
        {
            memcpy(out, r, sizeof(r));
            return;
        }
        float pr[3][3], t[3][3];
        Rest(p, pr);
        ik::MulBT(r, pr, t); // r pr^T
        ik::Mul(t, got[p], out);
    }
    void Set(int b, const float want[3][3])
    {
        float inh[3][3], x[3][3];
        Inherited(b, inh);
        switch (IkModeDvar()->current.integer)
        {
        case 1: // a turn in the bone's own axes: inh^T... as rows: want inh^T
            ik::MulBT(want, inh, x);
            break;
        case 2:
        {
            float r[3][3];
            Rest(b, r);
            ik::MulT(r, want, x);
            break;
        }
        case 3:
        {
            // (xanim/dobj_skel.cpp: a set bone's angles stand in for its own turn from its parent, and are taken in
            // the model's axes: its axes = the set turn applied to its parent's)
            float pa[3][3];
            int p = Parent(b);
            if (p >= 0 && set[p])
                memcpy(pa, got[p], sizeof(pa));
            else if (p >= 0)
                Inherited(p, pa);
            else
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j)
                        pa[i][j] = i == j ? 1.0f : 0.0f;
            ik::MulT(pa, want, x);
            break;
        }
        case 4:
        {
            // (a bone set with DObjSetLocalTag: its angles stand in for its own rest turn from its parent, in the
            // parent's axes: its axes = the parent's turned by them)
            float pa[3][3];
            int p = Parent(b);
            if (p >= 0 && set[p])
                memcpy(pa, got[p], sizeof(pa));
            else if (p >= 0)
                Inherited(p, pa);
            else
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j)
                        pa[i][j] = i == j ? 1.0f : 0.0f;
            ik::MulBT(want, pa, x);
            break;
        }
        default: // a turn in the model's axes, after the parent's: inh^T want
            ik::MulT(inh, want, x);
            break;
        }
        IkSet st;
        st.bone = b;
        AxisToAngles(x, st.angles);
        s_ikSets.push_back(st);
        memcpy(got[b], want, sizeof(float) * 9);
        set[b] = true;
    }
};
IkPose s_ikPose;

// one arm onto its controller (model space, inches)
// the game's own view model (its arms and the gun in their hands, animated by the game) as a reference for holding
// the gun: where its hands are on the gun, in the frame of its tag_weapon (the gun's own place). Read from its skeleton,
// which the engine works out properly (it has an anim tree).
const dvar_s *GripFromGameDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_gripFromGame", true, 0,
                               "VR: the hand on the game's gun held as the game's own view model holds it (its grip, "
                               "its fingers), and the gun placed so that grip is in the controller");
    return d;
}

bool ViewModelBoneInTag(const char *name, float relPos[3], float relRows[3][3])
{
    cg_s *cg = CG_GetLocalClientGlobals(s_lc);
    ViewModelInfo *vmi = CG_GetLocalClientViewModelInfo(s_lc);
    DObj *vm = vmi ? (DObj *)vmi->viewModelDObj.get() : nullptr;
    if (!vm || !cg)
        return false;
    const int tb = FindBoneAll(vm, "tag_weapon"), bb = FindBoneAll(vm, name);
    if (tb < 0 || bb < 0)
        return false;
    const DObjAnimMat *mt = CG_DObjGetLocalBoneMatrix(&cg->viewModelPose, vm, tb);
    if (!mt)
        return false;
    float tr[3][3], tt[3];
    ConvertQuatToMat(mt, tr);
    Vec3Copy(mt->trans, tt);
    const DObjAnimMat *mb = CG_DObjGetLocalBoneMatrix(&cg->viewModelPose, vm, bb);
    if (!mb)
        return false;
    float br[3][3];
    ConvertQuatToMat(mb, br);
    const float d[3] = { mb->trans[0] - tt[0], mb->trans[1] - tt[1], mb->trans[2] - tt[2] };
    for (int j = 0; j < 3; ++j)
    {
        relPos[j] = d[0] * tr[j][0] + d[1] * tr[j][1] + d[2] * tr[j][2];
        for (int i = 0; i < 3; ++i)
            relRows[i][j] = br[i][0] * tr[j][0] + br[i][1] * tr[j][1] + br[i][2] * tr[j][2];
    }
    return true;
}

// where the game's gun's tag_weapon goes in the world: turned as the right controller is, and placed so that the
// game's own right palm (halfway from its wrist to its middle knuckle) is in the controller's grip
bool GameGunTag(float tagPos[3], float tagAxes[3][3], bool palmToGrip)
{
    if (!s_have || s_out.gunHandForActive != 1)
        return false;
    const Pose &w = s_out.hands[1].pose;
    float hand[3];
    ToWorld(w.pos, hand);
    RotToWorldAxes(w.rot, tagAxes);
    const float *g = GunOffsetDvar()->current.vector;
    for (int i = 0; i < 3; ++i)
        tagPos[i] = hand[i] + tagAxes[0][i] * g[0] + tagAxes[1][i] * g[1] + tagAxes[2][i] * g[2];
    const GameHold *gh = palmToGrip ? GameHoldFor((int)CG_GetLocalClientGlobals(s_lc)->predictedPlayerState.weapon) : nullptr;
    if (gh)
    {
        const float *palm = gh->palm;
        if (palm[0] * palm[0] + palm[1] * palm[1] + palm[2] * palm[2] < 20.0f * 20.0f)
            for (int i = 0; i < 3; ++i)
                tagPos[i] -= palm[0] * tagAxes[0][i] + palm[1] * tagAxes[1][i] + palm[2] * tagAxes[2][i];
    }
    return true;
}

bool ArmIk(IkPose &P, int h, const float wristT[3], const float hand[3][3], const float curls[5])
{
    const XModel *m = P.m;
    const DObjAnimMat *base = P.base;
    const char *sd = h == 0 ? "le" : "ri";
    char n[48];
    auto bone = [&](const char *fmt) {
        snprintf(n, sizeof(n), fmt, sd);
        return BoneIndex(m, n);
    };
    const int sh = bone("j_shoulder_%s"), el = bone("j_elbow_%s"), wr = bone("j_wrist_%s"), kn = bone("j_mid_%s_1"),
              th = bone("j_thumb_%s_1");
    if (sh < 0 || el < 0 || wr < 0 || kn < 0 || th < 0)
        return false;
    const float *S = base[sh].trans, *E0 = base[el].trans, *W0 = base[wr].trans;
    float se[3], ew[3];
    ik::Sub(E0, S, se);
    ik::Sub(W0, E0, ew);
    const float l1 = ik::Len(se), l2 = ik::Len(ew);
    float sw[3];
    ik::Sub(wristT, S, sw);
    float d = ik::Len(sw);
    if (d < 1e-3f || l1 < 0.1f || l2 < 0.1f)
        return false;
    float dir[3] = { sw[0] / d, sw[1] / d, sw[2] / d };
    d = std::max(fabsf(l1 - l2) + 0.5f, std::min(d, l1 + l2 - 0.05f));
    // the elbow: on the circle the two lengths allow, towards down, out and back
    const float a = (l1 * l1 - l2 * l2 + d * d) / (2.0f * d);
    const float r = sqrtf(std::max(0.0f, l1 * l1 - a * a));
    float hb[3][3], kd[3], td[3], restW[3][3], mw[3][3];
    ik::Sub(base[kn].trans, W0, kd);
    ik::Sub(base[th].trans, W0, td);
    if (!ik::Frame(kd, td, hb))
        return false;
    // the hand as a wrist allows: bent no more than 75 degrees off the forearm's line (beyond, it's turned back toward
    // it), and its turn about the forearm taken by the forearm itself (a forearm twists; a wrist doesn't), so the
    // wrist only bends; and the forearm twisted no further than a forearm turns on the upper arm (beyond, the elbow
    // swings round the shoulder-to-wrist line: the upper arm rolls with it)
    float hc[3][3];
    memcpy(hc, hand, sizeof(hc));
    const bool limit = WristLimitDvar()->current.enabled;
    const float maxTwist = ForearmTwistDvar()->current.value * 3.14159265f / 180.0f;
    float E[3], W[3], ms[3][3], me[3][3], f1[3], restS[3][3], want[3][3];
    // the arm solved with its elbow swung by 'turn' about the shoulder-to-wrist line: the forearm's twist it needs
    auto solve = [&](float turn) -> float {
        // the elbow: on the circle the two lengths allow, towards down, out and back (then swung)
        const float a = (l1 * l1 - l2 * l2 + d * d) / (2.0f * d);
        const float r = sqrtf(std::max(0.0f, l1 * l1 - a * a));
        // (as arms hang: the hand raised toward and over the shoulder lifts the elbow out to the side; the hand
        // drawn in close to the chest tucks it down and back)
        const float raise = std::max(0.0f, std::min(1.0f, dir[2] + 0.2f));
        const float close = std::max(0.0f, std::min(1.0f, 1.0f - d / (0.85f * (l1 + l2))));
        const float side = 0.5f + 0.7f * raise - 0.2f * close;
        float pole[3] = { -0.3f - 0.5f * close, h == 0 ? side : -side, -1.0f + 0.6f * raise };
        const float pd = ik::Dot(pole, dir);
        for (int k = 0; k < 3; ++k)
            pole[k] -= pd * dir[k];
        if (!ik::Norm(pole))
            pole[2] = -1.0f;
        if (turn != 0.0f)
        {
            float rt[3][3], t[3];
            ik::AxisAngle(dir, turn, rt);
            ik::Apply(rt, pole, t);
            memcpy(pole, t, sizeof(t));
        }
        for (int k = 0; k < 3; ++k)
        {
            E[k] = S[k] + dir[k] * a + pole[k] * r;
            W[k] = S[k] + dir[k] * d;
        }
        float u[3], v[3];
        memcpy(u, se, sizeof(u));
        ik::Norm(u);
        ik::Sub(E, S, v);
        ik::Norm(v);
        ik::Arc(u, v, ms);
        // the elbow: the forearm as the shoulder's turn left it, onto the elbow-to-wrist line
        float f0[3], me2[3][3];
        ik::Apply(ms, ew, f0);
        ik::Norm(f0);
        ik::Sub(W, E, f1);
        ik::Norm(f1);
        ik::Arc(f0, f1, me2);
        ik::Mul(me2, ms, me);
        if (!limit)
            return 0.0f;
        // the hand bent back within reach of the wrist
        memcpy(hc, hand, sizeof(hc));
        const float c = std::max(-1.0f, std::min(1.0f, ik::Dot(hc[0], f1)));
        const float bend = acosf(c), maxBend = 75.0f * 3.14159265f / 180.0f;
        if (bend > maxBend)
        {
            float axis[3], rr[3][3];
            ik::Cross(hc[0], f1, axis);
            if (ik::Norm(axis))
            {
                ik::AxisAngle(axis, bend - maxBend, rr);
                for (int i = 0; i < 3; ++i)
                {
                    float t[3];
                    ik::Apply(rr, hc[i], t);
                    memcpy(hc[i], t, sizeof(t));
                }
            }
        }
        // the forearm's turn about its own line to where the hand's thumb side is
        float tn[3], tw[3];
        ik::Apply(me, hb[1], tn); // (the thumb's side, the hand as the forearm carries it at rest)
        memcpy(tw, hc[1], sizeof(tw));
        const float dn = ik::Dot(tn, f1), dw = ik::Dot(tw, f1);
        for (int k = 0; k < 3; ++k)
        {
            tn[k] -= dn * f1[k];
            tw[k] -= dw * f1[k];
        }
        if (!ik::Norm(tn) || !ik::Norm(tw))
            return 0.0f;
        float cr[3];
        ik::Cross(tn, tw, cr);
        return atan2f(ik::Dot(cr, f1), ik::Dot(tn, tw));
    };
    float turn = 0.0f, roll = solve(0.0f);
    if (limit && fabsf(roll) > maxTwist)
    {
        // the elbow swung to take the twist beyond the forearm's reach (whichever way lessens it), no more than 80
        // degrees
        const float excess = roll - std::max(-maxTwist, std::min(maxTwist, roll));
        const float tries[2] = { std::max(-1.4f, std::min(1.4f, excess)), std::max(-1.4f, std::min(1.4f, -excess)) };
        float best = fabsf(roll), bestTurn = 0.0f;
        for (const float t : tries)
        {
            const float r2 = fabsf(solve(t));
            if (r2 < best)
            {
                best = r2;
                bestTurn = t;
            }
        }
        turn = bestTurn;
        roll = solve(turn);
    }
    P.Rest(sh, restS);
    ik::Turned(ms, restS, want);
    P.Set(sh, want);
    if (limit)
    {
        // the forearm twisted as far as it goes
        const float r = std::max(-maxTwist, std::min(maxTwist, roll));
        float rr[3][3], t[3][3];
        ik::AxisAngle(f1, r, rr);
        ik::Mul(rr, me, t);
        memcpy(me, t, sizeof(t));
    }
    float restE[3][3];
    P.Rest(el, restE);
    ik::Turned(me, restE, want);
    P.Set(el, want);
    // the hand: its rest frame (wrist to middle knuckle, the thumb's side) onto the controller's
    ik::MulT(hc, hb, mw); // hand^T hb: the rest hand's axes onto the controller's
    P.Rest(wr, restW);
    ik::Turned(mw, restW, want);
    P.Set(wr, want);
    // the fingers: each joint where its parent leaves it, curled about its own axis
    static const char *const kFingers[] = { "j_index_%s_%d", "j_mid_%s_%d", "j_ring_%s_%d", "j_pinky_%s_%d", "j_thumb_%s_%d" };
    const int ax = IkCurlAxisDvar()->current.integer;
    const float sign = IkCurlSignDvar()->current.value;
    for (int fi = 0; fi < 5; ++fi)
    {
        const float curl = curls[fi] * sign; // (index, middle, ring, little, thumb)
        for (int j = 1; j <= 3; ++j)
        {
            char fn[48];
            snprintf(fn, sizeof(fn), kFingers[fi], sd, j);
            const int fb = BoneIndex(m, fn);
            if (fb < 0)
                continue;
            float inh[3][3];
            P.Inherited(fb, inh);
            if (fi == 4 && j == 1)
            {
                // (the thumb's root a little across the palm only)
                P.Set(fb, inh);
                continue;
            }
            const float c = curl * 3.14159265f / 180.0f, cs = cosf(c), sn = sinf(c);
            const int a1 = (ax + 1) % 3, a2 = (ax + 2) % 3;
            float out[3][3];
            memcpy(out, inh, sizeof(out));
            for (int k = 0; k < 3; ++k)
            {
                out[a1][k] = inh[a1][k] * cs + inh[a2][k] * sn;
                out[a2][k] = -inh[a1][k] * sn + inh[a2][k] * cs;
            }
            P.Set(fb, out);
        }
    }
    return true;
}

// the upper arms tapering to their cut edges (drawn by the renderer's skinning: ArmTaper): this frame's and the last
// few frames' arm skeletons (the renderer may draw a frame behind), each with its bones to narrow
struct ArmTaperFrame
{
    std::atomic<const void *> mats{ nullptr };
    int bone[6] = { -1, -1, -1, -1, -1, -1 };
    float scale[6] = {};
    float point[6][3] = {}, axis[6][3] = {}, key[6][3] = {};
};
ArmTaperFrame s_taper[4];
// the arms' lines (shoulder point, toward the elbow) as last recorded: the fade toward their cut edges
float s_armLine[2][2][3];
float s_armLen[2]; // (shoulder to elbow, inches)
bool s_armLineSet[2];
std::atomic<int> s_taperNext{ 0 };
std::atomic<int> s_taperHits{ 0 };
std::mutex s_taperMx;
std::mutex s_fadeMx;
std::atomic<const void *> s_armSurfs[24];

const dvar_s *ArmTaperDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_armTaperTest", 1.0f, 0.0f, 1.0f, 0,
                                "VR testing: how narrow the upper arms are drawn at their cut edge (1: not narrowed; not "
                                "saved: the old vr_armTaper setting is no longer read)");
    return d;
}

void RecordArmTaper(const XModel *model, const DObjAnimMat *mm)
{
    const float t = ArmTaperDvar()->current.value;
    // (the arms' lines are wanted by the fade as well as the taper)
    const bool taper = t < 0.999f;
    static const dvar_s *s_fade;
    if (!s_fade)
        s_fade = Dvar_FindVar("vr_armFade");
    if (!model || !mm || (!taper && (!s_fade || s_fade->current.value <= 0.0f)))
        return;
    std::lock_guard<std::mutex> lk(s_taperMx);
    ArmTaperFrame &f = s_taper[s_taperNext.load() & 3];
    int n = 0;
    for (int h = 0; h < 2; ++h)
    {
        const char *sd = h ? "ri" : "le";
        char nm[32];
        snprintf(nm, sizeof(nm), "j_shoulder_%s", sd);
        const int sh = BoneIndex(model, nm);
        snprintf(nm, sizeof(nm), "j_elbow_%s", sd);
        const int el = BoneIndex(model, nm);
        if (sh < 0 || el < 0)
            continue;
        float ax[3] = { mm[el].trans[0] - mm[sh].trans[0], mm[el].trans[1] - mm[sh].trans[1],
                        mm[el].trans[2] - mm[sh].trans[2] };
        const float l = sqrtf(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
        if (l < 1e-3f)
            continue;
        for (float &a : ax)
            a /= l;
        {
            std::lock_guard<std::mutex> lk2(s_fadeMx);
            Vec3Copy(mm[sh].trans, s_armLine[h][0]);
            Vec3Copy(ax, s_armLine[h][1]);
            s_armLen[h] = l;
            s_armLineSet[h] = true;
        }
        // the shoulder's skin narrowest (the cut edge is its), the clavicle's with it, the upper arm's twist bone half
        // way (toward the elbow, where the elbow's weight takes over, full width)
        const struct { const char *fmt; float s; } kB[] = { { "j_shoulder_%s", t }, { "j_clavicle_%s", t },
                                                            { "j_shouldertwist_%s", 0.5f + 0.5f * t } };
        for (const auto &b : kB)
        {
            snprintf(nm, sizeof(nm), b.fmt, sd);
            const int bi = BoneIndex(model, nm);
            if (!taper || bi < 0 || n >= 6)
                continue;
            f.bone[n] = bi;
            f.scale[n] = b.s;
            Vec3Copy(mm[sh].trans, f.point[n]);
            Vec3Copy(mm[bi].trans, f.key[n]);
            Vec3Copy(ax, f.axis[n]);
            ++n;
        }
    }
    for (int i = n; i < 6; ++i)
        f.bone[i] = -1;
    static int s_tn;
    if (++s_tn % 1800 == 0 && GunLogDvarOn())
        Com_Printf(8, "[vr] arm taper: %d bones (%s), matched in skinning %d times\n", n, (const char *)model->name,
                   s_taperHits.load());
    f.mats.store(mm);
    s_taperNext.store((s_taperNext.load() + 1) & 3);
}

// a gun held in a holster's reach (the right hip, over either shoulder): which (-1 none), felt as it comes into reach
int s_holsterAt[2] = { -1, -1 };
void HolsterTicks()
{
    static const Body::Zone kGunZones[] = { Body::ZoneHipRight, Body::ZoneShoulderLeft, Body::ZoneShoulderRight };
    for (int h = 0; h < 2; ++h)
    {
        int at = -1;
        if (s_in.hand[h].tracked && s_out.hands[h].item >= 0 && s_out.hands[h].kind == ItemKind::Gun)
            for (const Body::Zone z : kGunZones)
            {
                float zp[3];
                s_body.ZonePoint(s_in.head, z, zp);
                const float d[3] = { s_in.hand[h].grip.pos[0] - zp[0], s_in.hand[h].grip.pos[1] - zp[1],
                                     s_in.hand[h].grip.pos[2] - zp[2] };
                if (sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) < (z == Body::ZoneHipRight ? 0.135f : 0.18f))
                    at = z;
            }
#if defined(BO1Z_HAS_OPENXR)
        if (at >= 0 && s_holsterAt[h] != at && StereoMode() == 2)
            bo1xr::Haptic(h, 0.25f, 0.03f);
#endif
        s_holsterAt[h] = at;
    }
}

void AddArmsIk(int localClientNum)
{
    s_ikSets.clear();
    s_ikActive = false;
    s_ikWanted[0] = s_ikWanted[1] = false;
    s_pinchValid[0] = s_pinchValid[1] = false;
    if (!s_ikTestDvar)
        s_ikTestDvar = _Dvar_RegisterString("vr_ikTest", "", 0, "VR testing: one arms bone (by name) turned 60 degrees "
                                                                 "about the model's up and nothing else set");
    const XModel *model = ArmsModel(localClientNum);
    FreeArm(localClientNum, 0);
    ArmObj &a = s_arm[1];
    if (!model || !s_have || (!s_in.hand[0].tracked && !s_in.hand[1].tracked))
    {
        FreeArm(localClientNum, 1);
        return;
    }
    DObj *obj = Com_GetClientDObj(kArmHandle[1], localClientNum);
    if (a.model != model || !obj)
    {
        FreeArm(localClientNum, 1);
        DObjModel_s dm = {};
        dm.model = (XModel *)model;
        obj = Com_ClientDObjCreate(&dm, 1, nullptr, kArmHandle[1], localClientNum);
        if (!obj)
            return;
        a.model = model;
        a.ok = true;
        memset(&a.pose, 0, sizeof(a.pose));
        a.pose.eType = 21;
        a.pose.localClientNum = (unsigned char)localClientNum;
        {
            unsigned bits[5] = {};
            DObjSetHidePartBits(obj, bits);
        }
        const DObjAnimMat *b0 = XModelGetBasePose(model);
        const int sl = BoneIndex(model, "j_shoulder_le"), sr = BoneIndex(model, "j_shoulder_ri");
        {
            std::string tree;
            for (int b = 0; b < model->numBones && b < 160; ++b)
            {
                const int pb = b < model->numRootBones ? -1 : b - model->parentList[b - model->numRootBones];
                tree += " ";
                tree += BoneName(model, b);
                tree += "<";
                tree += pb >= 0 ? BoneName(model, pb) : "-";
            }
            Com_Printf(8, "[vr] arms rig:%s\n", tree.c_str());
        }
        Com_Printf(8, "[vr] arms: %s, one model for both hands (shoulders at %.1f %.1f %.1f and %.1f %.1f %.1f)\n",
                   model->name ? (const char *)model->name : "?", sl >= 0 ? b0[sl].trans[0] : 0.0f,
                   sl >= 0 ? b0[sl].trans[1] : 0.0f, sl >= 0 ? b0[sl].trans[2] : 0.0f, sr >= 0 ? b0[sr].trans[0] : 0.0f,
                   sr >= 0 ? b0[sr].trans[1] : 0.0f, sr >= 0 ? b0[sr].trans[2] : 0.0f);
    }
    // the model at the head, turned with the body (its x the body's forward, z up)
    float A[3][3];
    {
        // (turned part of the way toward where the hands are: reaching across, the shoulders come round with them,
        // as a body's do, so the far arm's shoulder isn't wrung round)
        float yawDeg = BodyYaw() + DeltaYaw();
        {
            float mid[3] = { 0.0f, 0.0f, 0.0f };
            int n = 0;
            for (int h = 0; h < 2; ++h)
                if (s_in.hand[h].tracked)
                {
                    float ph[3];
                    ToWorld(s_out.hands[h].pose.pos, ph);
                    for (int k = 0; k < 3; ++k)
                        mid[k] += ph[k];
                    ++n;
                }
            if (n)
            {
                const float dx = mid[0] / n - s_viewOrg[0], dy = mid[1] / n - s_viewOrg[1];
                if (dx * dx + dy * dy > 4.0f)
                {
                    float d = atan2f(dy, dx) * 180.0f / 3.14159265f - yawDeg;
                    while (d > 180.0f)
                        d -= 360.0f;
                    while (d < -180.0f)
                        d += 360.0f;
                    d = std::max(-50.0f, std::min(50.0f, d));
                    yawDeg += d * ArmFollowDvar()->current.value;
                }
            }
        }
        const float y = yawDeg * 3.14159265f / 180.0f;
        A[0][0] = cosf(y); A[0][1] = sinf(y); A[0][2] = 0.0f;
        A[1][0] = -sinf(y); A[1][1] = cosf(y); A[1][2] = 0.0f;
        A[2][0] = 0.0f; A[2][1] = 0.0f; A[2][2] = 1.0f;
    }
    const float *rootOff = ArmDropDvar()->current.vector;
    float O[3];
    for (int k = 0; k < 3; ++k)
        O[k] = s_viewOrg[k] + A[0][k] * rootOff[0] + A[1][k] * rootOff[1] + A[2][k] * rootOff[2];
    Vec3Copy(O, a.pose.origin);
    AxisToAngles(A, a.pose.angles);
    IkPose &P = s_ikPose;
    P.m = model;
    P.base = XModelGetBasePose(model);
    memset(P.set, 0, sizeof(P.set));
    auto toModel = [&](const float w[3], float mo[3]) {
        float dd[3] = { w[0] - O[0], w[1] - O[1], w[2] - O[2] };
        ik::Apply(A, dd, mo);
    };
    const float curl = ArmCurlDvar()->current.value, open = ArmOpenDvar()->current.value;
    auto fold = [&](float v) { return v < 0.5f ? -open * (1.0f - v * 2.0f) : curl * (v - 0.5f) * 2.0f; };
    int done = 0;
    for (int h = 0; h < 2; ++h)
    {
        HandView vfh = s_out.hands[h];
        if (vfh.foreHeld)
            vfh.pose = vfh.handPose; // (a gun held by its forend: the arm goes to the hand on the forend)
        const HandView &v = vfh;
        const HandInput &hi = s_in.hand[h];
        if (!hi.tracked)
            continue;
        float ah[3][3], ph[3];
        RotToWorldAxes(v.pose.rot, ah);
        ToWorld(v.pose.pos, ph);
        // the controller's hand: the fingers a little down from its forward (along a gun's grip), the thumb's side
        // (the left of a right hand, the right of a left one) and a little up
        const float kDown = 0.45f, side = h == 1 ? 1.0f : -1.0f;
        float fw[3], tw[3], fm[3], tm[3], hand[3][3];
        for (int k = 0; k < 3; ++k)
        {
            fw[k] = ah[0][k] * cosf(kDown) - ah[2][k] * sinf(kDown);
            tw[k] = ah[1][k] * side + ah[2][k] * 0.5f;
        }
        ik::Apply(A, fw, fm);
        ik::Apply(A, tw, tm);
        if (!ik::Frame(fm, tm, hand))
            continue;
        const char *sd = h == 0 ? "le" : "ri";
        char nb[32];
        snprintf(nb, sizeof(nb), "j_wrist_%s", sd);
        const int wr = BoneIndex(model, nb);
        snprintf(nb, sizeof(nb), "j_mid_%s_1", sd);
        const int kn = BoneIndex(model, nb);
        snprintf(nb, sizeof(nb), "j_thumb_%s_1", sd);
        const int th = BoneIndex(model, nb);
        if (wr < 0 || kn < 0 || th < 0)
            continue;
        float hb[3][3], kd[3], td[3];
        ik::Sub(P.base[kn].trans, P.base[wr].trans, kd);
        ik::Sub(P.base[th].trans, P.base[wr].trans, td);
        if (!ik::Frame(kd, td, hb))
            continue;
        // the palm (halfway to the knuckles) where the controller's grip is (and a gun in this hand has its grip)
        float half[3] = { kd[0] * 0.5f, kd[1] * 0.5f, kd[2] * 0.5f }, local[3], palmNow[3], knNow[3], kl[3];
        ik::Apply(hb, half, local);
        ik::Apply(hb, kd, kl);
        for (int k = 0; k < 3; ++k)
        {
            palmNow[k] = hand[0][k] * local[0] + hand[1][k] * local[1] + hand[2][k] * local[2];
            knNow[k] = hand[0][k] * kl[0] + hand[1][k] * kl[1] + hand[2][k] * kl[2];
        }
        const float *g = GunOffsetDvar()->current.vector;
        float Pw[3], Pm[3], wristT[3];
        for (int k = 0; k < 3; ++k)
            Pw[k] = ph[k] + ah[0][k] * g[0] + ah[1][k] * g[1] + ah[2][k] * g[2];
        toModel(Pw, Pm);
        for (int k = 0; k < 3; ++k)
            wristT[k] = Pm[k] - palmNow[k];
        // (where they're wanted, in the world, for the miss)
        for (int k = 0; k < 3; ++k)
        {
            s_ikWant[h][0][k] = O[k] + A[0][k] * wristT[0] + A[1][k] * wristT[1] + A[2][k] * wristT[2];
            const float kk2[3] = { wristT[0] + knNow[0], wristT[1] + knNow[1], wristT[2] + knNow[2] };
            s_ikWant[h][1][k] = O[k] + A[0][k] * kk2[0] + A[1][k] * kk2[1] + A[2][k] * kk2[2];
        }
        float ci, cg, ct;
        const float trig = hi.trigger;
        bool thumb = false;
#if defined(BO1Z_HAS_OPENXR)
        thumb = s_xrc.thumbTouch[h];
#endif
        if (v.item >= 0 && v.kind == ItemKind::Gun)
        {
            ci = curl * (0.5f + 0.5f * trig);
            cg = curl * 1.2f;
            ct = curl * 0.6f;
        }
        else if (v.item >= 0)
            ci = cg = ct = curl * 1.1f;
        else
        {
            ci = fold(trig) * 0.6f;
            cg = fold(hi.squeeze) * 0.6f;
            ct = thumb ? curl * 0.4f : 0.0f;
            if (v.hold > 0.0f)
            {
                const float wrap = curl * (v.firmHold ? 1.2f : 0.8f) * v.hold;
                cg = std::max(cg * (1.0f - v.hold), wrap);
                ci = std::max(ci * (1.0f - v.hold), wrap * 0.8f);
            }
        }
        {
            static int s_dn[2];
            if (s_dn[h] < 3000 && s_dn[h]++ % 120 == 0)
                Com_Printf(8, "[vr] arms ik %s: controller %.1f %.1f %.1f, wrist wanted %.1f %.1f %.1f (model), hold %.2f, "
                              "sets %d\n",
                           h ? "right" : "left", ph[0], ph[1], ph[2], wristT[0], wristT[1], wristT[2], v.hold,
                           (int)s_ikSets.size());
        }
        // the right hand on the game's gun: as the game's own view model holds it (its wrist where the gun's grip
        // puts it, its fingers as they close on it), the gun placed by GameGunTag
        bool gameGrip = false;
        float gripRows[160][3][3];
        bool gripSet[160] = {};
        // (the left hand also eased onto the game's own while Speed Cola's reload animates it)
        const float gripW = h == 1 ? 1.0f : std::max(std::min(1.0f, v.hold * 1.5f), s_autoBlend);
        const char *sdn = h == 1 ? "ri" : "le";
        auto nm = [&](const char *fmt, char *buf, size_t n) {
            snprintf(buf, n, fmt, sdn);
            return buf;
        };
        char nW[32], nK[32], nT[32];
        nm("j_wrist_%s", nW, sizeof(nW));
        nm("j_mid_%s_1", nK, sizeof(nK));
        nm("j_thumb_%s_1", nT, sizeof(nT));
        if (GripFromGameDvar()->current.enabled && gripW > 0.0f && (h == 1 || s_gameModelHand == 1))
        {
            float tagPos[3], tagAx[3][3];
            float wp[3], wr[3][3], kp[3], kr[3][3], tp[3], tr[3][3];
            if (GameGunTag(tagPos, tagAx, true) && ViewModelBoneInTag(nW, wp, wr) &&
                ViewModelBoneInTag(nK, kp, kr) && ViewModelBoneInTag(nT, tp, tr))
            {
                auto toWorldPt = [&](const float rel[3], float out[3]) {
                    for (int k = 0; k < 3; ++k)
                        out[k] = tagPos[k] + rel[0] * tagAx[0][k] + rel[1] * tagAx[1][k] + rel[2] * tagAx[2][k];
                };
                auto toModelRows = [&](const float rel[3][3], float out[3][3]) {
                    for (int i = 0; i < 3; ++i)
                    {
                        float wv[3];
                        for (int k = 0; k < 3; ++k)
                            wv[k] = rel[i][0] * tagAx[0][k] + rel[i][1] * tagAx[1][k] + rel[i][2] * tagAx[2][k];
                        ik::Apply(A, wv, out[i]);
                    }
                };
                float ww[3], kw[3], tw2[3], wm[3], km[3], tm2[3], kdm[3], tdm[3], hf[3][3];
                toWorldPt(wp, ww);
                toWorldPt(kp, kw);
                toWorldPt(tp, tw2);
                toModel(ww, wm);
                toModel(kw, km);
                toModel(tw2, tm2);
                ik::Sub(km, wm, kdm);
                ik::Sub(tm2, wm, tdm);
                if (ik::Frame(kdm, tdm, hf))
                {
                    // (the left hand eases on as it nears the gun: its place blended, its turn and fingers the game's
                    // once it's more on than off)
                    float wtBlend[3];
                    for (int k = 0; k < 3; ++k)
                        wtBlend[k] = wristT[k] + (wm[k] - wristT[k]) * gripW;
                    if (gripW < 0.5f)
                    {
                        Vec3Copy(wtBlend, wristT);
                        goto gripDone;
                    }
                    memcpy(hand, hf, sizeof(hf));
                    Vec3Copy(wtBlend, wristT);
                    for (int k = 0; k < 3; ++k)
                    {
                        s_ikWant[h][0][k] = ww[k];
                        s_ikWant[h][1][k] = kw[k];
                    }
                    gameGrip = true;
                    // the fingers' turns, from the view model
                    static const char *const kF[] = { "index", "mid", "ring", "pinky", "thumb" };
                    for (const char *f : kF)
                        for (int j = 0; j <= 3; ++j)
                        {
                            char fn[40];
                            snprintf(fn, sizeof(fn), "j_%s_%s_%d", f, sdn, j);
                            const int fb = BoneIndex(model, fn);
                            float rp[3], rr[3][3];
                            if (fb >= 0 && fb < 160 && ViewModelBoneInTag(fn, rp, rr))
                            {
                                toModelRows(rr, gripRows[fb]);
                                gripSet[fb] = true;
                            }
                        }
                    for (const char *pf : { "j_ringpalm_%s", "j_pinkypalm_%s", "j_webbing_%s" })
                    {
                        char pn[32];
                        nm(pf, pn, sizeof(pn));
                        const int fb = BoneIndex(model, pn);
                        float rp[3], rr[3][3];
                        if (fb >= 0 && fb < 160 && ViewModelBoneInTag(pn, rp, rr))
                        {
                            toModelRows(rr, gripRows[fb]);
                            gripSet[fb] = true;
                        }
                    }
                }
            }
        }
    gripDone:
        // each finger as the runtime tracks it, where it does: an empty hand's fingers all as they're held; a
        // hand on something, its trigger finger and thumb (the rest wrapped round what it holds)
        float curls[5] = { ci, cg, cg, cg, ct };
        if (PinchHeld(v) || v.slidePinch)
        {
            // (a pinch: the thumb and index part closed on it, the middle finger lightly under it, the others tucked
            // into the palm out of its way)
            curls[0] = curl * 0.45f;
            curls[1] = curl * 0.6f;
            curls[2] = curls[3] = curl * 1.15f;
            curls[4] = curl * 0.55f;
        }
#if defined(BO1Z_HAS_OPENXR)
        if (s_xrc.fingersValid[h] && FingerTrackDvar()->current.enabled)
        {
            const float closed = curl * 1.2f;
            auto ang = [&](float c) { return c < 0.15f ? -open * (1.0f - c / 0.15f) * 0.6f : closed * c; };
            if (v.item < 0 && v.hold <= 0.0f)
                for (int f = 0; f < 5; ++f)
                    curls[f] = ang(s_xrc.finger[h][f]);
            else if (v.item >= 0 && v.kind == ItemKind::Gun)
            {
                // (off the trigger: the finger straight along the frame; on it, as far as it's pulled or more)
                curls[0] = std::max(ang(s_xrc.finger[h][0]) * 0.8f, trig > 0.05f ? ci : -1e9f);
                curls[4] = std::max(ct * 0.6f, ang(s_xrc.finger[h][4]));
            }
        }
#endif
        if (ArmIk(P, h, wristT, hand, curls))
        {
            if (gameGrip)
                for (int b = 0; b < 160 && b < model->numBones; ++b)
                    if (gripSet[b])
                    {
                        memcpy(P.got[b], gripRows[b], sizeof(gripRows[b]));
                        P.set[b] = true;
                    }
            s_ikWanted[h] = true;
            ++done;
        }
    }
    if (!done)
    {
        FreeArm(localClientNum, 1);
        return;
    }
    s_ikActive = true;
    a.obj = obj;
    DObjLock(obj);
    DObjClearSkel(obj);
    DObjUnlock(obj);
    const DObjAnimMat *skelMats = nullptr;
    {
        int all[5] = { -1, -1, -1, -1, -1 };
        skelMats = CG_DObjCalcPose(&a.pose, obj, all);
    }
    if (skelMats)
    {
        // the skeleton written here, in the world, joint by joint from the rest pose: each set bone turned as solved,
        // the rest following their parents (the engine's own pass leaves this model's bones at its origin, as if
        // their offsets from their parents were nothing; its drawing, skinned, takes these as they are)
        DObjAnimMat *mm = const_cast<DObjAnimMat *>(skelMats);
        static float R[160][3][3], T[160][3];
        const int nb = std::min((int)model->numBones, 160);
        for (int b = 0; b < nb; ++b)
        {
            float rest[3][3];
            P.Rest(b, rest);
            const int p = P.Parent(b);
            if (p < 0)
            {
                memcpy(R[b], rest, sizeof(rest));
                Vec3Copy(P.base[b].trans, T[b]);
            }
            else
            {
                float pr[3][3];
                P.Rest(p, pr);
                if (P.set[b])
                    memcpy(R[b], P.got[b], sizeof(rest));
                else
                {
                    float t[3][3];
                    ik::MulBT(rest, pr, t);
                    ik::Mul(t, R[p], R[b]);
                }
                float d[3], lt[3];
                ik::Sub(P.base[b].trans, P.base[p].trans, d);
                ik::Apply(pr, d, lt); // (the offset in the parent's own axes)
                for (int k = 0; k < 3; ++k)
                    T[b][k] = T[p][k] + lt[0] * R[p][0][k] + lt[1] * R[p][1][k] + lt[2] * R[p][2][k];
            }
            // into the world: the model's axes A, at O
            float wr[3][3], wt[3];
            for (int i = 0; i < 3; ++i)
                for (int k = 0; k < 3; ++k)
                    wr[i][k] = R[b][i][0] * A[0][k] + R[b][i][1] * A[1][k] + R[b][i][2] * A[2][k];
            for (int k = 0; k < 3; ++k)
                wt[k] = O[k] + T[b][0] * A[0][k] + T[b][1] * A[1][k] + T[b][2] * A[2][k];
            AxisToQuat(wr, mm[b].quat);
            Vec3Copy(wt, mm[b].trans);
            const float l2 = mm[b].quat[0] * mm[b].quat[0] + mm[b].quat[1] * mm[b].quat[1] +
                             mm[b].quat[2] * mm[b].quat[2] + mm[b].quat[3] * mm[b].quat[3];
            mm[b].transWeight = l2 > 0.0f ? 2.0f / l2 : 2.0f;
        }
    }
    if (skelMats)
        for (int h = 0; h < 2; ++h)
        {
            if (!s_ikWanted[h])
                continue;
            const char *sd = h ? "ri" : "le";
            char n[40];
            auto bi = [&](const char *f, int j) {
                snprintf(n, sizeof(n), f, sd, j);
                return BoneIndex(model, n);
            };
            const int i2 = bi("j_index_%s_%d", 2), i3 = bi("j_index_%s_%d", 3), t2 = bi("j_thumb_%s_%d", 2),
                      t3 = bi("j_thumb_%s_%d", 3);
            snprintf(n, sizeof(n), "j_wrist_%s", sd);
            const int wb = BoneIndex(model, n);
            if (i2 < 0 || i3 < 0 || t2 < 0 || t3 < 0 || wb < 0)
                continue;
            // each fingertip: its last joint, on past it by most of the joint before it (the pad)
            float it[3], tt[3];
            for (int k = 0; k < 3; ++k)
            {
                it[k] = skelMats[i3].trans[k] + (skelMats[i3].trans[k] - skelMats[i2].trans[k]) * 0.8f;
                tt[k] = skelMats[t3].trans[k] + (skelMats[t3].trans[k] - skelMats[t2].trans[k]) * 0.8f;
                s_pinch[h][k] = (it[k] + tt[k]) * 0.5f;
                s_pinchDir[h][k] = s_pinch[h][k] - skelMats[wb].trans[k];
            }
            s_pinchValid[h] = Vec3Normalize(s_pinchDir[h]) > 0.5f;
        }
    if (skelMats)
        RecordArmTaper(model, skelMats);
    // the miss: where the wrists and the middle knuckles came out against where they were wanted (in the world)
    if (skelMats)
    {
        static int s_n;
        if (s_n++ % 3600 == 0)
            for (int h = 0; h < 2; ++h)
            {
                if (!s_ikWanted[h])
                    continue;
                const int wb = BoneIndex(model, h ? "j_wrist_ri" : "j_wrist_le"),
                          kb = BoneIndex(model, h ? "j_mid_ri_1" : "j_mid_le_1");
                if (wb < 0 || kb < 0)
                    continue;
                float e0[3], e1[3];
                ik::Sub(skelMats[wb].trans, s_ikWant[h][0], e0);
                ik::Sub(skelMats[kb].trans, s_ikWant[h][1], e1);
                Com_Printf(8, "[vr] arms ik: %s wrist off by %.2f in, knuckles by %.2f in\n", h ? "right" : "left",
                           ik::Len(e0), ik::Len(e1));
            }
    }
    float lighting[3] = { s_viewOrg[0], s_viewOrg[1], s_viewOrg[2] - 20.0f };
    if (s_ikTestDvar && s_ikTestDvar->current.string && !strcmp(s_ikTestDvar->current.string, "hide"))
        return;
    R_AddDObjToScene(obj, &a.pose, kArmHandle[1], 0x400004u, lighting, 0.0f, 0.0f, 0.0f, 0.0f, -1, -1, nullptr, nullptr, 0.0f, 1.0f);
}

void AddArms(int localClientNum)
{
    if (StereoMode() == 2 && !TwoArmModelsDvar()->current.enabled)
    {
        AddArmsIk(localClientNum);
        return;
    }
    s_ikActive = false;
    const XModel *model = ArmsModel(localClientNum);
    for (int h = 0; h < 2; ++h)
    {
        ArmObj &a = s_arm[h];
        // (the right hand holding the game's gun: its arm is the game's own, but in the headset, where those are hidden)
        const bool want = model && s_have && s_in.hand[h].tracked && (ArmShowDvar()->current.integer & (1 << h)) &&
                          !(h == 1 && s_gameModelHand == 1 && StereoMode() != 2);
        if (!want)
        {
            FreeArm(localClientNum, h);
            continue;
        }
        DObj *obj = Com_GetClientDObj(kArmHandle[h], localClientNum);
        if (a.model != model || !obj)
        {
            FreeArm(localClientNum, h);
            DObjModel_s dm = {};
            dm.model = (XModel *)model;
            obj = Com_ClientDObjCreate(&dm, 1, nullptr, kArmHandle[h], localClientNum);
            if (!obj)
                continue;
            a.model = model;
            a.ok = true;
            memset(&a.pose, 0, sizeof(a.pose));
            a.pose.eType = 21;
            a.pose.localClientNum = (unsigned char)localClientNum;
            // everything but this side's forearm and hand hidden
            unsigned bits[5] = {};
            int shown = 0;
            a.wrist = 0;
            // the other arm hidden (its bones: hiding the body's bones would hide this arm's skin, which shares them)
            a.elbow = a.knuckle = a.otherRoot = a.clavicle = a.thumb = a.tag = 0;
            for (int b = 0; b < model->numBones && b < 160; ++b)
            {
                const char *n = BoneName(model, b);
                const bool mine = SideBone(n, h == 0);
                const bool other = SideBone(n, h != 0);
                // (the arms are one surface: hiding a bone hides both; the other arm is moved away instead, below)
                (void)other;
                if (mine)
                    ++shown;
                if (!strcmp(n, h == 0 ? "j_clavicle_ri" : "j_clavicle_le") ||
                    (!a.otherRoot && !strcmp(n, h == 0 ? "j_shoulder_ri" : "j_shoulder_le")))
                    a.otherRoot = (unsigned char)b;
                if (!strcmp(n, h == 0 ? "j_wrist_le" : "j_wrist_ri"))
                    a.wrist = (unsigned char)b;
                else if (!strcmp(n, h == 0 ? "j_elbow_le" : "j_elbow_ri"))
                    a.elbow = (unsigned char)b;
                else if (!strcmp(n, h == 0 ? "j_clavicle_le" : "j_clavicle_ri"))
                    a.clavicle = (unsigned char)b;
                else if (!strcmp(n, h == 0 ? "j_thumb_le_1" : "j_thumb_ri_1"))
                    a.thumb = (unsigned char)b;
                else if (!strcmp(n, h == 0 ? "tag_weapon_left" : "tag_weapon") ||
                         (h == 1 && !a.tag && !strcmp(n, "tag_weapon_right")))
                    a.tag = (unsigned char)b;
                else if (!strcmp(n, h == 0 ? "j_mid_le_1" : "j_mid_ri_1"))
                    a.knuckle = (unsigned char)b;
                else if (!a.knuckle && !strcmp(n, h == 0 ? "j_index_le_1" : "j_index_ri_1"))
                    a.knuckle = (unsigned char)b;
            }
            if (!ArmHideDvar()->current.enabled)
                memset(bits, 0, sizeof(bits));
            DObjSetHidePartBits(obj, bits);
            {
                // (testing: the rig's hierarchy, bone<parent)
                std::string tree;
                for (int b = 0; b < model->numBones && b < 160; ++b)
                {
                    const int parent = b < model->numRootBones ? -1 : b - model->parentList[b - model->numRootBones];
                    tree += " ";
                    tree += BoneName(model, b);
                    tree += "<";
                    tree += parent >= 0 ? BoneName(model, parent) : "-";
                }
                Com_Printf(8, "[vr] arm rig (%d surfaces):%s\n", (int)model->numsurfs, tree.c_str());
            }
            {
                std::string tags;
                for (int b = 0; b < model->numBones && b < 160; ++b)
                {
                    const char *n = BoneName(model, b);
                    if (!strncmp(n, "tag_", 4) || strstr(n, "wrist_") || strstr(n, "mid_le_1") || strstr(n, "mid_ri_1") ||
                        strstr(n, "thumb_le_1") || strstr(n, "thumb_ri_1"))
                    {
                        const DObjAnimMat &bm = XModelGetBasePose(model)[b];
                        char buf[160];
                        snprintf(buf, sizeof(buf), " %s(%.1f %.1f %.1f q %.2f %.2f %.2f %.2f)", n, bm.trans[0], bm.trans[1],
                                 bm.trans[2], bm.quat[0], bm.quat[1], bm.quat[2], bm.quat[3]);
                        tags += buf;
                    }
                }
                Com_Printf(8, "[vr] arm tags:%s\n", tags.c_str());
            }
            Com_Printf(8, "[vr] %s arm: %s, %d bones (%d shown), wrist %d (%s)\n", h == 0 ? "left" : "right",
                       (const char *)model->name, (int)model->numBones, shown, (int)a.wrist, BoneName(model, a.wrist));
        }
        // placed by two directions, whatever the rig's bone axes: the hand (wrist to middle knuckle) along the
        // controller, the forearm (wrist to elbow) from the controller back and down towards the player's shoulder;
        // the wrist a little behind the grip (vr_armOffset)
        const DObjAnimMat *base = XModelGetBasePose(model);
        const float *pw0 = base[a.wrist].trans, *pe = base[a.elbow].trans, *pk = base[a.knuckle].trans;
        // the headset: forearms only, the upper arm folded into the elbow (DoControllers: the shoulder and the elbow
        // pulled back onto the clavicle), so everything from the elbow down sits further up the model by
        // clavicle - elbow; placed by that (the upper arm, from the elbow back to a shoulder by the camera, read as a
        // second pair of arms)
        float shift[3] = { 0.0f, 0.0f, 0.0f };
        if (UpperArmsFolded() && a.clavicle && a.elbow)
            for (int k = 0; k < 3; ++k)
                shift[k] = base[a.clavicle].trans[k] - pe[k];
        const float pw[3] = { pw0[0] + shift[0], pw0[1] + shift[1], pw0[2] + shift[2] };
        float am_[3] = { pe[0] - pw[0], pe[1] - pw[1], pe[2] - pw[2] };
        float bm_[3] = { pk[0] - pw[0], pk[1] - pw[1], pk[2] - pw[2] };
        HandView vfh = s_out.hands[h];
        if (vfh.foreHeld)
            vfh.pose = vfh.handPose; // (a gun held by its forend: the arm goes to the hand on the forend)
        const HandView &v = vfh;
        float ah[3][3], ph[3];
        RotToWorldAxes(v.pose.rot, ah);
        ToWorld(v.pose.pos, ph);
        // the shoulder: beside and below the head (tracking space), the elbow hanging below the line to it
        float side[3];
        const float kSide[3] = { h == 0 ? -0.17f : 0.17f, -0.22f, 0.04f };
        RotateByQuat(s_in.head.rot, kSide, side);
        float toShoulder[3] = { s_in.head.pos[0] + side[0] - v.pose.pos[0], s_in.head.pos[1] + side[1] - v.pose.pos[1],
                                s_in.head.pos[2] + side[2] - v.pose.pos[2] };
        const float tl = sqrtf(toShoulder[0] * toShoulder[0] + toShoulder[1] * toShoulder[1] + toShoulder[2] * toShoulder[2]);
        if (tl < 1e-4f)
            continue;
        for (float &c : toShoulder)
            c /= tl;
        toShoulder[1] -= 0.5f;
        float aw_[3];
        DirToWorld(toShoulder, aw_);
        float bw_[3] = { ah[0][0], ah[0][1], ah[0][2] };
        // orthonormal frames from (forearm, hand) in the model and in the world; the model's axes map one to the other
        auto frame = [](float x[3], float y[3], float f[3][3]) -> bool {
            float l = sqrtf(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
            if (l < 1e-5f)
                return false;
            for (int k = 0; k < 3; ++k)
                f[0][k] = x[k] / l;
            const float d = y[0] * f[0][0] + y[1] * f[0][1] + y[2] * f[0][2];
            for (int k = 0; k < 3; ++k)
                f[1][k] = y[k] - d * f[0][k];
            l = sqrtf(f[1][0] * f[1][0] + f[1][1] * f[1][1] + f[1][2] * f[1][2]);
            if (l < 1e-5f)
                return false;
            for (int k = 0; k < 3; ++k)
                f[1][k] /= l;
            f[2][0] = f[0][1] * f[1][2] - f[0][2] * f[1][1];
            f[2][1] = f[0][2] * f[1][0] - f[0][0] * f[1][2];
            f[2][2] = f[0][0] * f[1][1] - f[0][1] * f[1][0];
            return true;
        };
        float fm[3][3], fw[3][3];
        if (StereoMode() == 2 && a.thumb && a.knuckle)
        {
            // the headset: the hand rigidly on the controller, turned as it is turned (the forearm follows the
            // hand): the model's hand (wrist to middle knuckle, and the thumb's side) onto the controller's (its
            // forward, and the thumb's side: the left of a right hand, the right of a left one, and a little up)
            const float *pt = base[a.thumb].trans;
            float mt[3] = { pt[0] + shift[0] - pw[0], pt[1] + shift[1] - pw[1], pt[2] + shift[2] - pw[2] };
            float wt[3];
            const float sideSign = h == 1 ? 1.0f : -1.0f;
            for (int k = 0; k < 3; ++k)
                wt[k] = ah[1][k] * sideSign + ah[2][k] * 0.5f;
            // (the fingers along a gun's grip, a little down from its barrel)
            const float kDown = 0.45f;
            for (int k = 0; k < 3; ++k)
                bw_[k] = ah[0][k] * cosf(kDown) - ah[2][k] * sinf(kDown);
            if (!frame(bm_, mt, fm) || !frame(bw_, wt, fw))
                continue;
        }
        else if (!frame(am_, bm_, fm) || !frame(aw_, bw_, fw))
            continue;
        float am[3][3]; // the model's axes in the world: am[j] = sum_i fw[i] * fm[i][j]
        for (int j2 = 0; j2 < 3; ++j2)
            for (int k = 0; k < 3; ++k)
                am[j2][k] = fw[0][k] * fm[0][j2] + fw[1][k] * fm[1][j2] + fw[2][k] * fm[2][j2];
        const float *corr = ArmOffsetDvar()->current.vector;
        float wristW[3];
        for (int k = 0; k < 3; ++k)
            wristW[k] = ph[k] - ah[0][k] * corr[0] + ah[1][k] * (h == 0 ? corr[1] : -corr[1]) + ah[2][k] * corr[2];
        for (int k = 0; k < 3; ++k)
            a.pose.origin[k] = wristW[k] - (pw[0] * am[0][k] + pw[1] * am[1][k] + pw[2] * am[2][k]);
        if (StereoMode() == 2 && a.thumb && a.knuckle)
        {
            // the palm (halfway from the wrist to the knuckles) where the controller's grip is, and where a gun in
            // this hand has its grip (AddHandGuns, WeaponPlacement: the gun's origin there, vr_gunOffset from it):
            // the hand on the controller and on the gun it holds
            const float *g = GunOffsetDvar()->current.vector;
            float P[3], palm[3];
            for (int k = 0; k < 3; ++k)
            {
                P[k] = ph[k] + ah[0][k] * g[0] + ah[1][k] * g[1] + ah[2][k] * g[2];
                palm[k] = pw[k] + (pk[k] + shift[k] - pw[k]) * 0.5f;
            }
            for (int k = 0; k < 3; ++k)
                a.pose.origin[k] = P[k] - (palm[0] * am[0][k] + palm[1] * am[1][k] + palm[2] * am[2][k]);
        }
        AxisToAngles(am, a.pose.angles);
        if (h == 1 && s_gameModelHand == 1 && StereoMode() == 2 && !(a.thumb && a.knuckle))
        {
            // the game's gun in this hand: the arm where the game's own arms would be (the gun sits on their
            // tag_weapon), so the hand closes on its grip
            float vo[3], va[3][3];
            bool hide = false;
            if (WeaponPlacement(s_viewOrg, s_viewAxis, vo, va, &hide) && !hide)
            {
                for (int k = 0; k < 3; ++k)
                    vo[k] -= shift[0] * va[0][k] + shift[1] * va[1][k] + shift[2] * va[2][k];
                Vec3Copy(vo, a.pose.origin);
                AxisToAngles(va, a.pose.angles);
            }
        }
        DObjLock(obj);
        DObjClearSkel(obj);
        DObjUnlock(obj);
        // the fingers: the model's own pose is a grip on a gun; holding anything it stays, an empty hand opens as the
        // grip is let go and closes past it into a fist as it is squeezed (applied as the skeleton is worked out:
        // ArmControllers)
        const float sq = s_in.hand[h].squeeze;
        a.curl = v.item >= 0 ? (v.kind == ItemKind::Gun ? 0.0f : ArmCurlDvar()->current.value * 0.7f) // (a knife, a
                                                                                                    // grenade: a fist)
                             : (sq < 0.5f ? -ArmOpenDvar()->current.value * (1.0f - sq * 2.0f)
                                          : ArmCurlDvar()->current.value * (sq - 0.5f) * 2.0f);
        {
            // each finger as the controller has it: the index on the trigger, the other three on the grip, the thumb
            // resting on the stick or the buttons (or lifted); holding a gun the hand keeps the model's own grip and
            // only the index pulls; holding something small, a fist
            const float curl = ArmCurlDvar()->current.value, open = ArmOpenDvar()->current.value;
            auto fold = [&](float v) { return v < 0.5f ? -open * (1.0f - v * 2.0f) : curl * (v - 0.5f) * 2.0f; };
            const float trig = s_in.hand[h].trigger;
            bool thumb = false;
#if defined(BO1Z_HAS_OPENXR)
            thumb = StereoMode() == 2 && s_xrc.thumbTouch[h];
#endif
            if (v.item >= 0 && v.kind == ItemKind::Gun)
            {
                // (the model's rest pose is an open hand: wrapped round the grip, the index on the trigger)
                a.curlIndex = curl * (1.0f + 0.8f * trig);
                a.curlGrip = curl * 2.2f;
                a.curlThumb = curl * 1.2f;
            }
            else if (v.item >= 0)
                a.curlIndex = a.curlGrip = a.curlThumb = curl * 0.7f;
            else
            {
                a.curlIndex = fold(trig);
                a.curlGrip = fold(sq);
                a.curlThumb = thumb ? curl * 0.6f : -open * 0.5f;
                if (v.hold > 0.0f)
                {
                    // on a gun's foregrip: the fingers wrap the handguard, resting (a soft hold) or closed (firm)
                    const float wrap = curl * (v.firmHold ? 0.85f : 0.45f) * v.hold;
                    a.curlGrip = std::max(a.curlGrip * (1.0f - v.hold), wrap);
                    a.curlIndex = std::max(a.curlIndex * (1.0f - v.hold), wrap * 0.8f);
                    a.curlThumb = std::max(a.curlThumb * (1.0f - v.hold), curl * 0.4f * v.hold);
                }
            }
            if (StereoMode() != 2)
                a.curlIndex = a.curlGrip = a.curlThumb = a.curl;
        }
        static int s_n;
        if (++s_n % 600 == 1)
            Com_Printf(8, "[vr] %s arm at %.0f %.0f %.0f angles %.0f %.0f %.0f (wrist %.1f %.1f %.1f; view %.0f %.0f %.0f)\n",
                       h == 0 ? "left" : "right", a.pose.origin[0], a.pose.origin[1], a.pose.origin[2], a.pose.angles[0],
                       a.pose.angles[1], a.pose.angles[2], pw[0], pw[1], pw[2], s_viewOrg[0], s_viewOrg[1],
                       s_viewOrg[2]);
        {
            // (testing: vr_armHideTest hides the bones whose names contain it, to see which part of the mesh is which)
            static const dvar_s *s_hideTest;
            if (!s_hideTest)
                s_hideTest = _Dvar_RegisterString("vr_armHideTest", "", 0, "VR testing: arm bones to hide (a name part)");
            const char *ht = s_hideTest->current.string;
            if (ht && *ht)
            {
                unsigned hb[5] = {};
                for (int b = 0; b < model->numBones && b < 160; ++b)
                    if (strstr(BoneName(model, b), ht))
                        hb[b >> 5] |= 0x80000000u >> (b & 31);
                DObjSetHidePartBits(obj, hb);
            }
        }
        a.obj = obj;
        // the skeleton worked out here, with this pose (the scene asks the controllers about its own copies, which
        // aren't known as the arms'; it uses this one, already made this frame)
        {
            int all[5] = { -1, -1, -1, -1, -1 };
            CG_DObjCalcPose(&a.pose, obj, all);
        }
        float lighting[3] = { a.pose.origin[0], a.pose.origin[1], a.pose.origin[2] };
        R_AddDObjToScene(obj, &a.pose, kArmHandle[h], 0x400004u, lighting, 0.0f, 0.0f, 0.0f, 0.0f, -1, -1, nullptr, nullptr,
                         0.0f, 1.0f);
    }
}

void BuildDrawList()
{
    s_draw.clear();
    auto add = [](const XModel *m, const Pose &p) {
        if (!m || s_draw.size() >= 64)
            return;
        DrawItem d;
        d.model = m;
        ToWorld(p.pos, d.pos);
        float axis[3][3];
        RotToWorldAxes(p.rot, axis);
        AxisToQuat(axis, d.quat);
        s_draw.push_back(d);
    };
    auto addKnife = [](const XModel *m, const Pose &p) {
        // a knife in a hammer grip: its handle in the fist (held at its middle), its blade straight out ahead of the
        // hand, tipped up a little (a jab goes where the hand points, a swipe leads with the edge), the edge down.
        // Which end is the blade: the thinner one (measured once from its vertices; else the end away from the
        // model's origin)
        if (!m || s_draw.size() >= 64)
            return;
        struct KnifeShape
        {
            int la, wb, wc;
            float sign, held[3];
        };
        static std::map<const XModel *, KnifeShape> s_shapes;
        auto f = s_shapes.find(m);
        if (f == s_shapes.end())
        {
            KnifeShape ks;
            float mins[3], maxs[3];
            XModelGetBounds(m, mins, maxs);
            float ext[3];
            for (int i = 0; i < 3; ++i)
                ext[i] = maxs[i] - mins[i];
            ks.la = ext[0] >= ext[1] && ext[0] >= ext[2] ? 0 : ext[1] >= ext[2] ? 1 : 2;
            ks.wb = (ks.la + 1) % 3;
            ks.wc = (ks.la + 2) % 3;
            if (ext[ks.wc] > ext[ks.wb])
                std::swap(ks.wb, ks.wc); // (wb: the blade's width, wc: its thickness)
            ks.sign = maxs[ks.la] >= -mins[ks.la] ? 1.0f : -1.0f;
            // each end's thickness (its last third): the blade's the thinner
            float tlo[2] = { 1e9f, 1e9f }, thi[2] = { -1e9f, -1e9f };
            XSurface *surfs = nullptr;
            const int n = XModelGetSurfaces(m, &surfs, 0);
            int cnt = 0;
            for (int si = 0; surfs && si < n; ++si)
            {
                const GfxPackedVertex *vx = surfs[si].verts0;
                for (int k = 0; vx && k < surfs[si].vertCount; ++k, ++cnt)
                {
                    const float a = (vx[k].xyz[ks.la] - mins[ks.la]) / std::max(0.01f, ext[ks.la]);
                    const int e = a < 0.33f ? 0 : a > 0.67f ? 1 : -1;
                    if (e < 0)
                        continue;
                    tlo[e] = std::min(tlo[e], vx[k].xyz[ks.wc]);
                    thi[e] = std::max(thi[e], vx[k].xyz[ks.wc]);
                }
            }
            if (cnt > 16 && thi[0] > tlo[0] && thi[1] > tlo[1])
                ks.sign = thi[1] - tlo[1] < thi[0] - tlo[0] ? 1.0f : -1.0f; // (the blade toward the thinner end)
            for (int i = 0; i < 3; ++i)
                ks.held[i] = (mins[i] + maxs[i]) * 0.5f;
            // the handle: about the last 40% of it; held at its middle
            const float handleEnd = ks.sign > 0.0f ? mins[ks.la] : maxs[ks.la];
            ks.held[ks.la] = handleEnd + ks.sign * 0.2f * ext[ks.la];
            Com_Printf(8, "[vr] knife %s: %.1f in long, the blade toward %s%c\n", (const char *)m->name, ext[ks.la],
                       ks.sign > 0.0f ? "+" : "-", "xyz"[ks.la]);
            f = s_shapes.emplace(m, ks).first;
        }
        const KnifeShape &ks = f->second;
        float axis[3][3];
        RotToWorldAxes(p.rot, axis); // forward, left, up
        // a reverse grip: the handle through the fist as a pistol's grip goes, the blade out of its bottom (KnifeBlade)
        float blade[3], edge[3];
        KnifeBlade(axis, blade, edge);
        float dir[3][3];
        for (int k = 0; k < 3; ++k)
        {
            dir[ks.la][k] = blade[k] * ks.sign;
            dir[ks.wb][k] = edge[k];
        }
        const float cyc = (ks.wb == (ks.la + 1) % 3) ? 1.0f : -1.0f;
        dir[ks.wc][0] = cyc * (dir[ks.la][1] * dir[ks.wb][2] - dir[ks.la][2] * dir[ks.wb][1]);
        dir[ks.wc][1] = cyc * (dir[ks.la][2] * dir[ks.wb][0] - dir[ks.la][0] * dir[ks.wb][2]);
        dir[ks.wc][2] = cyc * (dir[ks.la][0] * dir[ks.wb][1] - dir[ks.la][1] * dir[ks.wb][0]);
        DrawItem d;
        d.model = m;
        ToWorld(p.pos, d.pos);
        for (int i = 0; i < 3; ++i)
            for (int k = 0; k < 3; ++k)
                d.pos[k] -= ks.held[i] * dir[i][k];
        AxisToQuat(dir, d.quat);
        s_draw.push_back(d);
    };
    auto addItem = [&](ItemKind kind, int data, const Pose &p) {
        const XModel *m = ModelFor(kind, data);
        if (kind == ItemKind::Knife)
        {
            addKnife(m, p);
            return;
        }
        if (!IsRoundStack(kind, data))
        {
            add(m, p);
            return;
        }
        if (!m)
            return;
        float axis[3][3];
        RotToWorldAxes(p.rot, axis);
        for (int i = 0; i < kMagRounds && s_draw.size() < 64; ++i)
        {
            DrawItem d;
            d.model = m;
            ToWorld(p.pos, d.pos);
            float off[3];
            RoundStackOffset(i, axis, off);
            for (int k = 0; k < 3; ++k)
                d.pos[k] += off[k];
            float ra[3][3];
            RoundAxis(axis, ra);
            AxisToQuat(ra, d.quat);
            s_draw.push_back(d);
        }
    };
    for (int h = 0; h < 2; ++h)
    {
        const HandView &v = s_out.hands[h];
        // the gun in use in the right hand is the game's own animated model (with the arms); any other gun held, the
        // left-handed one in use too, is its high-detail model alone (the game's model is right-handed)
        if (v.item >= 0 && !(h == 1 && h == s_gameModelHand))
        {
            Pose p = v.pose;
            if (v.kind == ItemKind::Gun)
            {
                if (!s_handGun[h].drawn) // (drawn as its own engine object: AddHandGuns)
                    add(HeldGunModel(v.data), p);
            }
            else if (!(v.kind == ItemKind::Magazine && s_heldMag[h].drawn)) // (the gun's own magazine: AddHeldMags)
            {
                const XModel *sm = v.kind == ItemKind::Shell ? ModelFor(v.kind, v.data) : nullptr;
                if (PinchHeld(v) && s_pinchValid[h] && sm && s_draw.size() < 64)
                {
                    // a round or a shell pinched by its rear quarter, the rest of it out past the fingertips, along
                    // the way out of the hand (its long axis, the case models' y), its side to the hand's top
                    float mins[3], maxs[3];
                    XModelGetBounds(sm, mins, maxs);
                    const int la = 1;
                    const float sign = maxs[la] >= -mins[la] ? 1.0f : -1.0f;
                    const float len = maxs[la] - mins[la];
                    float held[3];
                    for (int i = 0; i < 3; ++i)
                        held[i] = (mins[i] + maxs[i]) * 0.5f;
                    held[la] = (sign > 0.0f ? mins[la] : maxs[la]) + sign * 0.25f * len;
                    float hax[3][3];
                    RotToWorldAxes(v.pose.rot, hax); // forward, left, up
                    float dir[3][3];
                    for (int k = 0; k < 3; ++k)
                        dir[1][k] = s_pinchDir[h][k] * sign;
                    // (x: the hand's up, square to the round; z completes them)
                    const float d = Vec3Dot(hax[2], dir[1]);
                    for (int k = 0; k < 3; ++k)
                        dir[0][k] = hax[2][k] - d * dir[1][k];
                    if (Vec3Normalize(dir[0]) < 1e-3f)
                        Vec3Copy(hax[1], dir[0]);
                    Vec3Cross(dir[0], dir[1], dir[2]);
                    float at[3];
                    Vec3Copy(s_pinch[h], at);
                    // near an open break-action's chamber: drawn into line with it, nose first, eased the nearer it is
                    // (the last few inches), so it goes into the bore rather than across it
                    float mouth[2][3], into[3];
                    if (h == 0 && ChamberMouths(mouth, into))
                    {
                        float nose[3];
                        for (int k = 0; k < 3; ++k)
                            nose[k] = at[k] + s_pinchDir[h][k] * 0.75f * len;
                        int best = 0;
                        float bd = 1e9f;
                        for (int i = 0; i < 2; ++i)
                        {
                            const float dd = Vec3Distance(nose, mouth[i]);
                            if (dd < bd)
                            {
                                bd = dd;
                                best = i;
                            }
                        }
                        const float x = std::max(0.0f, std::min(1.0f, 1.0f - (bd - 0.5f) / 3.5f));
                        const float tw = x * x * (3.0f - 2.0f * x);
                        if (tw > 0.0f)
                        {
                            // the aligned pose: along the bore, its nose half an inch in, held as far back as before
                            float ad[3];
                            for (int k = 0; k < 3; ++k)
                                ad[k] = dir[1][k] + (into[k] * sign - dir[1][k]) * tw;
                            Vec3Normalize(ad);
                            const float dd2 = Vec3Dot(dir[0], ad);
                            for (int k = 0; k < 3; ++k)
                                dir[0][k] -= dd2 * ad[k];
                            if (Vec3Normalize(dir[0]) < 1e-3f)
                                Vec3Copy(hax[1], dir[0]);
                            Vec3Copy(ad, dir[1]);
                            Vec3Cross(dir[0], dir[1], dir[2]);
                            float aimAt[3];
                            for (int k = 0; k < 3; ++k)
                                aimAt[k] = mouth[best][k] + into[k] * 0.5f - into[k] * 0.75f * len;
                            for (int k = 0; k < 3; ++k)
                                at[k] += (aimAt[k] - at[k]) * tw;
                        }
                    }
                    DrawItem di;
                    di.model = sm;
                    for (int k = 0; k < 3; ++k)
                        di.pos[k] = at[k] - (held[0] * dir[0][k] + held[1] * dir[1][k] + held[2] * dir[2][k]);
                    AxisToQuat(dir, di.quat);
                    s_draw.push_back(di);
                }
                else
                {
                    HeldInHand(v.kind, v.data, p);
                    if (PinchHeld(v) && s_pinchValid[h])
                    {
                        // a clip or a speedloader: at the fingertips, an inch out past them
                        float w[3];
                        for (int k = 0; k < 3; ++k)
                            w[k] = s_pinch[h][k] + s_pinchDir[h][k] * 1.0f;
                        ToTracking(w, p.pos);
                    }
                    addItem(v.kind, v.data, p);
                }
            }
        }
    }
    for (const PulledItem &p : s_out.pulling)
        addItem(p.kind, p.data, p.pose);
    if (StereoMode() == 2)
    {
        // what's carried, where it's carried (a reach finds it there): a magazine (or a round) at each hip for the
        // gun in the other hand, the frag on the chest, the tactical left of it, a mine on the belt, the knife in its
        // sheath. The zones turn with the body
        const float yaw = s_body.TorsoYaw();
        Pose zp;
        // (turned by the body's yaw about up: OpenXR's y)
        zp.rot[0] = 0.0f;
        zp.rot[1] = sinf(yaw * 0.5f);
        zp.rot[2] = 0.0f;
        zp.rot[3] = cosf(yaw * 0.5f);
        // (testing: vr_bodyGearHide hides some: 1 the hips' magazines, 2 the frag, 4 the tactical, 8 the mine, 16 the
        // knife)
        static const dvar_s *hideGear;
        if (!hideGear)
            hideGear = _Dvar_RegisterInt("vr_bodyGearHide", 0, 0, 31, 0, "VR testing: hide body gear (1 hip magazines, 2 frag, 4 tactical, 8 mine, 16 knife)");
        const int hide = hideGear->current.integer;
        auto at = [&](Body::Zone z, ItemKind kind, int data) {
            const int bit = z == Body::ZoneHipLeft || z == Body::ZoneHipRight ? 1 : z == Body::ZoneChest ? 2 : z == Body::ZoneChestLeft ? 4 : 8;
            if (hide & bit)
                return;
            s_body.ZonePoint(s_in.head, z, zp.pos);
            const size_t first = s_draw.size();
            // (on the vest: no bigger than a pouch, about five inches: a monkey bomb's or a Gersh device's model is
            // a hand-held prop's size and stood in front of the eyes)
            auto pouchSize = [&]() {
                if (kind != ItemKind::Grenade)
                    return;
                for (size_t i = first; i < s_draw.size(); ++i)
                {
                    float mins[3], maxs[3];
                    XModelGetBounds(s_draw[i].model, mins, maxs);
                    const float ext = std::max(maxs[0] - mins[0], std::max(maxs[1] - mins[1], maxs[2] - mins[2]));
                    if (ext > 3.5f)
                        s_draw[i].scale = 3.5f / ext;
                }
            };
            // a box magazine (a cell, a speedloader): the gun's own, as it's carried (vr_hipMagModel 0: the old prop)
            static const dvar_s *s_hipMagModel;
            if (!s_hipMagModel)
                s_hipMagModel = _Dvar_RegisterBool("vr_hipMagModel", 1, 1u,
                                                   "VR: the hips' magazines drawn as the gun's own magazine part, true size");
            if (kind == ItemKind::Magazine && s_hipMagModel->current.enabled &&
                DrawHipMag(z == Body::ZoneHipLeft ? 0 : 1, data, zp))
                return;
            addItem(kind, data, zp);
            pouchSize();
        };
        for (int h = 0; h < 2; ++h)
        {
            const HandView &v = s_out.hands[h];
            if (v.item >= 0 && v.kind == ItemKind::Gun && v.data >= 0 && v.data < 3 &&
                s_in.reload[v.data] != ReloadType::Cell)
                at(h == 1 ? Body::ZoneHipLeft : Body::ZoneHipRight,
                   ReloadUsesShells(s_in.reload[v.data]) ? ItemKind::Shell : ItemKind::Magazine, v.data);
        }
        // the hips' holstered pistols: muzzle down, the grip back and a little up, on the outside of the hip
        for (const HolsterView &hv : s_out.holstered)
        {
            if ((hv.zone != Body::ZoneHipRight && hv.zone != Body::ZoneHipLeft) || hv.slot < 0 || hv.slot > 2 || (hide & 1))
                continue;
            const int hw = hv.dwLeft ? s_slotLeftWeapon[hv.slot] : s_slotWeapon[hv.slot];
            const WeaponDef *hd = hw > 0 ? BG_GetWeaponDef((unsigned)hw) : nullptr;
            const XModel *hm = hd && hd->worldModel && hd->worldModel[0] ? (const XModel *)hd->worldModel[0] : nullptr;
            if (!hm || s_draw.size() >= 64)
                continue;
            const bool rightHip = hv.zone == Body::ZoneHipRight;
            // (the hand's frame for the model: its x the body's right, its y (the slide's top) ahead and a little up,
            // its z up and a little back: the barrel (-z) down and a little forward, the grip back)
            const float tilt = 0.26f;
            const float X[3] = { 1.0f, 0.0f, 0.0f };
            const float Y[3] = { 0.0f, sinf(tilt), -cosf(tilt) };
            const float Z[3] = { 0.0f, cosf(tilt), sinf(tilt) };
            float hq[4], q[4];
            QuatFromAxes(X, Y, Z, hq);
            {
                const float *a = zp.rot, *b = hq;
                q[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
                q[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
                q[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
                q[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
            }
            Pose hp;
            s_body.ZonePoint(s_in.head, (Body::Zone)hv.zone, hp.pos);
            // (out from the hip's side, a little lower than the pouch)
            const float side[3] = { rightHip ? 0.05f : -0.05f, -0.04f, 0.02f };
            float sw[3];
            RotateByQuat(zp.rot, side, sw);
            for (int k = 0; k < 3; ++k)
                hp.pos[k] += sw[k];
            memcpy(hp.rot, q, sizeof(q));
            add(hm, hp);
        }
        if (s_in.grenades > 0)
            at(Body::ZoneChest, ItemKind::Grenade, 0);
        if (s_in.tacticals > 0)
            at(Body::ZoneChestLeft, ItemKind::Grenade, 1);
        if (s_in.mines > 0)
            at(Body::ZoneBelt, ItemKind::Grenade, 2);
        if (!(s_out.hands[0].item >= 0 && s_out.hands[0].kind == ItemKind::Knife) &&
            !(s_out.hands[1].item >= 0 && s_out.hands[1].kind == ItemKind::Knife) && !(hide & 16))
        {
            // the knife in its sheath on the vest: handle up, blade down, flat against the chest (as held its point
            // is ahead (-z) and its flat to the side (x): the point turned down, the flat out to the front)
            const float kx[3] = { 0.0f, 0.0f, -1.0f }, ky[3] = { -1.0f, 0.0f, 0.0f }, kz[3] = { 0.0f, 1.0f, 0.0f };
            float sheath0[4], sheath[4], q[4];
            QuatFromAxes(kx, ky, kz, sheath0);
            {
                // (the knife's model lay across the body that way, its blade to the left: turned a quarter about the
                // body's forward, the blade down along the body, vr_knifeSheathRoll degrees)
                static const dvar_s *s_sheathRoll;
                if (!s_sheathRoll)
                    s_sheathRoll = _Dvar_RegisterFloat("vr_knifeSheathRoll", 90.0f, -180.0f, 180.0f, 0,
                                                       "VR: the knife's sheath turned about the body's forward, degrees");
                const float hr = s_sheathRoll->current.value * 3.14159265f / 360.0f;
                const float rz[4] = { 0.0f, 0.0f, sinf(hr), cosf(hr) };
                const float *a = rz, *b = sheath0;
                sheath[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
                sheath[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
                sheath[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
                sheath[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
            }
            {
                const float *a = zp.rot, *b = sheath; // (the body's turn, then the sheath's)
                q[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
                q[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
                q[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
                q[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
            }
            Pose kp;
            s_body.ZonePoint(s_in.head, Body::ZoneKnife, kp.pos);
            memcpy(kp.rot, q, sizeof(q));
            addItem(ItemKind::Knife, 0, kp);
        }
    }
}
} // namespace

// ---------------------------------------------------------------------------------------------------------------
// the game's use hint up now: the player state's own (the client copies it only while drawing its flat HUD, which
// the headset doesn't draw; copied here for the use string)
bool UseHintUp(cg_s *cg)
{
    const playerState_s &ps = cg->predictedPlayerState;
    if (!ps.cursorHint || ps.cursorHintString < 0)
        return false;
    CG_UpdateCursorHints(cg);
    return cg->cursorHintString >= 0;
}

// where the game's use hint's thing is: its trigger's box with the server running here (triggers aren't sent to the
// client), else the client's entity around its origin; nothing when it's far or behind the view
bool UseHintBounds(int localClientNum, int ent, float lo[3], float hi[3])
{
    if (ent < 0 || ent >= 2046)
        return false;
    bool have = false;
    if (com_sv_running && com_sv_running->current.enabled)
    {
        const gentity_s *g = &g_entities[ent];
        if (g->r.inuse)
        {
            Vec3Copy(g->r.absmin, lo);
            Vec3Copy(g->r.absmax, hi);
            have = hi[0] > lo[0] && hi[2] >= lo[2];
        }
    }
    if (!have && ent < 1022)
    {
        const centity_s *cent = CG_GetEntity(localClientNum, (unsigned)ent);
        if (!cent || (!cent->pose.origin[0] && !cent->pose.origin[1] && !cent->pose.origin[2]))
            return false;
        for (int k = 0; k < 3; ++k)
        {
            lo[k] = cent->pose.origin[k] - 8.0f;
            hi[k] = cent->pose.origin[k] + 8.0f;
        }
        hi[2] += 8.0f;
        have = true;
    }
    if (!have)
        return false;
    const float c[3] = { (lo[0] + hi[0]) * 0.5f - s_viewOrg[0], (lo[1] + hi[1]) * 0.5f - s_viewOrg[1],
                         (lo[2] + hi[2]) * 0.5f - s_viewOrg[2] };
    const float dist2 = c[0] * c[0] + c[1] * c[1] + c[2] * c[2];
    return dist2 < 160.0f * 160.0f && Vec3Dot(c, s_viewAxis[0]) > 4.0f;
}

// the headset's HUD in the world: each gun's name and ammo beside it, a crosshair where it points, the player's points
// and health on the left wrist when it's looked at
std::mutex s_uiMx;
std::vector<VrUiText> s_uiTexts, s_uiTextsBuild;
std::vector<VrUiLine> s_uiLines, s_uiLinesBuild;

void UiText(const float pos[3], const float right[3], const float up[3], float pxInches, const float color[4],
            const char *text, bool centred)
{
    VrUiText t;
    snprintf(t.text, sizeof(t.text), "%s", text);
    memcpy(t.color, color, sizeof(t.color));
    for (int k = 0; k < 3; ++k)
    {
        t.right[k] = right[k] * pxInches;
        t.up[k] = up[k] * pxInches;
        t.pos[k] = pos[k];
    }
    if (centred)
    {
        // (the font's glyphs: about 8 pixels wide, 12 high)
        const float w = (float)strlen(t.text) * 8.0f, h = 12.0f;
        for (int k = 0; k < 3; ++k)
            t.pos[k] -= t.right[k] * w * 0.5f - t.up[k] * h * 0.5f;
    }
    s_uiTextsBuild.push_back(t);
}

void UiLine(const float a[3], const float b[3], const float color[4])
{
    VrUiLine l;
    memcpy(l.a, a, sizeof(l.a));
    memcpy(l.b, b, sizeof(l.b));
    memcpy(l.color, color, sizeof(l.color));
    s_uiLinesBuild.push_back(l);
}

// hits taken (the game's damage feedback): where each came from (a world direction, level), when, how hard; drawn as
// red marks round the view toward it, fading
struct DamageMark
{
    float dir[3];
    int at;
    float hard;
};
DamageMark s_dmg[4];
int s_dmgNext;

// a hand striking: the knife's blade, a fist, a gun swung, traced each frame from where its striking point was to where
// it is when it moves fast enough; what it meets is hit there (the server: G_VrMelee), the knife's blood at that very
// place, and shoved
void VrStrikes(int localClientNum)
{
    static float s_prev[2][3];
    static bool s_have[2];
    static unsigned s_prevAt, s_lastHit[2];
    const unsigned now = Sys_Milliseconds();
    const float dt = s_prevAt ? std::max(1u, now - s_prevAt) / 1000.0f : 0.0f;
    s_prevAt = now;
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    for (int h = 0; h < 2; ++h)
    {
        const HandView &v = s_out.hands[h];
        if (!s_in.hand[h].tracked || v.onSlide || v.hold > 0.5f)
        {
            s_have[h] = false;
            continue;
        }
        int kind;
        float reach, speed;
        if (v.item < 0)
        {
            kind = 1;
            reach = 0.06f; // (the knuckles)
            speed = 2.0f;
        }
        else if (v.kind == ItemKind::Knife)
        {
            kind = 0;
            reach = kKnifeStrikeAt; // (the blade's middle: the hammer grip drawn in addKnife)
            speed = 1.0f;
        }
        else if (v.kind == ItemKind::Gun)
        {
            kind = 2;
            reach = 0.32f; // (the barrel's end)
            speed = 2.2f;
        }
        else
        {
            s_have[h] = false;
            continue;
        }
        float axis[3][3], hand[3], p[3];
        RotToWorldAxes(v.pose.rot, axis);
        ToWorld(v.pose.pos, hand);
        float dirB[3];
        if (kind == 0)
        {
            float edgeK[3];
            KnifeBlade(axis, dirB, edgeK);
        }
        else
            for (int k = 0; k < 3; ++k)
                dirB[k] = axis[0][k];
        for (int k = 0; k < 3; ++k)
            p[k] = hand[k] + dirB[k] * reach / 0.0254f;
        // a knife's whole blade cuts: its base, middle and tip each traced along where they went (and, stabbed in, the
        // blade itself from the hand out); a fist or a gun at its striking point
        static float s_prevS[2][3][3];
        const int ns = kind == 0 ? 3 : 1;
        float pts[3][3];
        for (int i = 0; i < ns; ++i)
        {
            const float f = kind == 0 ? (i == 0 ? 0.45f : i == 1 ? 1.0f : 1.6f) : 1.0f;
            for (int k = 0; k < 3; ++k)
                pts[i][k] = hand[k] + dirB[k] * reach * f / 0.0254f;
        }
        if (s_have[h] && dt > 0.0f && Vec3Distance(p, s_prev[h]) * 0.0254f / dt > speed && now - s_lastHit[h] > 250)
        {
            trace_t tr;
            float from[3], d[3], to[3];
            int hit = 1023;
            for (int i = 0; i <= ns && hit >= 1022; ++i)
            {
                if (i < ns)
                {
                    // (from a little behind where it was: a strike that began inside a zombie still meets it)
                    for (int k = 0; k < 3; ++k)
                        d[k] = pts[i][k] - s_prevS[h][i][k];
                    Vec3Normalize(d);
                    for (int k = 0; k < 3; ++k)
                    {
                        from[k] = s_prevS[h][i][k] - d[k] * 2.0f;
                        to[k] = pts[i][k];
                    }
                }
                else if (kind == 0)
                {
                    for (int k = 0; k < 3; ++k)
                    {
                        from[k] = hand[k];
                        to[k] = pts[ns - 1][k];
                        d[k] = dirB[k];
                    }
                }
                else
                    break;
                CG_LocationalTrace(&tr, from, to, cg->clientNum, 0x280E091, false, nullptr);
                hit = tr.fraction < 1.0f ? Trace_GetEntityHitId(&tr) : 1023;
            }
            if (hit >= 1022 && kind == 0)
            {
                // a knife's swing that met nothing: a zombie a little further on (reaching through a window, over a
                // barrier) is struck, the nearest within 18 inches of the blade's tip, the way the swing goes
                const float *tip = pts[ns - 1];
                float sw[3];
                for (int k = 0; k < 3; ++k)
                    sw[k] = tip[k] - s_prevS[h][ns - 1][k];
                Vec3Normalize(sw);
                float best = 18.0f * 18.0f, aim[3] = {};
                for (int i = 0; i < 1022 && i < cg_entArrayCount; ++i)
                {
                    const centity_s *c = CG_GetEntity(localClientNum, (unsigned)i);
                    if (!c || !c->nextValid || c->nextState.eType != ET_ACTOR)
                        continue;
                    // (its body: the nearest point of its upright middle to the tip)
                    float q[3] = { c->pose.origin[0], c->pose.origin[1], std::clamp(tip[2], c->pose.origin[2] + 20.0f,
                                                                                     c->pose.origin[2] + 62.0f) };
                    const float dd[3] = { q[0] - tip[0], q[1] - tip[1], q[2] - tip[2] };
                    // (toward where the blade was going, or right at it)
                    const float d2 = dd[0] * dd[0] + dd[1] * dd[1] + dd[2] * dd[2];
                    if (d2 < best && dd[0] * sw[0] + dd[1] * sw[1] + dd[2] * sw[2] > -4.0f)
                    {
                        best = d2;
                        Vec3Copy(q, aim);
                    }
                }
                if (best < 18.0f * 18.0f)
                {
                    float dl[3];
                    for (int k = 0; k < 3; ++k)
                        dl[k] = aim[k] - tip[k];
                    Vec3Normalize(dl);
                    for (int k = 0; k < 3; ++k)
                    {
                        from[k] = tip[k] - dl[k] * 4.0f;
                        to[k] = aim[k] + dl[k] * 8.0f;
                        d[k] = dl[k];
                    }
                    CG_LocationalTrace(&tr, from, to, cg->clientNum, 0x280E091, false, nullptr);
                    hit = tr.fraction < 1.0f ? Trace_GetEntityHitId(&tr) : 1023;
                    if (hit < 1022)
                        Com_Printf(8, "[vr] knife reached entity %d (%.0f in from the tip)\n", hit, sqrtf(best));
                }
            }
            float mid[3];
            Vec3Copy(p, mid);
            if (hit < 1022)
                Vec3Copy(to, p); // (the strike's line: the one that met it)
            if (hit < 1022 && hit != cg->clientNum)
            {
                s_lastHit[h] = now;
                char cmd[160];
                snprintf(cmd, sizeof(cmd), "bo1_vrmelee %d %.1f %.1f %.1f %.1f %.1f %.1f", kind, from[0], from[1], from[2],
                         p[0], p[1], p[2]);
                CL_AddReliableCommand(localClientNum, cmd);
                float at[3];
                for (int k = 0; k < 3; ++k)
                    at[k] = from[k] + (p[k] - from[k]) * tr.fraction;
                if (kind == 0 && cgMedia.fxKnifeBlood)
                {
                    // the blood where the blade went in, spraying back along the cut
                    float fx[3][3];
                    for (int k = 0; k < 3; ++k)
                        fx[0][k] = -d[k];
                    PerpendicularVector(fx[0], fx[1]);
                    Vec3Cross(fx[0], fx[1], fx[2]);
                    FX_PlayOrientedEffect(localClientNum, cgMedia.fxKnifeBlood, cg->time, at, fx);
                }
#if defined(BO1Z_HAS_OPENXR)
                if (StereoMode() == 2)
                    bo1xr::Haptic(h, kind == 0 ? 0.7f : 1.0f, 0.08f);
#endif
                Com_Printf(8, "[vr] hand %d %s struck entity %d (part %d)\n", h,
                           kind == 0 ? "knife" : kind == 1 ? "fist" : "gun", hit, (int)tr.partGroup);
            }
            Vec3Copy(mid, p);
        }
        Vec3Copy(p, s_prev[h]);
        for (int i = 0; i < ns; ++i)
            Vec3Copy(pts[i], s_prevS[h][i]);
        s_have[h] = true;
    }
}

// the game's use (a wall weapon, a door, the box, its weapon, a power switch) by reaching for it: with the game's use
// hint up (the player at one and facing it), an empty hand held out from the body and gripped holds use, as long as
// it stays gripped
bool s_useHold;

int s_useHand = 1; // the hand that last used something (a perk machine: its bottle goes into it)
unsigned s_useHandAt;
void UseByReach(int localClientNum)
{
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    const bool hint = UseHintUp(cg);
    int by = -1;
    for (int h = 0; h < 2; ++h)
    {
        const HandInput &hi = s_in.hand[h];
        const HandView &v = s_out.hands[h];
        if (!hi.tracked || v.item >= 0 || v.hold > 0.0f || v.hover >= 0 || hi.squeeze < (s_useHold ? 0.35f : 0.7f))
            continue;
        const float d[3] = { hi.grip.pos[0] - s_in.head.pos[0], hi.grip.pos[1] - s_in.head.pos[1],
                             hi.grip.pos[2] - s_in.head.pos[2] };
        if (d[0] * d[0] + d[2] * d[2] > 0.35f * 0.35f) // (held out, not at a holster)
            by = h;
    }
    const bool want = by >= 0 && (hint || s_useHold);
    if (want && !s_useHold)
    {
        Cbuf_AddText(localClientNum, "+activate\n");
        Com_Printf(8, "[vr] use by reaching (hand %d)\n", by);
        s_useHand = by;
        s_useHandAt = Sys_Milliseconds();
#if defined(BO1Z_HAS_OPENXR)
        if (StereoMode() == 2)
            bo1xr::Haptic(by, 0.5f, 0.06f);
#endif
    }
    else if (!want && s_useHold)
        Cbuf_AddText(localClientNum, "-activate\n");
    s_useHold = want;
    static bool s_hintWas;
    if (hint != s_hintWas)
    {
        const char *t = hint ? CG_GetUseString(localClientNum) : nullptr;
        float lo[3], hi[3];
        const int ent = cg->predictedPlayerState.cursorHintEntIndex;
        const bool at = hint && UseHintBounds(localClientNum, ent, lo, hi);
        Com_Printf(8, "[vr] use hint %s%s (entity %d%s)\n", hint ? "up: " : "gone", t ? t : "", ent,
                   at ? ", shown on it" : "");
        s_hintWas = hint;
    }
}

bool ManualReloads(int clientNum)
{
    // (but for Speed Cola's reload, while it runs)
    return clientNum == 0 && StereoMode() == 2 && HandsActive() && !s_autoReload && !ClassicControlsOn();
}

bool ScopeView(ScopeInfo &out)
{
    if (!s_have)
        return false;
    for (int h = 1; h >= 0; --h)
    {
        const HandView &v = s_out.hands[h];
        if (v.item < 0 || v.kind != ItemKind::Gun || v.data < 0 || v.data >= 3)
            continue;
        const int w = v.dwLeft ? s_slotLeftWeapon[v.data] : s_slotWeapon[v.data];
        const WeaponVariantDef *vd = w > 0 ? BG_GetWeaponVariantDef((unsigned)w) : nullptr;
        const WeaponDef *d = w > 0 ? BG_GetWeaponDef((unsigned)w) : nullptr;
        if (!vd || !d || !vd->overlayMaterial || vd->fAdsZoomFov1 <= 0.5f || vd->fAdsZoomFov1 > 40.0f)
            continue;
        // the gun's model and where it is: the hand's own model, or the game's (the right hand's gun in use)
        float org[3], ax[3][3];
        const XModel *xm = nullptr;
        const HandGun &g = s_handGun[h];
        if (g.drawn && g.weapon == w && g.obj)
        {
            memcpy(org, g.pose.origin, sizeof(org));
            memcpy(ax, g.axis, sizeof(ax));
            xm = d->gunXModel ? (const XModel *)d->gunXModel[g.model < 16 ? g.model : 0] : nullptr;
        }
        else if (h == 1 && s_gameModelHand == 1 && GameGunTag(org, ax, true))
            xm = d->gunXModel ? (const XModel *)d->gunXModel[0] : nullptr;
        if (!xm)
            continue;
        const ScopeGeom &sg = MeasureScope(xm, g.drawn && g.weapon == w ? g.hideBase : nullptr);
        if (!sg.ok)
            continue;
        const float ly = h == 0 && v.dwLeft ? -sg.lens[1] : sg.lens[1];
        for (int i = 0; i < 3; ++i)
            out.lens[i] = org[i] + ax[0][i] * sg.lens[0] + ax[1][i] * ly + ax[2][i] * sg.lens[2];
        memcpy(out.axis, ax, sizeof(ax));
        out.radius = sg.radius;
        out.front = sg.length;
        if (ScopeDebug() == 3)
            memcpy(out.lens, org, sizeof(org)); // (testing: the disc on the gun's origin)
        if (GunLogDvarOn())
        {
            static int s_n;
            if (s_n++ % 120 == 0)
                Com_Printf(8, "[vr] scope lens at %.1f %.1f %.1f (gun %.1f %.1f %.1f, view %.1f %.1f %.1f)\n", out.lens[0],
                           out.lens[1], out.lens[2], org[0], org[1], org[2], s_viewOrg[0], s_viewOrg[1], s_viewOrg[2]);
        }
        out.tanHalf = tanf(vd->fAdsZoomFov1 * 0.5f * 0.017453293f);
        out.reticle = true;
        return true;
    }
    return false;
}

bool HandThrows(int clientNum)
{
    return clientNum == 0 && StereoMode() == 2 && HandsActive() && !ClassicControlsOn();
}

float HingeRollSign()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_cylinderSide", 1.0f, -1.0f, 1.0f, 1u, "VR: which way a revolver's cylinder swings out (1 or -1)");
    return d->current.value < 0.0f ? -1.0f : 1.0f;
}

float GunSpreadScale()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_spread", 0.25f, 0.0f, 2.0f, 1u,
                                "VR: the guns' spread, as a share of their aimed-down-the-sights spread (0: dead on)");
    return d->current.value;
}

bool GunLogOn()
{
    return GunLogDvarOn();
}

// a hit taken: the game's damage feedback's direction (bytes of the angles; 255, 255: none). Its source: the nearest
// zombie within reach (a swipe is from arm's length), else the way the game gives
void DamageFrom(int localClientNum, int yawByte, int pitchByte, int damage)
{
    if (StereoMode() != 2)
        return;
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    const float *me = cg->predictedPlayerState.origin;
    float dir[3] = {};
    float best = 90.0f * 90.0f;
    for (int i = 0; i < 1022 && i < cg_entArrayCount; ++i)
    {
        const centity_s *c = CG_GetEntity(localClientNum, (unsigned)i);
        if (!c || !c->nextValid || c->nextState.eType != ET_ACTOR)
            continue;
        const float d[3] = { c->pose.origin[0] - me[0], c->pose.origin[1] - me[1], 0.0f };
        const float d2 = d[0] * d[0] + d[1] * d[1];
        if (d2 < best)
        {
            best = d2;
            Vec3Copy(d, dir);
        }
    }
    if (dir[0] == 0.0f && dir[1] == 0.0f && !(yawByte == 255 && pitchByte == 255))
    {
        const float yaw = yawByte / 255.0f * 360.0f * 3.14159265f / 180.0f;
        dir[0] = -cosf(yaw);
        dir[1] = -sinf(yaw);
    }
    if (Vec3Normalize(dir) < 0.01f)
        return;
    DamageMark &m = s_dmg[s_dmgNext];
    s_dmgNext = (s_dmgNext + 1) % 4;
    Vec3Copy(dir, m.dir);
    m.at = cg->time;
    m.hard = std::min(1.0f, std::max(0.3f, damage / 50.0f));
}

const dvar_s *VrFromMuzzleDvar();
bool GunRay(int clientNum, float start[3], float dir[3])
{
    if (clientNum != 0 || StereoMode() != 2 || !HandsActive() || !s_muzzleValid || !VrFromMuzzleDvar()->current.enabled)
        return false;
    const float l = sqrtf(s_barrelDir[0] * s_barrelDir[0] + s_barrelDir[1] * s_barrelDir[1] + s_barrelDir[2] * s_barrelDir[2]);
    if (l < 1e-3f)
        return false;
    Vec3Copy(s_muzzle, start);
    for (int k = 0; k < 3; ++k)
        dir[k] = s_barrelDir[k] / l;
    return true;
}

bool GunMuzzle(float out[3])
{
    if (StereoMode() != 2 || !HandsActive() || !s_muzzleValid)
        return false;
    Vec3Copy(s_muzzle, out);
    return true;
}

// the game's perk drink, held while its bottle is in a hand undrunk (1), then hurried through (2: the perk at once);
// 0 not a bottle. Never held longer than 45 s (a bottle lost)
int PerkDrinkState(const playerState_s *ps)
{
    if (!ps || ps->clientNum != 0 || StereoMode() != 2 || !HandsActive())
        return 0;
    const WeaponVariantDef *vd = ps->weapon ? BG_GetWeaponVariantDef(ps->weapon) : nullptr;
    const char *wn = vd && vd->szInternalName ? (const char *)vd->szInternalName : nullptr;
    if (!wn || !strstr(wn, "perk_bottle"))
        return 0;
    if (s_drinkRelease || !s_drinkSince || Sys_Milliseconds() - s_drinkSince > 45000)
        return 2;
    return 1;
}

bool HoldDrinkSounds(unsigned weapIndex, const WeaponDef *weapDef, const char *noteName)
{
    if (StereoMode() != 2 || !HandsActive() || !weapDef || !noteName)
        return false;
    const WeaponVariantDef *vd = BG_GetWeaponVariantDef(weapIndex);
    const char *wn = vd && vd->szInternalName ? (const char *)vd->szInternalName : nullptr;
    if (!wn || !strstr(wn, "perk_bottle"))
        return false;
    // the sound it would play: mapped from the note by the weapon, or named by it (sndnt#alias)
    unsigned alias = 0;
    if (!I_strnicmp(noteName, "sndnt#", 6))
        alias = SND_FindAliasId((char *)noteName + 6);
    else if (*weapDef->notetrackSoundMapKeys)
    {
        const unsigned sl = SL_FindLowercaseString(noteName, SCRIPTINSTANCE_SERVER);
        for (int i = 0; sl && i < 20 && weapDef->notetrackSoundMapKeys[i]; ++i)
            if (weapDef->notetrackSoundMapKeys[i] == sl && weapDef->notetrackSoundMapValues[i])
                alias = SND_FindAliasId(SL_ConvertToString(weapDef->notetrackSoundMapValues[i], SCRIPTINSTANCE_SERVER));
    }
    if (!alias)
        return false;
    cg_s *cg = CG_GetLocalClientGlobals(s_lc);
    if (cg && cg->time - s_drinkHeldAt > 20000)
        s_drinkSounds.clear(); // (an old purchase's, never drunk)
    if (cg)
        s_drinkHeldAt = cg->time;
    if (s_drinkSounds.size() < 8)
        s_drinkSounds.push_back(alias);
    Com_Printf(8, "[vr] perk bottle sound held for the drink: %s\n", noteName);
    return true;
}

// a lethal grenade's pin ring: hanging from its pin under gravity, swinging with the hand (a damped pendulum), drawn as a
// ring of lines; the other hand near it feels it (a tick), squeezes to take it and pulls the pin (the body's pull). A
// pulled pin's ring hangs from the hand that has it.
void PinRings()
{
    static float s_dir[2][3] = { { 0, -1, 0 }, { 0, -1, 0 } }, s_vel[2][3], s_prevAt[2][3];
    static bool s_near[2], s_have2[2];
    const float dt = std::max(0.004f, std::min(0.05f, s_in.dt));
    for (int h = 0; h < 2; ++h)
    {
        const HandView &v = s_out.hands[h];
        const bool grenade = v.item >= 0 && v.kind == ItemKind::Grenade && v.data == 0 && !v.pinPulled;
        const bool pin = v.item >= 0 && v.kind == ItemKind::Pin;
        if (!grenade && !pin)
        {
            s_have2[h] = false;
            continue;
        }
        // where the ring hangs from: the grenade's pin (in its hand's frame), or the hand that has the pin
        const float kPinAt[3] = { 0.0f, 0.07f, 0.0f };
        float at[3];
        if (grenade)
        {
            RotateByQuat(v.pose.rot, kPinAt, at);
            for (int k = 0; k < 3; ++k)
                at[k] += v.pose.pos[k];
        }
        else
            memcpy(at, v.pose.pos, sizeof(at));
        if (!s_have2[h])
            memcpy(s_prevAt[h], at, sizeof(at));
        // the pendulum: its direction pulled down by gravity, pushed back by the point's acceleration
        float acc[3];
        for (int k = 0; k < 3; ++k)
            acc[k] = -(at[k] - s_prevAt[h][k]) / dt * 6.0f;
        memcpy(s_prevAt[h], at, sizeof(at));
        acc[1] -= 9.8f;
        for (int k = 0; k < 3; ++k)
        {
            s_vel[h][k] += (acc[k] * 0.4f - s_vel[h][k] * 4.0f) * dt;
            s_dir[h][k] += s_vel[h][k] * dt + acc[k] * 0.02f * dt;
        }
        const float l = sqrtf(s_dir[h][0] * s_dir[h][0] + s_dir[h][1] * s_dir[h][1] + s_dir[h][2] * s_dir[h][2]);
        if (l > 1e-4f)
            for (int k = 0; k < 3; ++k)
                s_dir[h][k] /= l;
        s_have2[h] = true;
        // the pin itself: a straight cotter pin across the top of the fuse (2.2 cm, through it side to side), the ring
        // hanging from its end; a pulled pin's shaft hangs on under the ring in the hand that has it
        static const float kPinC[4] = { 0.7f, 0.7f, 0.66f, 1.0f };
        const float kRight[3] = { 1.0f, 0.0f, 0.0f };
        float hr[3];
        RotateByQuat(v.pose.rot, kRight, hr);
        if (grenade)
        {
            float a0[3], a1[3], w0[3], w1[3];
            for (int k = 0; k < 3; ++k)
            {
                a0[k] = at[k] - hr[k] * 0.011f;
                a1[k] = at[k] + hr[k] * 0.011f;
            }
            for (int t = 0; t < 2; ++t)
            {
                float o0[3], o1[3];
                for (int k = 0; k < 3; ++k)
                {
                    o0[k] = a0[k] + (t ? 0.0015f : 0.0f) * s_dir[h][k];
                    o1[k] = a1[k] + (t ? 0.0015f : 0.0f) * s_dir[h][k];
                }
                ToWorld(o0, w0);
                ToWorld(o1, w1);
                UiLine(w0, w1, kPinC);
            }
            for (int k = 0; k < 3; ++k)
                at[k] = a1[k]; // (the ring from the pin's end)
        }
        // the ring: 2.4 cm across, its centre 1.3 cm down the hang, in the plane of the hang and the hand's right
        const float r = 0.012f;
        float c[3], side[3];
        for (int k = 0; k < 3; ++k)
            c[k] = at[k] + s_dir[h][k] * 0.013f;
        memcpy(side, hr, sizeof(side));
        if (!grenade)
        {
            // (the pulled pin's shaft under its ring, bent a little at its end)
            float b0[3], b1[3], b2[3], w0[3], w1[3], w2[3];
            for (int k = 0; k < 3; ++k)
            {
                b0[k] = c[k] + s_dir[h][k] * r;
                b1[k] = b0[k] + s_dir[h][k] * 0.02f;
                b2[k] = b1[k] + s_dir[h][k] * 0.004f + hr[k] * 0.003f;
            }
            ToWorld(b0, w0);
            ToWorld(b1, w1);
            ToWorld(b2, w2);
            UiLine(w0, w1, kPinC);
            UiLine(w1, w2, kPinC);
        }
        const float sd = side[0] * s_dir[h][0] + side[1] * s_dir[h][1] + side[2] * s_dir[h][2];
        for (int k = 0; k < 3; ++k)
            side[k] -= sd * s_dir[h][k];
        const float sl = sqrtf(side[0] * side[0] + side[1] * side[1] + side[2] * side[2]);
        if (sl < 1e-4f)
            continue;
        for (int k = 0; k < 3; ++k)
            side[k] /= sl;
        static const float kRing[4] = { 0.8f, 0.8f, 0.75f, 1.0f };
        // (a split ring: two turns of wire, a hair apart)
        for (int turn = 0; turn < 2; ++turn)
        {
            float prev[3] = {};
            const float rr = r - turn * 0.0012f;
            for (int i = 0; i <= 16; ++i)
            {
                const float a = i * (2.0f * 3.14159265f / 16.0f);
                float pt[3], w[3];
                for (int k = 0; k < 3; ++k)
                    pt[k] = c[k] + (side[k] * cosf(a) + s_dir[h][k] * sinf(a)) * rr;
                ToWorld(pt, w);
                if (i)
                    UiLine(prev, w, kRing);
                memcpy(prev, w, sizeof(w));
            }
        }
        // the other (empty) hand near the ring: felt
        if (grenade)
        {
            const int o = 1 - h;
            const HandInput &oi = s_in.hand[o];
            const float d[3] = { oi.grip.pos[0] - c[0], oi.grip.pos[1] - c[1], oi.grip.pos[2] - c[2] };
            const bool nearNow = oi.tracked && s_out.hands[o].item < 0 && d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < 0.06f * 0.06f;
#if defined(BO1Z_HAS_OPENXR)
            if (nearNow && !s_near[o] && StereoMode() == 2)
                bo1xr::Haptic(o, 0.25f, 0.03f);
#endif
            s_near[o] = nearNow;
        }
    }
}

void BuildVrUi(int localClientNum)
{
    s_uiTextsBuild.clear();
    s_uiLinesBuild.clear();
    if (StereoMode() == 2 && s_have && DiegeticHud())
    {
        cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
        // facing the eyes: the head's right and up
        const float right[3] = { -s_viewAxis[1][0], -s_viewAxis[1][1], -s_viewAxis[1][2] };
        const float *up = s_viewAxis[2];
        PinRings();
        // what a hand points at to take (telekinesis): a marker over it, and what to do
        for (int h = 0; h < 2; ++h)
        {
            const int hv = s_out.hands[h].hover;
            auto it = hv >= 0 ? s_props.find(hv) : s_props.end();
            if (it == s_props.end())
                continue;
            const Prop &pr = it->second;
            float top[3] = { pr.pos[0], pr.pos[1], pr.pos[2] + 7.0f };
            const float d[3] = { top[0] - s_viewOrg[0], top[1] - s_viewOrg[1], top[2] - s_viewOrg[2] };
            const float dist = std::max(6.0f, sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
            const float sz = dist * 0.012f;
            static const float kMark[4] = { 1.0f, 0.82f, 0.3f, 1.0f };
            // a downward chevron over it
            float a[3], b[3], c[3];
            for (int k = 0; k < 3; ++k)
            {
                a[k] = top[k] - right[k] * sz + up[k] * sz;
                b[k] = top[k] - up[k] * sz * 0.3f;
                c[k] = top[k] + right[k] * sz + up[k] * sz;
            }
            UiLine(a, b, kMark);
            UiLine(b, c, kMark);
            float tp[3];
            for (int k = 0; k < 3; ++k)
                tp[k] = top[k] + up[k] * sz * 2.2f;
            const char *what = pr.kind == ItemKind::Gun        ? "GUN"
                               : pr.kind == ItemKind::Magazine ? "MAGAZINE"
                               : pr.kind == ItemKind::Grenade  ? "GRENADE"
                               : pr.kind == ItemKind::Soda     ? "PERK"
                               : pr.kind == ItemKind::Knife    ? "KNIFE"
                                                               : "ITEM";
            char line[48];
            snprintf(line, sizeof(line), "%s  -  squeeze to take", what);
            UiText(tp, right, up, dist * 0.0016f, kMark, line, true);
        }
        // the guns' labels
        static std::vector<HudLabel> labels;
        HudLabels(localClientNum, labels);
        for (const HudLabel &l : labels)
        {
            float d[3] = { l.pos[0] - s_viewOrg[0], l.pos[1] - s_viewOrg[1], l.pos[2] - s_viewOrg[2] };
            const float dist = std::max(6.0f, sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
            const float px = dist * 0.0016f; // (about 1.2 degrees a line)
            static const float kName[4] = { 1.0f, 1.0f, 1.0f, 0.9f }, kAmmo[4] = { 1.0f, 0.86f, 0.35f, 1.0f },
                               kLow[4] = { 1.0f, 0.3f, 0.25f, 1.0f };
            static const float kStep[4] = { 0.6f, 0.85f, 1.0f, 0.95f };
            float p2[3];
            Vec3Copy(l.pos, p2);
            if (l.shown)
            {
                UiText(l.pos, right, up, px, kName, l.name, true);
                for (int k = 0; k < 3; ++k)
                    p2[k] -= up[k] * px * 14.0f;
                UiText(p2, right, up, px, l.low ? kLow : kAmmo, l.ammo, true);
                for (int k = 0; k < 3; ++k)
                    p2[k] -= up[k] * px * 14.0f;
            }
            // what it needs next, by hand
            if (l.step[0])
                UiText(p2, right, up, px * 1.15f, kStep, l.step, true);
        }
        // the crosshairs, at what each gun points at
        static std::vector<AimPoint> aims;
        AimPoints(localClientNum, aims);
        if (!CrosshairDvar()->current.enabled && !s_deadshotOn) // (Deadeye Daiquiri: the crosshairs from the hip)
            aims.clear();
        for (const AimPoint &a : aims)
        {
            float d[3] = { a.pos[0] - s_viewOrg[0], a.pos[1] - s_viewOrg[1], a.pos[2] - s_viewOrg[2] };
            const float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            const float g = dist * 0.006f, len = dist * 0.012f; // (a third of a degree gap, ticks of two thirds)
            const float c[4] = { 1.0f, 1.0f, 1.0f, a.ready ? 0.9f : 0.35f };
            const float *ax[2] = { right, up };
            for (int i = 0; i < 2; ++i)
                for (float sgn : { -1.0f, 1.0f })
                {
                    float p0[3], p1[3];
                    for (int k = 0; k < 3; ++k)
                    {
                        p0[k] = a.pos[k] + ax[i][k] * sgn * g;
                        p1[k] = a.pos[k] + ax[i][k] * sgn * (g + len);
                    }
                    UiLine(p0, p1, c);
                }
        }
        // the game's use hint (a wall weapon, a door, the box, a perk): in front, a little under the eyes, and how to
        // use it here (reach out and grip, an empty hand)
        if (UseHintUp(cg))
        {
            const char *text = CG_GetUseString(localClientNum);
            if (text && *text)
            {
                char clean[256];
                size_t n = 0;
                for (const char *c = text; *c && n + 1 < sizeof(clean); ++c)
                {
                    if (*c == '^' && c[1])
                    {
                        ++c; // (colour codes)
                        continue;
                    }
                    clean[n++] = *c;
                }
                clean[n] = 0;
                // ("Hold F to buy ...": the key means nothing here, the second line says how)
                for (const char *lead : { "Hold ", "Press " })
                {
                    const char *to = strstr(clean, " to ");
                    if (!strncmp(clean, lead, strlen(lead)) && to && to - clean < 24)
                    {
                        memmove(clean, to + 4, strlen(to + 4) + 1);
                        if (clean[0] >= 'a' && clean[0] <= 'z')
                            clean[0] = (char)(clean[0] - 'a' + 'A');
                        break;
                    }
                }
                const float *fw = s_viewAxis[0];
                static const float kHint[4] = { 1.0f, 1.0f, 1.0f, 0.95f }, kHow[4] = { 0.6f, 0.85f, 1.0f, 0.9f },
                                   kBox[4] = { 0.6f, 0.85f, 1.0f, 0.55f };
                // on the thing itself where it's known (its trigger's box with the server here, else the entity),
                // brackets at its corners; else in front, a little under the eyes
                float lo[3], hi[3];
                const bool at = UseHintBounds(localClientNum, cg->predictedPlayerState.cursorHintEntIndex, lo, hi);
                float hp[3], size = 0.05f, how = 0.04f;
                if (at)
                {
                    const float c[3] = { (lo[0] + hi[0]) * 0.5f, (lo[1] + hi[1]) * 0.5f, (lo[2] + hi[2]) * 0.5f };
                    // (the bounds' half size across the view, for the brackets)
                    const float ext[3] = { (hi[0] - lo[0]) * 0.5f, (hi[1] - lo[1]) * 0.5f, (hi[2] - lo[2]) * 0.5f };
                    const float hw = std::min(24.0f, fabsf(right[0]) * ext[0] + fabsf(right[1]) * ext[1] + fabsf(right[2]) * ext[2]);
                    const float hh = std::min(24.0f, fabsf(up[0]) * ext[0] + fabsf(up[1]) * ext[1] + fabsf(up[2]) * ext[2]);
                    const float d[3] = { c[0] - s_viewOrg[0], c[1] - s_viewOrg[1], c[2] - s_viewOrg[2] };
                    const float dist = std::max(12.0f, sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
                    const float arm = std::max(2.0f, std::min(hw, hh) * 0.3f);
                    for (float sx : { -1.0f, 1.0f })
                        for (float sy : { -1.0f, 1.0f })
                        {
                            float corner[3], a[3], b[3];
                            for (int k = 0; k < 3; ++k)
                            {
                                corner[k] = c[k] + right[k] * sx * hw + up[k] * sy * hh;
                                a[k] = corner[k] - right[k] * sx * arm;
                                b[k] = corner[k] - up[k] * sy * arm;
                            }
                            UiLine(corner, a, kBox);
                            UiLine(corner, b, kBox);
                        }
                    size = std::max(0.05f, dist * 0.0028f);
                    how = size * 0.8f;
                    for (int k = 0; k < 3; ++k)
                        hp[k] = c[k] + up[k] * (hh + size * 14.0f);
                }
                else
                    for (int k = 0; k < 3; ++k)
                        hp[k] = s_viewOrg[k] + fw[k] * 28.0f - up[k] * 5.0f;
                UiText(hp, right, up, size, kHint, clean, true);
                for (int k = 0; k < 3; ++k)
                    hp[k] -= up[k] * size * 20.0f;
                UiText(hp, right, up, how, kHow, s_useHold ? "using" : "reach out and grip", true);
            }
        }
        // a gun brought into a holster's reach (the right hip, over each shoulder): a word at the hand, no more (the
        // hand also feels it come into reach: HolsterTicks)
        for (int h = 0; h < 2; ++h)
        {
            if (s_holsterAt[h] < 0)
                continue;
            static const float kTc[4] = { 0.55f, 1.0f, 0.6f, 0.85f };
            float wp[3];
            ToWorld(s_in.hand[h].grip.pos, wp);
            for (int k = 0; k < 3; ++k)
                wp[k] += up[k] * 3.0f;
            UiText(wp, right, up, 0.035f, kTc, "let go to holster", true);
        }
        // the powerups in effect (the game's own icons for them, on its flat HUD): named at the bottom middle of the view
        {
            static const struct { const char *needle, *name; } kPow[] = {
                { "instakill", "INSTA-KILL" }, { "insta_kill", "INSTA-KILL" }, { "doublepoint", "DOUBLE POINTS" },
                { "double_point", "DOUBLE POINTS" }, { "firesale", "FIRE SALE" }, { "fire_sale", "FIRE SALE" },
                { "minigun", "DEATH MACHINE" }, { "death_machine", "DEATH MACHINE" }, { "bonfire", "BONFIRE SALE" },
                { "tesla", "WUNDERWAFFE" }, { "nuke", "NUKE" }, { "carpenter", "CARPENTER" } };
            const char *shown[8];
            int nShown = 0;
            if (cg->nextSnap)
            {
                const playerState_s *sps = &cg->nextSnap->ps;
                const hudelem_s *lists[2] = { sps->hud.current, sps->hud.archival };
                for (const hudelem_s *list : lists)
                    for (int i = 0; i < 31 && list[i].type && nShown < 8; ++i)
                    {
                        if (list[i].type != HE_TYPE_MATERIAL)
                            continue;
                        hudelem_color_t hc;
                        BG_LerpHudColors(&list[i], cg->time, &hc);
                        if (hc.a < 20)
                            continue;
                        char mn[64];
                        if (!CG_ServerMaterialName(localClientNum, list[i].materialIndex, mn, sizeof(mn)))
                            continue;
                        for (auto &kp : kPow)
                            if (strstr(mn, kp.needle))
                            {
                                bool dup = false;
                                for (int j = 0; j < nShown; ++j)
                                    dup |= shown[j] == kp.name;
                                if (!dup)
                                    shown[nShown++] = kp.name;
                                break;
                            }
                    }
            }
            static const float kPowC[4] = { 0.45f, 1.0f, 0.4f, 1.0f };
            for (int i = 0; i < nShown; ++i)
            {
                float pp[3];
                for (int k = 0; k < 3; ++k)
                    pp[k] = s_viewOrg[k] + s_viewAxis[0][k] * 30.0f - up[k] * (10.0f + i * 1.3f);
                UiText(pp, right, up, 0.045f, kPowC, shown[i], true);
            }
        }
        // hits taken: a red arc round the view on the side each came from (one behind: at the bottom), fading
        for (const DamageMark &m : s_dmg)
        {
            const int age = cg->time - m.at;
            if (m.at <= 0 || age < 0 || age > 1500)
                continue;
            const float fade = 1.0f - age / 1500.0f;
            // its way on the view's plane: across (right) and up (ahead of the view: up; behind: down)
            const float x = Vec3Dot(m.dir, right), z = Vec3Dot(m.dir, s_viewAxis[0]);
            float ang = atan2f(x, z); // (0 ahead, +90 right)
            const float col[4] = { 1.0f, 0.08f, 0.05f, 0.9f * fade };
            const float rad = 7.0f, span = 0.5f * m.hard + 0.25f;
            float c0[3];
            for (int k = 0; k < 3; ++k)
                c0[k] = s_viewOrg[k] + s_viewAxis[0][k] * 24.0f;
            for (int seg = 0; seg < 8; ++seg)
                for (int w = 0; w < 3; ++w)
                {
                    const float r = rad + w * 0.15f;
                    const float a0 = ang - span * 0.5f + span * seg / 8.0f, a1 = a0 + span / 8.0f;
                    float p0[3], p1[3];
                    for (int k = 0; k < 3; ++k)
                    {
                        p0[k] = c0[k] + (right[k] * sinf(a0) + up[k] * cosf(a0)) * r;
                        p1[k] = c0[k] + (right[k] * sinf(a1) + up[k] * cosf(a1)) * r;
                    }
                    UiLine(p0, p1, col);
                }
        }
        // a lethal grenade with its pin out: a ring round it, its fuse's time left (whole until the lever goes; then it
        // runs down, green to red, as the fuse burns)
        for (int h = 0; h < 2; ++h)
        {
            const HandView &gv = s_out.hands[h];
            if (gv.item < 0 || gv.kind != ItemKind::Grenade || gv.data != 0 || !gv.pinPulled)
                continue;
            int fuse = 0;
            for (int i = 0; i < 15 && !fuse; ++i)
            {
                const unsigned gw = cg->predictedPlayerState.heldWeapons[i].weapon;
                const WeaponDef *gd = gw ? BG_GetWeaponDef(gw) : nullptr;
                if (gd && gd->inventoryType == WEAPINVENTORY_OFFHAND && gd->offhandClass == OFFHAND_CLASS_FRAG_GRENADE)
                    fuse = gd->fuseTime;
            }
            if (fuse <= 0)
                fuse = 4000;
            const float left = gv.cooking && s_cookHeld
                                   ? std::max(0.0f, 1.0f - (float)(cg->time - s_cookStart) / (float)fuse)
                                   : 1.0f;
            Pose gp = gv.pose;
            HeldInHand(ItemKind::Grenade, 0, gp);
            float c[3];
            ToWorld(gp.pos, c);
            // facing the eyes: across and up as the view's
            const float col[4] = { std::min(1.0f, 2.0f * (1.0f - left)), std::min(1.0f, 2.0f * left), 0.1f, 0.9f };
            const float rad = 2.6f; // (inches: just round the grenade)
            const int segs = 24, lit = (int)(segs * left + 0.999f);
            for (int seg = 0; seg < lit; ++seg)
            {
                const float a0 = 6.2831853f * seg / segs, a1 = 6.2831853f * (seg + 1) / segs;
                float p0[3], p1[3];
                for (int k = 0; k < 3; ++k)
                {
                    p0[k] = c[k] + (right[k] * sinf(a0) + up[k] * cosf(a0)) * rad;
                    p1[k] = c[k] + (right[k] * sinf(a1) + up[k] * cosf(a1)) * rad;
                }
                UiLine(p0, p1, col);
            }
        }
        // part hints (vr_partHints): a small circle on the gun's slide, bolt or pump and its magazine well, named, as
        // the other (empty) hand comes near the gun
        if (PartHintsOn())
            for (int h = 0; h < 2; ++h)
            {
                const HandView &gv = s_out.hands[h];
                const HandView &ov = s_out.hands[1 - h];
                if (gv.item < 0 || gv.kind != ItemKind::Gun || gv.foreHeld || gv.data < 0 || gv.data >= 3 ||
                    ov.item >= 0 || !s_in.hand[1 - h].tracked || !s_in.hasProfile[gv.data])
                    continue;
                const GunProfile &gp = s_in.profile[gv.data];
                const ReloadType rt = s_in.reload[gv.data];
                struct Part
                {
                    const float *at;
                    const char *name;
                };
                Part parts[2];
                int np = 0;
                if (gp.hasSlide)
                    parts[np++] = { gp.slide, gp.pumpIsForegrip ? "pump"
                                              : rt == ReloadType::StripperBolt || rt == ReloadType::MagazineBolt ? "bolt"
                                              : s_in.gunType[gv.data] == GunType::Pistol ? "slide"
                                                                                          : "handle" };
                if (rt == ReloadType::Magazine || rt == ReloadType::MagazineBolt)
                    parts[np++] = { gp.magwell, "magazine" };
                else if (rt == ReloadType::StripperBolt)
                    parts[np++] = { gp.port, "clip" };
                for (int i = 0; i < np; ++i)
                {
                    float at[3], c[3];
                    GunPoint(gv.pose, h == 0, parts[i].at, at);
                    // (seen only as the hand comes within 30 cm, fuller as it nears)
                    const float d = Dist3(s_in.hand[1 - h].grip.pos, at);
                    if (d > 0.30f)
                        continue;
                    const float alpha = std::min(1.0f, (0.30f - d) / 0.12f) * 0.85f;
                    ToWorld(at, c);
                    const float col[4] = { 0.55f, 0.9f, 1.0f, alpha };
                    const float rad = 0.9f;
                    for (int seg = 0; seg < 16; ++seg)
                    {
                        const float a0 = 6.2831853f * seg / 16, a1 = 6.2831853f * (seg + 1) / 16;
                        float p0[3], p1[3];
                        for (int k = 0; k < 3; ++k)
                        {
                            p0[k] = c[k] + (right[k] * sinf(a0) + up[k] * cosf(a0)) * rad;
                            p1[k] = c[k] + (right[k] * sinf(a1) + up[k] * cosf(a1)) * rad;
                        }
                        UiLine(p0, p1, col);
                    }
                    float tp[3];
                    for (int k = 0; k < 3; ++k)
                        tp[k] = c[k] + up[k] * (rad + 0.7f);
                    UiText(tp, right, up, 0.02f, col, parts[i].name, true);
                }
            }
        // the left wrist
        float pos[3], wr[3], wu[3];
        if (ForearmPanel(localClientNum, pos, wr, wu))
        {
            const playerState_s *ps = &cg->predictedPlayerState;
            const float health = ps->stats[2] > 0 ? (float)ps->stats[0] / (float)ps->stats[2] : 0.0f;
            // (the server's own count when it runs here: the client's copy comes with the scoreboard, late)
            const int points = com_sv_running && com_sv_running->current.enabled && cg->clientNum >= 0 && cg->clientNum < 32
                                   ? G_GetClientScore((unsigned)cg->clientNum)
                               : cg->clientNum >= 0 && cg->clientNum < 32 ? cg->bgs.clientinfo[cg->clientNum].score.score
                                                                          : 0;
            char pts[24];
            snprintf(pts, sizeof(pts), "%d", points);
            // (the panel's axes are an inch long each)
            static const float kPts[4] = { 1.0f, 0.86f, 0.35f, 1.0f };
            float tp[3];
            for (int k = 0; k < 3; ++k)
                tp[k] = pos[k] + wu[k] * 0.35f;
            UiText(tp, wr, wu, 0.06f, kPts, pts, true);
            // the round, above, in the chalk's red
            const int round = ::G_VrRound();
            if (round > 0)
            {
                char rt[24];
                snprintf(rt, sizeof(rt), "ROUND %d", round);
                static const float kRound[4] = { 0.85f, 0.08f, 0.05f, 1.0f };
                for (int k = 0; k < 3; ++k)
                    tp[k] = pos[k] + wu[k] * 1.2f;
                UiText(tp, wr, wu, 0.04f, kRound, rt, true);
            }
            // health: a bar of lines, its trough grey, its fill green to red
            const float hp = std::max(0.0f, std::min(1.0f, health));
            const float col[4] = { hp < 0.5f ? 1.0f : 2.0f - hp * 2.0f, hp > 0.5f ? 1.0f : hp * 2.0f, 0.15f, 1.0f };
            static const float kTrough[4] = { 0.25f, 0.25f, 0.25f, 0.9f };
            for (int row = 0; row < 6; ++row)
            {
                float a0[3], a1[3], f1[3];
                for (int k = 0; k < 3; ++k)
                {
                    const float base = pos[k] - wu[k] * (0.25f + row * 0.03f);
                    a0[k] = base - wr[k] * 1.0f;
                    a1[k] = base + wr[k] * 1.0f;
                    f1[k] = base + wr[k] * (-1.0f + 2.0f * hp);
                }
                UiLine(a0, a1, kTrough);
                if (hp > 0.0f)
                    UiLine(a0, f1, col);
            }
            // the perks had, under the health, each in its machine's colour
            static const struct { char letter; const char *name; float c[4]; } kPerks[] = {
                { 'J', "JUGGERNOG", { 1.0f, 0.2f, 0.15f, 1.0f } },     { 'Q', "QUICK REVIVE", { 0.35f, 0.75f, 1.0f, 1.0f } },
                { 'S', "SPEED COLA", { 0.3f, 1.0f, 0.3f, 1.0f } },     { 'D', "DOUBLE TAP", { 1.0f, 0.7f, 0.15f, 1.0f } },
                { 'M', "STAMIN-UP", { 1.0f, 0.95f, 0.3f, 1.0f } },     { 'P', "PHD FLOPPER", { 0.8f, 0.4f, 1.0f, 1.0f } },
                { 'X', "DEADSHOT", { 0.75f, 0.75f, 0.7f, 1.0f } },     { 'K', "MULE KICK", { 0.45f, 0.85f, 0.35f, 1.0f } } };
            int row = 0;
            for (char c : s_perksSeen)
                for (const auto &kp : kPerks)
                    if (kp.letter == c)
                    {
                        for (int k = 0; k < 3; ++k)
                            tp[k] = pos[k] - wu[k] * (0.6f + row * 0.32f);
                        UiText(tp, wr, wu, 0.032f, kp.c, kp.name, true);
                        ++row;
                    }
        }
    }
    // the texts fade in as they appear and out as they go (not flashed on and off): each followed by what it says
    // (the n-th of the same words, for two alike), gone ones drawn where they were last as they fade
    {
        struct Fade
        {
            VrUiText last;
            float alpha = 0.0f;
            bool seen = false;
        };
        static std::map<std::string, Fade> s_fade;
        static unsigned s_fadeAt;
        const unsigned now = Sys_Milliseconds();
        const float dt = s_fadeAt ? std::min(0.1f, (now - s_fadeAt) / 1000.0f) : 0.0f;
        s_fadeAt = now;
        for (auto &kv : s_fade)
            kv.second.seen = false;
        std::map<std::string, int> nth;
        for (const VrUiText &t : s_uiTextsBuild)
        {
            std::string key = t.text;
            key += '#';
            key += std::to_string(nth[t.text]++);
            Fade &f = s_fade[key];
            f.last = t;
            f.seen = true;
            f.alpha = std::min(1.0f, f.alpha + dt / 0.18f);
        }
        s_uiTextsBuild.clear();
        for (auto it = s_fade.begin(); it != s_fade.end();)
        {
            Fade &f = it->second;
            if (!f.seen)
                f.alpha -= dt / 0.25f;
            if (f.alpha <= 0.0f)
            {
                it = s_fade.erase(it);
                continue;
            }
            VrUiText t = f.last;
            const float a = f.alpha * f.alpha * (3.0f - 2.0f * f.alpha); // (eased)
            t.color[3] *= a;
            s_uiTextsBuild.push_back(t);
            ++it;
        }
    }
    std::lock_guard<std::mutex> lk(s_uiMx);
    s_uiTexts.swap(s_uiTextsBuild);
    s_uiLines.swap(s_uiLinesBuild);
}

bool BodyFrame(int localClientNum, float dt)
{
    s_lc = localClientNum;
    static bool s_registered;
    if (!s_registered)
    {
        s_registered = true;
        Cmd_AddCommandInternal("vr_simGesture", SimGesture_f, &s_simGestureCmd);
#if defined(BO1Z_HAS_OPENXR)
        Cmd_AddCommandInternal("vr_replay", Replay_f, &s_replayCmd);
        Cmd_AddCommandInternal("vr_recenter", [] { bo1xr::Recenter(); }, &s_recenterCmd);
#endif
    }
    s_have = false;
    if (!((StereoMode() == 1 && HandsDvar()->current.integer) || StereoMode() == 2))
    {
        for (int h = 0; h < 2; ++h)
        {
            if (s_handGun[h].weapon)
                FreeHandGun(localClientNum, h);
            FreeArm(localClientNum, h);
        }
        return false;
    } // (the headset's controllers: OpenXR's actions fill s_in here)
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    Vec3Copy(cg->refdef.vieworg, s_viewOrg);
    memcpy(s_viewAxis, cg->refdef.viewaxis, sizeof(s_viewAxis));
    Vec3Copy(cg->refdef.vieworg, s_eyeOrg);
#if defined(BO1Z_HAS_OPENXR)
    // the headset: the head where it's drawn (the game's eyes turned by the body's yaw, then the headset's pose), so
    // what's placed relative to the head (the hands) is where the eyes see it as the head moves from its start
    if (StereoMode() == 2)
        XrHeadFrame(cg->refdef.vieworg, cg->refdef.viewaxis, s_viewOrg, s_viewAxis);
#endif
    ReadGame(localClientNum);
    {
        // (testing: every change of the player's points, with what was going on)
        static int s_lastScore = -1;
        const int score = com_sv_running && com_sv_running->current.enabled ? G_GetClientScore(0) : s_lastScore;
        if (score != s_lastScore)
        {
            const playerState_s *ps = &cg->predictedPlayerState;
            Com_Printf(8, "[vr] points %d -> %d (gesture %s, health %d, weapon %d state %d, pm_type %d)\n", s_lastScore,
                       score, s_script >= 0 ? Scripts()[s_script].name : "none", ps->stats[0], (int)ps->weapon,
                       (int)ps->weaponstate, (int)ps->pm_type);
            s_lastScore = score;
        }
    }
    if (const char perk = NewPerk(localClientNum))
        Com_Printf(8, "[vr] perk '%c' acquired\n", perk);
    {
        // a perk bought: the game's drinking weapon (its bottle) comes up. Its bottle into the hand that used the
        // machine at once; the game's drink waits for it (PerkDrinkState), drunk at the lips
        const playerState_s *ps = &cg->predictedPlayerState;
        const WeaponVariantDef *vd = ps->weapon ? BG_GetWeaponVariantDef(ps->weapon) : nullptr;
        const char *wn = vd && vd->szInternalName ? (const char *)vd->szInternalName : nullptr;
        const bool bottle = wn && strstr(wn, "perk_bottle");
        static bool s_bottleUp;
        if (bottle && !s_bottleUp && StereoMode() == 2 && HandsActive())
        {
            const char letter = PerkLetterForBottle(wn);
            const int hand = Sys_Milliseconds() - s_useHandAt < 4000 ? s_useHand : 1;
            BodyOutput tmp;
            s_body.GiveSoda(hand, s_in, s_world, tmp, letter);
            s_drinkRelease = false;
            s_drinkSince = Sys_Milliseconds();
            Com_Printf(8, "[vr] perk '%c' bought (%s): its bottle into hand %d\n", letter, wn, hand);
        }
        if (!bottle && s_bottleUp)
            s_drinkSounds.clear(); // (the game's drink done: what it held is not wanted)
        s_bottleUp = bottle;
    }
    if (HandsDvar()->current.integer == 3 && s_script < 0)
    {
        static int s_wait;
        // (a test: the game gives no grenades at the start; with cheats on, two)
        if (s_wait == 0 && s_in.grenades <= 0)
            Cbuf_AddText(localClientNum, "give frag_grenade_zm\n");
        if (++s_wait == 180)
            StartScript("grenade");
    }
    {
        // (testing: to the nearest perk machine, facing it: vr_simToMachine 1)
        static const dvar_s *d;
        if (!d)
            d = _Dvar_RegisterInt("vr_simToMachine", 0, 0, 9, 0,
                                  "VR testing: 1 to the nearest perk machine, facing it; N>1 to the (N-1)th nearest use "
                                  "trigger (the server here)");
        if (d->current.integer == 1)
            ToNearestMachine(localClientNum);
        else if (d->current.integer > 1)
            ToNearestTrigger(localClientNum, d->current.integer - 1);
        if (d->current.integer)
            Dvar_SetInt(const_cast<dvar_s *>(d), 0);
    }
    if (HandsDvar()->current.integer == 4 && s_script < 0)
    {
        // a test of two guns at once (cheats): an MP40 and grenades given; the left hand takes the MP40 from over the
        // shoulder and both fire; a grenade; then the dual-wield CZ75, both its guns fire
        static int s_t;
        ++s_t;
        if (s_t == 30)
        {
            for (const char *n : { "viewhands", "arms", "hand" })
                ListModels(n);
            for (const char *n : { "powerup", "glow", "light", "sparkle", "highlight", "teleport" })
                DB_EnumXAssets_FastFile(ASSET_TYPE_FX, ListFxHit, (void *)n, false);
        }
        if (s_t == 60)
        {
            CL_AddReliableCommand(localClientNum, "bo1_vrtestgive mp40_zm");
            CL_AddReliableCommand(localClientNum, "bo1_vrtestgive frag_grenade_zm");
        }
        if (s_t == 100)
            StartScript("magshow");
        if (s_t == 520)
            StartScript("dualfire");
        if (s_t == 740)
            StartScript("holsterleft");
        if (s_t == 780)
            StartScript("grenade");
        if (s_t == 940)
        {
            // the MP40 traded for the dual-wield CZ75 (its slot's gun changes: the MP40 leaves the shoulder)
            CL_AddReliableCommand(localClientNum, "bo1_vrtesttake mp40_zm");
            CL_AddReliableCommand(localClientNum, "bo1_vrtestgive cz75dw_zm");
        }
        if (s_t == 1120)
            StartScript("bothfire");
        if (s_t > 1300 && s_t < 1500 && s_t % 120 == 0 && s_script < 0)
            StartScript("rightfire");
        if (s_t == 1500)
            ToNearestMachine(localClientNum);
        if (s_t == 1600)
            StartScript("press");
    }
    if (HandsDvar()->current.integer == 7)
    {
        // (testing: on to the map vr_testMap names, through the main menu, for its weapons)
        static int s_t7;
        const char *want = Dvar_GetString("vr_testMap");
        const char *map = Dvar_GetString("mapname");
        if (++s_t7 == 240 && want && *want && map && strcmp(map, want))
        {
            char c[96];
            snprintf(c, sizeof(c), "disconnect\nwait 120\nmap %s\n", want);
            Com_Printf(8, "[vr] to the test map: %s\n", want);
            Cbuf_AddText(localClientNum, c);
        }
    }
    if (HandsDvar()->current.integer == 9 && s_script < 0)
    {
        // (testing: the forearm's health and points, the knife)
        static int s_t9;
        ++s_t9;
        if (s_t9 == 200)
            StartScript("knife");
        if (s_t9 == 260)
            CL_AddReliableCommand(localClientNum, "bo1_vrtestgive bowie_knife_zm");
        if (s_t9 == 320)
            StartScript("knife");
        if (s_t9 == 380)
            StartScript("watch");
    }
    if (HandsDvar()->current.integer == 8 && s_script < 0)
    {
        // (testing, on Verruckt: the Kar98k's bolt and stripper clips, then the Garand emptied and reloaded)
        static int s_t8;
        ++s_t8;
        static const struct
        {
            int t;
            const char *what; // a script, or a command for the server
        } kSteps[] = {
            { 60, "bo1_vrtestgive zombie_kar98k" }, { 120, "swapright" }, { 200, "rightfire" }, { 260, "boltwork" },
            { 340, "rightfire" }, { 400, "stripper" }, { 520, "rightfire" },
            { 600, "bo1_vrtesttake zombie_kar98k" }, { 610, "bo1_vrtestgive zombie_m1garand" }, // (it takes the Kar98k's place in the hand)
            { 760, "pull8" }, { 920, "rightfire" }, { 980, "enbloc" }, { 1060, "rightfire" },
            { 1120, "bo1_vrtestgive mine_bouncing_betty" }, { 1180, "mine" },
        };
        for (const auto &k : kSteps)
            if (s_t8 == k.t)
            {
                if (!strncmp(k.what, "bo1_", 4))
                    CL_AddReliableCommand(localClientNum, k.what);
                else
                    StartScript(k.what);
            }
    }
    if (HandsDvar()->current.integer == 6 && s_script < 0)
    {
        static int s_t6;
        ++s_t6;
        if (s_t6 == 60)
            CL_AddReliableCommand(localClientNum, "bo1_vrtestgive thundergun_zm");
        if (s_t6 == 200)
            StartScript("dualfire");
        if (s_t6 == 520)
            StartScript("holsterleft");
        if (s_t6 == 580)
            CL_AddReliableCommand(localClientNum, "bo1_vrtestgive zombie_cymbal_monkey");
        if (s_t6 == 640)
            StartScript("monkey");
        if (s_t6 == 800)
        {
            CL_AddReliableCommand(localClientNum, "bo1_vrtesttake thundergun_zm");
            CL_AddReliableCommand(localClientNum, "bo1_vrtestgive l96a1_zm");
        }
        if (s_t6 == 900)
            StartScript("leftbolt");
        // then the launchers and the ray gun, each from the left shoulder, two pulls (the second dry but for the ray gun)
        static const char *const kNext[] = { "china_lake_zm", "knife_ballistic_zm", "ray_gun_zm" };
        static const char *const kPrev[] = { "l96a1_zm", "china_lake_zm", "knife_ballistic_zm" };
        for (int i = 0; i < 3; ++i)
        {
            if (s_t6 == 1080 + i * 280)
            {
                char c[64];
                snprintf(c, sizeof(c), "bo1_vrtesttake %s", kPrev[i]);
                CL_AddReliableCommand(localClientNum, c);
                snprintf(c, sizeof(c), "bo1_vrtestgive %s", kNext[i]);
                CL_AddReliableCommand(localClientNum, c);
            }
            if (s_t6 == 1160 + i * 280)
                StartScript("leftbolt");
        }
    }
    if (HandsDvar()->current.integer == 2 && s_script < 0)
    {
        // every gesture in turn, one every 3 s (not the grenade: one thrown into the spawn room's furniture kills)
        static int s_loop;
        if (++s_loop % 180 == 0)
        {
            static const char *const kLoop[] = { "reload", "drop", "giveback", "soda", "melee" };
            StartScript(kLoop[(s_loop / 180 - 1) % 5]);
        }
    }
#if defined(BO1Z_HAS_OPENXR)
    if (StereoMode() == 2)
    {
        XrInput(localClientNum);
        if (!XrSimDvar()->current.enabled)
            RecordPoses();
    }
    else
#endif
        Simulate();
    s_in.dt = dt > 0.0f ? dt : 1.0f / 60.0f;
    s_world.Tick(s_in.dt);
    {
        static const dvar_s *weight;
        if (!weight)
            weight = _Dvar_RegisterFloat("vr_gunWeight", 1.0f, 0.0f, 2.0f, 1u,
                                         "VR: how much a heavy gun held in one hand lags the wrist's quick turns (0: none)");
        s_body.cfg.gunWeight = weight->current.value;
    }
    s_body.Update(s_in, s_world, s_out);
    HolsterTicks();
#if defined(BO1Z_HAS_OPENXR)
    if (StereoMode() == 2)
        for (int h = 0; h < 2; ++h)
            if (s_out.haptic[h] > 0.0f)
                bo1xr::Haptic(h, s_out.haptic[h], 0.04f + 0.06f * s_out.haptic[h]);
#endif
    s_have = true; // (this frame's hands, for everything below: the highlight and the hands' guns check it)
    {
        const int gh = s_out.gunHandForActive;
        const int as = s_in.activeSlot >= 0 && s_in.activeSlot < 3 ? s_in.activeSlot : 0;
        const bool byHand = s_in.reload[as] == ReloadType::StripperBolt || s_in.reload[as] == ReloadType::MagazineBolt;
        s_gameModelHand = gh == 1 && !byHand && !s_out.hands[1].foreHeld ? 1 : -1;
    }
    Apply(localClientNum);
    OffFireFrame(localClientNum);
    HoverHighlight(localClientNum);
    MeasureGameHold();
    AddHandGuns(localClientNum);
    AddDroppedGuns(localClientNum);
    AddDroppedMags(localClientNum);
    AddHeldMags(localClientNum);
    AddArms(localClientNum);
    MachineButtons(localClientNum);
    BuildDrawList();
    HipMagsEndFrame();
    // the gun in use relative to the head (shots go where it points: cl_input_mp.cpp, cg_view_mp.cpp)
    s_aimValid = false;
    bool assisted = false;
    float assistAt[3] = {};
    if (s_out.gunHandForActive >= 0)
    {
        const Pose &g = s_out.hands[s_out.gunHandForActive].pose;
        static const float kBasis[3][3] = { { 0, 0, -1 }, { -1, 0, 0 }, { 0, 1, 0 } };
        // Deadeye Daiquiri: from the hip (the gun away from the face), a mild pull toward a zombie the gun is nearly on
        // (within 6 degrees, its chest and head): the aim turned half way to it
        float assistQ[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        {
            static unsigned s_deadshot = ~0u;
            if (s_deadshot == ~0u)
                s_deadshot = BG_GetPerkIndexForName("specialty_deadshot");
            cg_s *cgD = CG_GetLocalClientGlobals(localClientNum);
            s_deadshotOn = s_deadshot < 52 && BG_HasPerk(cgD->predictedPlayerState.perks, s_deadshot);
            const float hd[3] = { g.pos[0] - s_in.head.pos[0], g.pos[1] - s_in.head.pos[1], g.pos[2] - s_in.head.pos[2] };
            if (s_deadshotOn && hd[0] * hd[0] + hd[1] * hd[1] + hd[2] * hd[2] > 0.25f * 0.25f)
            {
                float f[3];
                const float kF[3] = { 0.0f, 0.0f, -1.0f };
                RotateByQuat(g.rot, kF, f);
                float bestAng = 6.0f * 3.14159265f / 180.0f, bestD[3] = {};
                for (int i = 0; i < 1022 && i < cg_entArrayCount; ++i)
                {
                    const centity_s *c = CG_GetEntity(localClientNum, (unsigned)i);
                    if (!c || !c->nextValid || c->nextState.eType != ET_ACTOR)
                        continue;
                    const float tw[3] = { c->pose.origin[0], c->pose.origin[1], c->pose.origin[2] + 50.0f };
                    float t[3], d[3];
                    ToTracking(tw, t);
                    for (int k = 0; k < 3; ++k)
                        d[k] = t[k] - g.pos[k];
                    const float l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                    if (l < 0.5f || l > 25.0f)
                        continue;
                    for (float &x : d)
                        x /= l;
                    const float ang = acosf(std::max(-1.0f, std::min(1.0f, f[0] * d[0] + f[1] * d[1] + f[2] * d[2])));
                    if (ang < bestAng)
                    {
                        bestAng = ang;
                        memcpy(bestD, d, sizeof(bestD));
                        memcpy(assistAt, tw, sizeof(assistAt));
                    }
                }
                if (bestAng < 6.0f * 3.14159265f / 180.0f && bestAng > 1e-4f)
                {
                    float ax[3] = { f[1] * bestD[2] - f[2] * bestD[1], f[2] * bestD[0] - f[0] * bestD[2],
                                    f[0] * bestD[1] - f[1] * bestD[0] };
                    const float al = sqrtf(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
                    if (al > 1e-6f)
                    {
                        const float half = 0.5f * bestAng * 0.5f; // (half way: mild)
                        for (int k = 0; k < 3; ++k)
                            assistQ[k] = ax[k] / al * sinf(half);
                        assistQ[3] = cosf(half);
                        assisted = true;
                    }
                }
            }
        }
        for (int a = 0; a < 3; ++a)
        {
            float v0[3], v[3], r[3];
            RotateByQuat(g.rot, kBasis[a], v0);
            RotateByQuat(assistQ, v0, v);
            InvRot(s_in.head.rot, v, r);
            s_aimRel[a][0] = -r[2];
            s_aimRel[a][1] = -r[0];
            s_aimRel[a][2] = r[1];
        }
        s_aimValid = true;
        // the barrel's line: from the game's gun's muzzle (its tag_flash) along the gun
        s_aimPointValid = false;
        s_muzzleValid = false;
        float tagPos[3], tagAx[3][3];
        if (s_gameModelHand == 1 && GameGunTag(tagPos, tagAx, true))
        {
            float fp[3], fr[3][3], from[3], end[3], dir[3];
            Vec3Copy(tagPos, from);
            Vec3Copy(tagAx[0], dir);
            if (ViewModelBoneInTag("tag_flash", fp, fr))
                for (int k = 0; k < 3; ++k)
                {
                    from[k] = tagPos[k] + fp[0] * tagAx[0][k] + fp[1] * tagAx[1][k] + fp[2] * tagAx[2][k];
                    // (the barrel's own line: the muzzle tag's forward, as the gun's model is drawn)
                    dir[k] = fr[0][0] * tagAx[0][k] + fr[0][1] * tagAx[1][k] + fr[0][2] * tagAx[2][k];
                }
            Vec3Copy(from, s_muzzle);
            Vec3Copy(dir, s_barrelDir);
            s_muzzleValid = true;
            for (int k = 0; k < 3; ++k)
                end[k] = from[k] + dir[k] * 6000.0f;
            trace_t tr;
            cg_s *cgA = CG_GetLocalClientGlobals(localClientNum);
            CG_LocationalTrace(&tr, from, end, cgA->clientNum, 0x280E833, false, nullptr);
            // (no nearer than a metre: something the muzzle is already in or against is aimed at along the barrel)
            const float dist = std::max(tr.fraction * 6000.0f, 40.0f);
            for (int k = 0; k < 3; ++k)
                s_aimPoint[k] = from[k] + dir[k] * dist;
            s_aimPointValid = true;
        }
        // (the barrel's own aim point, assisted: half way to the zombie)
        if (assisted && s_aimPointValid)
            for (int k = 0; k < 3; ++k)
                s_aimPoint[k] += (assistAt[k] - s_aimPoint[k]) * 0.5f;
    }
    UseByReach(localClientNum);
    VrStrikes(localClientNum);
    BuildVrUi(localClientNum);
    if (StereoMode() == 2)
    {
        // the game's own view model's arms kept hidden every frame (the game sets its hide bits again as its weapon's
        // parts change, without them: its left arm stood by the gun, a second pair of hands)
        ViewModelInfo *vmi = CG_GetLocalClientViewModelInfo(localClientNum);
        DObj *vm = vmi ? (DObj *)vmi->viewModelDObj.get() : nullptr;
        if (vm && vm->models && vm->models[0])
        {
            unsigned bits[5] = {}, want[5];
            DObjGetHidePartBits(vm, bits);
            memcpy(want, bits, sizeof(want));
            const XModel *m = (const XModel *)vm->models[0];
            for (int b = 0; b < m->numBones && b < 160; ++b)
            {
                const char *n = BoneName(m, b);
                if (SideBone(n, true) || SideBone(n, false))
                    want[b >> 5] |= 0x80000000u >> (b & 31);
            }
            // (testing, vr_gunLog: once a gun model, where each of its parts is as the game animates it, from tag_weapon)
            if (GunLogDvarOn())
            {
                static std::set<const void *> s_dumped;
                for (int mi = 1; mi < vm->numModels; ++mi)
                {
                    const XModel *gm = (const XModel *)vm->models[mi];
                    if (!gm || s_dumped.count(gm))
                        continue;
                    s_dumped.insert(gm);
                    std::string line;
                    for (int b = 0; b < gm->numBones && b < 160; ++b)
                    {
                        float rp[3], rr[3][3];
                        if (!ViewModelBoneInTag(BoneName(gm, b), rp, rr))
                            continue;
                        char t[96];
                        snprintf(t, sizeof(t), " %s(%.1f %.1f %.1f)", BoneName(gm, b), rp[0], rp[1], rp[2]);
                        line += t;
                    }
                    Com_Printf(8, "[vr] %s's parts from tag_weapon:%s\n", (const char *)gm->name, line.c_str());
                }
            }
            // the gun's magazine gone while it's out (in a hand, on the floor): its bone and those under it
            {
                int base = 0;
                for (int mi = 0; mi < vm->numModels; ++mi)
                {
                    const XModel *gm = (const XModel *)vm->models[mi];
                    if (!gm)
                        break;
                    const int mb = mi > 0 ? MagazineBone(gm) : -1, mb2 = MagRoundsBone(gm, mb);
                    if (mb >= 0)
                    {
                        bool out = s_gameModelHand == 1 && !s_out.hands[1].magIn;
                        // a magazine the game's animation has taken well away from the gun (the Wunderwaffe's cell,
                        // dropped below it as its view model is held in the hand): hidden until it's back in place
                        {
                            const DObjAnimMat *bp = XModelGetBasePose(gm);
                            float cp[3], cr[3][3], gp0[3], gr[3][3];
                            const char *gunRoot = gm->numBones > 0 ? BoneName(gm, 0) : nullptr;
                            if (bp && gunRoot && ViewModelBoneInTag(BoneName(gm, mb), cp, cr) &&
                                ViewModelBoneInTag(gunRoot, gp0, gr))
                            {
                                float d2 = 0.0f;
                                for (int k = 0; k < 3; ++k)
                                {
                                    const float rest = bp[mb].trans[k] - bp[0].trans[k], now = cp[k] - gp0[k];
                                    d2 += (now - rest) * (now - rest);
                                }
                                static int s_strayLog;
                                if (d2 > 8.0f * 8.0f)
                                {
                                    if (s_strayLog++ < 5)
                                        Com_Printf(8, "[vr] %s's %s %.0f in off the gun: hidden\n", (const char *)gm->name,
                                                   BoneName(gm, mb), sqrtf(d2));
                                    out = true;
                                }
                            }
                        }
                        for (int b = 0; b < gm->numBones && base + b < 160; ++b)
                        {
                            bool under = false;
                            for (int a = b; a >= 0 && !under; a = a < gm->numRootBones ? -1 : a - gm->parentList[a - gm->numRootBones])
                                under = a == mb || a == mb2;
                            if (!under)
                                continue;
                            const unsigned bit = 0x80000000u >> ((base + b) & 31);
                            if (out)
                                want[(base + b) >> 5] |= bit;
                            else if (s_vmMagHidden)
                                want[(base + b) >> 5] &= ~bit;
                        }
                        s_vmMagHidden = out;
                    }
                    // a break-action's shells: only its live rounds (each frame: shown again when loaded)
                    if (mi > 0 && s_in.activeSlot >= 0 && s_in.activeSlot < 3 &&
                        s_in.reload[s_in.activeSlot] == ReloadType::BreakAction)
                    {
                        const int w = (int)CG_GetLocalClientGlobals(s_lc)->predictedPlayerState.weapon;
                        unsigned sb[5] = {};
                        ShellBits(gm, base, LoadedRounds(w), sb);
                        for (int b = 0; b < gm->numBones && base + b < 160; ++b)
                        {
                            const char *bn = BoneName(gm, b);
                            if (strcmp(bn, "j_shell_bottom") && strcmp(bn, "j_shell_top"))
                                continue;
                            const unsigned bit = 0x80000000u >> ((base + b) & 31);
                            want[(base + b) >> 5] = (want[(base + b) >> 5] & ~bit) | (sb[(base + b) >> 5] & bit);
                        }
                    }
                    base += gm->numBones;
                }
            }
            if (memcmp(bits, want, sizeof(bits)))
            {
                DObjSetHidePartBits(vm, want);
                static int s_n;
                if (s_n++ < 10)
                    Com_Printf(8, "[vr] the game's arms (%s) hidden again\n", m->name ? (const char *)m->name : "?");
            }
        }
    }
    return true;
}

// a gun's moving part (the slide, bolt, pump or charging handle) where the hand works it, or locked back while an
// empty pistol's slide is
// a gun model whose slide or bolt rests back in its model (the PM63's) drawn with it home: where the game's own idle
// view model holds it, measured once per weapon (inches along the gun), for the hand guns drawn from their rest pose
std::map<int, float> s_slideHome;
void MeasureSlideHome(const XModel *xm, int weapon)
{
    if (!xm || weapon <= 0 || s_slideHome.count(weapon))
        return;
    cg_s *cg = CG_GetLocalClientGlobals(s_lc);
    if ((int)cg->predictedPlayerState.weapon != weapon || cg->predictedPlayerState.weaponstate != WEAPON_READY)
        return;
    static const char *const kBones[] = { "j_slide", "tag_slide", "j_bolt", "j_charging_handle", "j_charginghandle",
                                          "j_cocking_handle" };
    const DObjAnimMat *bp = XModelGetBasePose(xm);
    for (const char *name : kBones)
    {
        int b = -1;
        for (int i = 0; i < xm->numBones && i < 160; ++i)
            if (!strcmp(BoneName(xm, i), name))
                b = i;
        if (b < 0)
            continue;
        float pos[3], rows[3][3];
        if (!ViewModelBoneInTag(name, pos, rows))
            return; // (the view model not up yet: again later)
        const float d = pos[0] - bp[b].trans[0];
        s_slideHome[weapon] = fabsf(d) > 0.1f && fabsf(d) < 5.0f ? d : 0.0f;
        Com_Printf(8, "[vr] %s's %s rests %.2f in from where the game holds it\n", (const char *)xm->name, name, d);
        return;
    }
    s_slideHome[weapon] = 0.0f;
}

bool GunSlide(const DObj *obj, const HandView &v, int slot, bool cycle, int *boneOut, float *travel)
{
    const GunProfile &gp = ProfileFor(s_in, slot);
    // a pistol's slide is always ours, the game's own animated gun's too: the game plays its slide-back idle whenever
    // its own count is empty (with manual reloads, often while a round is chambered here); shut unless worked, locked
    // back or cycling
    const bool ours = slot >= 0 && slot < 3 && s_in.gunType[slot] == GunType::Pistol && gp.slideTravel > 0.0f;
    // worked by hand, or cycling as a round goes off (the game's own animated gun cycles itself: cycle false)
    float back = std::max(v.slideBack, cycle || ours ? v.cycle : 0.0f);
    if (v.slideLocked && s_in.gunType[slot] == GunType::Pistol)
        back = 1.0f;
    // (a hand gun drawn from its rest pose: its slide home where the game holds it)
    float home = 0.0f;
    if (cycle && slot >= 0 && slot < 3)
    {
        auto f = s_slideHome.find(v.dwLeft ? s_slotLeftWeapon[slot] : s_slotWeapon[slot]);
        home = f != s_slideHome.end() ? f->second : 0.0f;
    }
    if ((back <= 0.0f || gp.slideTravel <= 0.0f) && home == 0.0f && !ours)
        return false;
    static const char *const kBones[] = { "j_slide", "tag_slide", "j_bolt", "j_pump", "j_charging_handle",
                                          "j_charginghandle", "j_cocking_handle" };
    for (const char *name : kBones)
    {
        const int bone = FindBoneAll(obj, name);
        if (bone < 0)
            continue;
        *boneOut = bone;
        *travel = home - back * gp.slideTravel * kIn;
        return true;
    }
    return false;
}

// a break-action's barrels (on j_bolt: pitched down) or a revolver's cylinder on its crane (tag_clip: rolled out to
// the left) as far open as the hand has them
bool GunHinge(const DObj *obj, const HandView &v, int slot, int *boneOut, float angles[3])
{
    if (slot < 0 || slot >= 3 || v.hinge <= 0.001f)
        return false;
    const ReloadType rt = s_in.reload[slot];
    if (rt != ReloadType::BreakAction && rt != ReloadType::Revolver)
        return false;
    const int bone = FindBoneAll(obj, rt == ReloadType::BreakAction ? "j_bolt" : "tag_clip");
    if (bone < 0)
        return false;
    const float deg = v.hinge * HingeMax(rt) * 57.2958f;
    angles[0] = rt == ReloadType::BreakAction ? deg : 0.0f;
    angles[1] = 0.0f;
    angles[2] = rt == ReloadType::Revolver ? -deg * HingeRollSign() : 0.0f;
    *boneOut = bone;
    return true;
}

void SetGunBones(const DObj *obj, int *partBits, const HandView &v, int slot, bool cycle, float trigger, int hand)
{
    // its slings, rings and chains swing as it moves
    DangleParts(obj, partBits, hand);
    int bone;
    float travel;
    // the trigger as far back as the finger has it (a partial pull moves it; the shot breaks at the end of its travel)
    if (trigger > 0.01f)
    {
        static const char *const kTrig[] = { "j_trigger", "tag_trigger", "j_trigger_1" };
        for (const char *tn : kTrig)
        {
            const int tb = FindBoneAll(obj, tn);
            if (tb < 0)
                continue;
            const float zero[3] = { 0.0f, 0.0f, 0.0f };
            const float ang[3] = { std::min(1.0f, trigger) * 16.0f, 0.0f, 0.0f };
            DObjSetLocalTag(obj, partBits, (unsigned)tb, zero, ang);
            break;
        }
    }
    // a bolt-action's bolt: its handle turned up (rolled about the bolt) before it comes back
    const bool boltAction = slot >= 0 && slot < 3 && s_in.reload[slot] == ReloadType::StripperBolt;
    const float lift = boltAction ? std::max(v.boltLift, v.open ? 1.0f : 0.0f) : 0.0f;
    if (GunSlide(obj, v, slot, cycle, &bone, &travel))
    {
        const float trans[3] = { travel, 0.0f, 0.0f };
        const float angles[3] = { 0.0f, 0.0f, -60.0f * lift };
        DObjSetLocalTag(obj, partBits, (unsigned)bone, trans, angles);
    }
    else if (lift > 0.0f)
    {
        static const char *const kBolt[] = { "j_bolt", "j_slide", "tag_slide", "j_charging_handle" };
        for (const char *bn : kBolt)
        {
            const int b = FindBoneAll(obj, bn);
            if (b < 0)
                continue;
            const float zero[3] = { 0.0f, 0.0f, 0.0f };
            const float angles[3] = { 0.0f, 0.0f, -60.0f * lift };
            DObjSetLocalTag(obj, partBits, (unsigned)b, zero, angles);
            break;
        }
    }
    float hingeAngles[3];
    if (GunHinge(obj, v, slot, &bone, hingeAngles))
    {
        const float zero[3] = { 0.0f, 0.0f, 0.0f };
        DObjSetLocalTag(obj, partBits, (unsigned)bone, zero, hingeAngles);
    }
}

// a single-model object's skeleton written in the world from its rest pose (the engine's own pass leaves such a model's
// bones at its origin: AddArmsIk), one bone moved along its parent's axes (a gun's slide or bolt)
int s_restHingeBone = -1;          // (WriteRestSkeleton: a bone turned in its parent's frame, as GunHinge says)
float s_restHingeAngles[3];
void WriteRestSkeleton(const XModel *model, const cpose_t &pose, DObjAnimMat *mm, int movedBone, const float moved[3])
{
    if (!model || !mm)
        return;
    float H[3][3];
    if (s_restHingeBone >= 0)
        AnglesToAxis(s_restHingeAngles, H);
    const DObjAnimMat *base = XModelGetBasePose(model);
    float A[3][3];
    AnglesToAxis(pose.angles, A);
    static float R[160][3][3], T[160][3];
    const int nb = std::min((int)model->numBones, 160);
    for (int b = 0; b < nb; ++b)
    {
        float rest[3][3];
        UnitQuatToAxis(base[b].quat, rest);
        const int p = b < model->numRootBones ? -1 : b - model->parentList[b - model->numRootBones];
        if (p < 0)
        {
            memcpy(R[b], rest, sizeof(rest));
            for (int k = 0; k < 3; ++k)
                T[b][k] = base[b].trans[k];
        }
        else
        {
            float pr[3][3], t[3][3], d[3], lt[3];
            UnitQuatToAxis(base[p].quat, pr);
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    t[i][j] = rest[i][0] * pr[j][0] + rest[i][1] * pr[j][1] + rest[i][2] * pr[j][2];
            if (b == s_restHingeBone)
            {
                // turned on its hinge (in its parent's frame)
                float u[3][3];
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j)
                        u[i][j] = t[i][0] * H[0][j] + t[i][1] * H[1][j] + t[i][2] * H[2][j];
                memcpy(t, u, sizeof(t));
            }
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    R[b][i][j] = t[i][0] * R[p][0][j] + t[i][1] * R[p][1][j] + t[i][2] * R[p][2][j];
            for (int k = 0; k < 3; ++k)
                d[k] = base[b].trans[k] - base[p].trans[k];
            for (int i = 0; i < 3; ++i)
                lt[i] = pr[i][0] * d[0] + pr[i][1] * d[1] + pr[i][2] * d[2];
            if (b == movedBone)
                for (int i = 0; i < 3; ++i)
                    lt[i] += moved[i];
            for (int k = 0; k < 3; ++k)
                T[b][k] = T[p][k] + lt[0] * R[p][0][k] + lt[1] * R[p][1][k] + lt[2] * R[p][2][k];
        }
        float wr[3][3];
        for (int i = 0; i < 3; ++i)
            for (int k = 0; k < 3; ++k)
                wr[i][k] = R[b][i][0] * A[0][k] + R[b][i][1] * A[1][k] + R[b][i][2] * A[2][k];
        AxisToQuat(wr, mm[b].quat);
        for (int k = 0; k < 3; ++k)
            mm[b].trans[k] = pose.origin[k] + T[b][0] * A[0][k] + T[b][1] * A[1][k] + T[b][2] * A[2][k];
        const float l2 = mm[b].quat[0] * mm[b].quat[0] + mm[b].quat[1] * mm[b].quat[1] + mm[b].quat[2] * mm[b].quat[2] +
                         mm[b].quat[3] * mm[b].quat[3];
        mm[b].transWeight = l2 > 0.0f ? 2.0f / l2 : 2.0f;
    }
}

const DObj *s_viewModelObj; // the game's view model (arms and gun), as last seen

void HideViewModelArm(DObj *obj, unsigned *partBits)
{
    s_viewModelObj = obj;
    // the gun's own working sounds, from its animations' notes, once per weapon shown
    if (obj && obj->tree && obj->tree->anims && obj->models && obj->numModels > 1)
    {
        const int w = (int)CG_GetLocalClientGlobals(s_lc)->predictedPlayerState.weapon;
        if (w > 0 && !s_gunSounds.count(w))
        {
            GunSounds &gs = s_gunSounds[w];
            const XAnim_s *an = obj->tree->anims;
            for (unsigned i = 0; i < an->size && i < 256; ++i)
            {
                const XAnimParts *pt = an->entries[i].numAnims ? nullptr : (const XAnimParts *)an->entries[i].parts;
                for (int n = 0; pt && pt->notify && n < pt->notifyCount; ++n)
                {
                    const char *nn = SL_ConvertToString(pt->notify[n].name, SCRIPTINSTANCE_SERVER);
                    if (nn && !I_strnicmp(nn, "sndnt#", 6))
                        NoteGunSound(gs, nn + 6);
                }
            }
            Com_Printf(8, "[vr] gun sounds of weapon %d: back %d home %d open %d close %d shell %d mag out %d in %d cases %d "
                          "lift %d rattle %d\n",
                       w, gs.back ? 1 : 0, gs.home ? 1 : 0, gs.open ? 1 : 0, gs.close ? 1 : 0, gs.shellIn ? 1 : 0,
                       gs.magOut ? 1 : 0, gs.magIn ? 1 : 0, gs.cases ? 1 : 0, gs.lift ? 1 : 0, gs.rattle ? 1 : 0);
            // (testing, vr_gunLog: every sound note of its animations, to see what its foley is called)
            if (GunLogDvarOn())
                for (unsigned i = 0; i < an->size && i < 256; ++i)
                {
                    const XAnimParts *pt = an->entries[i].numAnims ? nullptr : (const XAnimParts *)an->entries[i].parts;
                    for (int n = 0; pt && pt->notify && n < pt->notifyCount; ++n)
                    {
                        const char *nn = SL_ConvertToString(pt->notify[n].name, SCRIPTINSTANCE_SERVER);
                        if (nn && !I_strnicmp(nn, "sndnt#", 6))
                            Com_Printf(8, "[vr] gun sound note %d: %s\n", w, nn + 6);
                    }
                }
        }
    }
    // (testing, vr_gunLog: the view model's animations' notes (their sounds), once per gun model)
    if (obj && obj->tree && obj->tree->anims && obj->models && obj->numModels > 1 && GunLogDvarOn())
    {
        static std::set<std::string> s_noted;
        const XModel *gm = (const XModel *)obj->models[1];
        if (gm && s_noted.insert((const char *)gm->name).second)
        {
            const DObjAnimMat *bp = XModelGetBasePose(gm);
            for (int b = 0; bp && b < gm->numBones && b < 160; ++b)
            {
                const int par = b < gm->numRootBones ? -1 : b - gm->parentList[b - gm->numRootBones];
                Com_Printf(8, "[vr] bone %s %d %s parent %s at %.2f %.2f %.2f\n", (const char *)gm->name, b,
                           BoneName(gm, b), par >= 0 ? BoneName(gm, par) : "-", bp[b].trans[0], bp[b].trans[1],
                           bp[b].trans[2]);
            }
            const XAnim_s *an = obj->tree->anims;
            for (unsigned i = 0; i < an->size && i < 256; ++i)
            {
                const XAnimParts *pt = an->entries[i].numAnims ? nullptr : (const XAnimParts *)an->entries[i].parts;
                if (!pt || !pt->notify)
                    continue;
                for (int n = 0; n < pt->notifyCount; ++n)
                {
                    const char *nn = SL_ConvertToString(pt->notify[n].name, SCRIPTINSTANCE_SERVER);
                    if (nn && *nn && strcmp(nn, "end"))
                        Com_Printf(8, "[vr] note %s %s %.2f %s\n", (const char *)gm->name, (const char *)pt->name,
                                   pt->notify[n].time, nn);
                }
            }
        }
    }
    if (!obj || !obj->models || !obj->models[0])
        return;
    // (the arms are one surface: hiding the left arm's bones would hide both; UpdateViewModelBones moves it away)
    // the headset: the game's arms not drawn at all (each hand's arm is its own model: AddArms), the gun kept. The
    // arms' bones (the first model's; _le / _ri: shoulders down to fingers) hidden hide its one surface; the gun's
    // surfaces are on the gun's own bones
    if (StereoMode() != 2 || !partBits)
        return;
    const XModel *m = (const XModel *)obj->models[0];
    int hidden = 0;
    for (int b = 0; b < m->numBones && b < 160; ++b)
    {
        const char *n = BoneName(m, b);
        if (SideBone(n, true) || SideBone(n, false))
        {
            partBits[b >> 5] |= 0x80000000u >> (b & 31);
            ++hidden;
        }
    }
    static int s_n;
    if (s_n++ % 600 == 0)
        Com_Printf(8, "[vr] the game's arms (%s, %d models): %d bones hidden of %d\n", m->name ? (const char *)m->name : "?",
                   (int)obj->numModels, hidden, (int)m->numBones);
}

bool HandsActive()
{
    return (StereoMode() == 1 && HandsDvar()->current.integer) || StereoMode() == 2;
}

void UpdateViewModelBones(DObj *obj)
{
    (void)obj; // (now done as the skeleton is worked out: DoControllers)
}

// an arm not shown: swung half a turn about the model's own up axis (the arms are modelled from the camera, so it
// then points back behind the head), given to the controllers step as angles in the bone's parent frame (from the
// model's rest pose); vr_armAway adds to it (testing)
void SwingAway(const DObj *obj, int *partBits, int bone)
{
    const XModel *m = obj && obj->models ? (const XModel *)obj->models[0] : nullptr;
    if (!m || bone >= m->numBones)
        return;
    const DObjAnimMat *base = XModelGetBasePose(m);
    const int parent = bone >= m->numRootBones ? bone - m->parentList[bone - m->numRootBones] : -1;
    float pm[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    // (the frame the controllers step turns a bone in: its parent's (0) or its own (1): vr_armAwayFrame, testing)
    // (2: the model's root frame, which the skeleton step uses for a set bone: xanim/dobj_skel.cpp CalcSkelNonRootBones)
    const int mode = ArmAwayFrameDvar()->current.integer;
    const int frameBone = mode == 2 ? -1 : mode == 1 ? bone : parent;
    if (frameBone >= 0 && frameBone < m->numBones)
    {
        float q[4] = { base[frameBone].quat[0], base[frameBone].quat[1], base[frameBone].quat[2], base[frameBone].quat[3] };
        const float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        if (l > 1e-6f)
        {
            for (float &c : q)
                c /= l;
            UnitQuatToAxis(q, pm); // rows: the parent's axes in the model
        }
    }
    // the turn in the model (180 degrees about up: x and y negated), into the parent's frame: L = Pm R Pm^T
    const float rm[3][3] = { { -1, 0, 0 }, { 0, -1, 0 }, { 0, 0, 1 } };
    float t[3][3], lm[3][3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            t[i][j] = pm[i][0] * rm[0][j] + pm[i][1] * rm[1][j] + pm[i][2] * rm[2][j];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            lm[i][j] = t[i][0] * pm[j][0] + t[i][1] * pm[j][1] + t[i][2] * pm[j][2];
    float axis[3][3], ang[3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            axis[i][j] = lm[j][i]; // (the images of the basis vectors, as rows)
    AxisToAngles(axis, ang);
    const float *extra = AwayAngles();
    for (int k = 0; k < 3; ++k)
        ang[k] += extra[k];
    const float none[3] = { 0.0f, 0.0f, 0.0f };
    DObjSetLocalTag(obj, partBits, (unsigned)bone, none, ang);
}

// a bone of any of an object's models, by name (its index in the object: the models' bones one after another)
int FindBoneAll(const DObj *obj, const char *name)
{
    if (!obj || !obj->models)
        return -1;
    int base = 0;
    for (int i = 0; i < obj->numModels; ++i)
    {
        const XModel *m = (const XModel *)obj->models[i];
        if (!m)
            return -1;
        for (int b = 0; b < m->numBones; ++b)
            if (!strcmp(BoneName(m, b), name))
                return base + b < 160 ? base + b : -1;
        base += m->numBones;
    }
    return -1;
}

int FindBone(const DObj *obj, const char *name)
{
    const XModel *m = obj && obj->models ? (const XModel *)obj->models[0] : nullptr;
    for (int b = 0; m && b < m->numBones && b < 160; ++b)
        if (!strcmp(BoneName(m, b), name))
            return b;
    return -1;
}

// the hands' bone changes, made as the engine works out a skeleton (cgame_mp/cg_pose_mp.cpp CG_DoControllers: the
// only time a bone can be set; partBits: the bones being worked out): the game's view model (its slide, its left arm
// away), the hands' own guns (their slides) and the arms (the other arm away, the fingers)
bool XrSimulated()
{
    return XrSimDvar()->current.enabled;
}

bool ReplayHead(float pos[3], float rot[4])
{
#if defined(BO1Z_HAS_OPENXR)
    if (!XrSimDvar()->current.enabled || s_replayAt < 0 || s_replayAt >= (int)s_replay.size())
        return false;
    memcpy(pos, s_replay[s_replayAt].head, sizeof(float) * 3);
    memcpy(rot, s_replay[s_replayAt].head + 3, sizeof(float) * 4);
    return true;
#else
    (void)pos;
    (void)rot;
    return false;
#endif
}

const dvar_s *VrFromMuzzleDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_shootFromMuzzle", true, 1u,
                               "VR: shots leave the gun's muzzle along its barrel (else from the eye toward where it points)");
    return d;
}

bool GunAccurate(int clientNum)
{
    return clientNum == 0 && StereoMode() == 2;
}

void XrSimLook(float &yaw, float &side)
{
    static const dvar_s *y, *x;
    if (!y)
    {
        y = _Dvar_RegisterFloat("vr_xrSimYaw", 0.0f, -180.0f, 180.0f, 0, "vr_xrSim: the simulated head's yaw, degrees (left +)");
        x = _Dvar_RegisterFloat("vr_xrSimSide", 0.0f, -2.0f, 2.0f, 0, "vr_xrSim: the simulated head moved right, metres");
    }
    yaw = y->current.value;
    side = x->current.value;
}

float XrSimPitch()
{
    return XrSimPitchDvar()->current.value;
}

bool DoControllers(const cpose_t *pose, const DObj *obj, int *partBits)
{
    if (!s_have || !obj)
        return false;
    cg_s *cg = CG_GetLocalClientGlobals(s_lc);
    // the arms' objects, as the scene hands them over (its own copies): the arms' model on something that isn't the
    // game's view model; which hand: the nearer of the two arms' places
    const XModel *m0 = obj->models ? (const XModel *)obj->models[0] : nullptr;
    int armOf = -1;
    if (pose != &cg->viewModelPose && obj != s_viewModelObj && m0 && (m0 == s_arm[0].model || m0 == s_arm[1].model) && obj->numModels == 1 && pose)
    {
        float best = 1e30f;
        for (int h = 0; h < 2; ++h)
            if (s_arm[h].ok && s_arm[h].model == m0)
            {
                float d = 0.0f;
                for (int k = 0; k < 3; ++k)
                    d += (pose->origin[k] - s_arm[h].pose.origin[k]) * (pose->origin[k] - s_arm[h].pose.origin[k]);
                if (d < best)
                {
                    best = d;
                    armOf = h;
                }
            }
        static int s_n[3];
        if (s_n[armOf + 1]++ % 900 == 0)
            Com_Printf(8, "[vr] arm object %p: hand %d (%.1f in from it)\n", (const void *)obj, armOf, sqrtf(best));
    }
    if (pose == &cg->viewModelPose || (obj == s_viewModelObj && obj->numModels > 1))
    {
        if (s_gameModelHand == 1)
        {
            const HandView &v = s_out.hands[1];
            SetGunBones(obj, partBits, v, v.data >= 0 && v.data < 3 ? v.data : 0, false, s_in.hand[1].trigger, 1);
            const int clav = FindBone(obj, "j_clavicle_le");
            if (clav >= 0)
                SwingAway(obj, partBits, clav);
        }
        return false; // (the game's own controllers too)
    }
    if (s_ikActive && s_arm[1].ok && (pose == &s_arm[1].pose || armOf == 1 || obj == s_arm[1].obj))
    {
        const float none[3] = { 0.0f, 0.0f, 0.0f };
        const dvar_s *s_test = s_ikTestDvar;
        if (s_test && s_test->current.string && *s_test->current.string)
        {
            const int b = BoneIndex(s_arm[1].model, s_test->current.string);
            const float ang[3] = { 0.0f, 60.0f, 0.0f };
            if (b >= 0)
                DObjSetLocalTag(obj, partBits, (unsigned)b, none, ang);
            static int s_tn;
            if (s_tn++ % 600 == 0)
                Com_Printf(8, "[vr] arms test: %s (bone %d of %d, %d root bones, parent %d)\n", (const char *)s_test->current.string, b,
                           s_arm[1].model->numBones, (int)s_arm[1].model->numRootBones,
                           b >= s_arm[1].model->numRootBones ? b - s_arm[1].model->parentList[b - s_arm[1].model->numRootBones] : -1);
            return true;
        }
        for (const IkSet &st : s_ikSets)
            DObjSetLocalTag(obj, partBits, (unsigned)st.bone, none, st.angles);
        return true;
    }
    for (int h = 0; h < 2; ++h)
    {
        // (by the object: the scene keeps its own copy of the pose it was given, so the pose isn't ours)
        // (the scene works with its own copies of the pose and the object: known by the pose's place, a copy of ours)
        auto samePose = [&](const cpose_t &mine) {
            return pose && pose->eType == mine.eType && pose->origin[0] == mine.origin[0] &&
                   pose->origin[1] == mine.origin[1] && pose->origin[2] == mine.origin[2] &&
                   pose->angles[1] == mine.angles[1];
        };
        if (pose == &s_handGun[h].pose || (s_handGun[h].weapon && (obj == s_handGun[h].obj || samePose(s_handGun[h].pose))))
        {
            SetGunBones(obj, partBits, s_handGun[h].view, s_handGun[h].slot, true, s_in.hand[h].trigger, h);
            return true;
        }
        if (pose == &s_arm[h].pose || armOf == h || (s_arm[h].ok && (obj == s_arm[h].obj || samePose(s_arm[h].pose))))
        {
            const ArmObj &a = s_arm[h];
            if (StereoMode() == 2 && a.model)
            {
                // the headset (looked around in): the other arm folded away entirely, each of its bones pulled back
                // onto its parent (the arms are one surface, so hiding its bones would hide this arm too), down to a
                // knot at the other shoulder, turned back behind it
                const XModel *m = a.model;
                int folded = 0;
                // the other arm sent far off with the torso it hangs from (tag_torso: the skin of each shoulder is
                // shared with it, and moving a shoulder alone stretched that skin across the view), back along the
                // model's own x (the hand's, here: towards and past the player); this arm's shoulder brought back by
                // as much, so it stays (the skin it shares with the torso stretches back there, behind the player)
                // (pulling the other arm's joints together left its hand's mesh whole around each joint, a second
                // hand; swinging it about kept it in view)
                static const float kAway[3] = { -4000.0f, 0.0f, 0.0f };
                int torso = -1, mine = -1, theirs = -1;
                for (int b = 0; b < m->numBones && b < 160; ++b)
                {
                    const char *n = BoneName(m, b);
                    if (!strcmp(n, "tag_torso"))
                        torso = b;
                    else if (!strcmp(n, h == 0 ? "j_shoulder_le" : "j_shoulder_ri") ||
                             (mine < 0 && !strcmp(n, h == 0 ? "j_clavicle_le" : "j_clavicle_ri")))
                        mine = b;
                    else if (!strcmp(n, h == 0 ? "j_shoulder_ri" : "j_shoulder_le"))
                        theirs = b;
                }
                const float zero[3] = { 0.0f, 0.0f, 0.0f };
                if (TorsoAwayDvar()->current.enabled && torso >= 0 && mine >= 0 && theirs >= 0 &&
                    m->parentList[mine - m->numRootBones] == mine - torso)
                {
                    const float back[3] = { -kAway[0], -kAway[1], -kAway[2] };
                    DObjSetLocalTag(obj, partBits, (unsigned)torso, kAway, zero);
                    DObjSetLocalTag(obj, partBits, (unsigned)mine, back, zero);
                    folded = 1;
                }
                else if (a.otherRoot)
                {
                    SwingAway(obj, partBits, a.otherRoot);
                    folded = 2;
                }
                char rootNames[64];
                snprintf(rootNames, sizeof(rootNames), " %s", folded == 1 ? "torso" : folded == 2 ? "swing" : "none");
                static int s_n[2];
                if (s_n[h]++ % 600 == 0)
                    Com_Printf(8, "[vr] %s arm: the other arm swung away (%d):%s (%d root bones in the model) (%s)\n",
                               h ? "right" : "left", folded, rootNames, (int)m->numRootBones,
                               m->name ? (const char *)m->name : "?");
            }
            else if (a.otherRoot && ArmHideDvar()->current.enabled)
                SwingAway(obj, partBits, a.otherRoot);
            if (a.model)
                for (int b = 0; b < a.model->numBones && b < 160; ++b)
                {
                    const char *n = BoneName(a.model, b);
                    if (!ForearmBone(n, h == 0))
                        continue;
                    float c;
                    if (strstr(n, "index"))
                        c = a.curlIndex;
                    else if (strstr(n, "mid") || strstr(n, "ring") || strstr(n, "pinky"))
                        c = a.curlGrip;
                    else if (strstr(n, "thumb"))
                        c = a.curlThumb * 0.5f;
                    else
                        continue;
                    if (c == 0.0f)
                        continue;
                    const float trans[3] = { 0.0f, 0.0f, 0.0f };
                    const float ang[3] = { 0.0f, 0.0f, c };
                    DObjSetLocalTag(obj, partBits, (unsigned)b, trans, ang);
                }
            return true;
        }
    }
    return false;
}

void VrUiTake(std::vector<VrUiText> &texts, std::vector<VrUiLine> &lines)
{
    std::lock_guard<std::mutex> lk(s_uiMx);
    texts = s_uiTexts;
    lines = s_uiLines;
}

// what a gun in a hand needs next to fire, worked by hand (nothing when it's ready)
void GunStep(const HandView &v, ReloadType rt, int clip, int reserve, int clipSize, int hand, char *out, size_t n)
{
    out[0] = 0;
    const char *a = hand == 1 ? "A" : "X", *b = hand == 1 ? "B" : "Y";
    const bool any = clip > 0 || reserve > 0;
    switch (rt)
    {
    case ReloadType::Magazine:
    case ReloadType::MagazineBolt:
        if (!v.magIn)
            snprintf(out, n, reserve > 0 ? "magazine in (from your belt)" : "no ammo");
        else if (clip == 0 && !v.chambered)
            snprintf(out, n, reserve > 0 ? "%s: magazine out" : "no ammo", b);
        else if (!v.chambered && rt == ReloadType::Magazine)
            snprintf(out, n, v.slideLocked ? "%s: slide release, or rack the slide" : "rack the slide", a);
        else if (!v.chambered)
            snprintf(out, n, "work the bolt");
        break;
    case ReloadType::Cell:
        if (!v.magIn)
            snprintf(out, n, reserve > 0 ? "cell in" : "no ammo");
        else if (clip == 0)
            snprintf(out, n, reserve > 0 ? "%s: cell out" : "no ammo", b);
        break;
    case ReloadType::BreakAction:
    case ReloadType::Revolver:
        if (rt == ReloadType::Revolver && v.open && v.magIn && clip == 0 && !v.casesOut)
            snprintf(out, n, "tip it muzzle up: the cases out");
        else if (v.open && clip < clipSize && reserve > 0 && (rt == ReloadType::BreakAction || !v.magIn))
            snprintf(out, n, rt == ReloadType::BreakAction ? "shells in, then %s or flick up to close"
                                                           : "speedloader in, then %s or flick to close", a);
        else if (v.open)
            snprintf(out, n, rt == ReloadType::BreakAction ? "%s or flick up: close" : "%s or flick: close", a);
        else if (clip == 0)
            snprintf(out, n, any ? "%s: open" : "no ammo", a);
        break;
    case ReloadType::TubePump:
        if (clip == 0 && !v.chambered)
            snprintf(out, n, reserve > 0 ? "shells in the port, then pump" : "no ammo");
        else if (!v.chambered)
            snprintf(out, n, "pump it");
        break;
    case ReloadType::TubeAuto:
        if (clip == 0)
            snprintf(out, n, reserve > 0 ? "shells in the port" : "no ammo");
        break;
    case ReloadType::StripperBolt:
        if (v.open && clip < clipSize && reserve > 0)
            snprintf(out, n, "a clip or rounds in, then close the bolt");
        else if (v.open || !v.chambered)
            snprintf(out, n, clip > 0 ? "work the bolt" : reserve > 0 ? "open the bolt" : "no ammo");
        break;
    case ReloadType::EnBloc:
        if (!v.magIn)
            snprintf(out, n, reserve > 0 ? "a clip in" : "no ammo");
        break;
    case ReloadType::SingleRound:
        if (!v.chambered)
            snprintf(out, n, clip > 0 || reserve > 0 ? "a round in" : "no ammo");
        break;
    default:
        break;
    }
}

void HudLabels(int localClientNum, std::vector<HudLabel> &out)
{
    out.clear();
    if (!s_have)
        return;
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    const playerState_s *ps = &cg->predictedPlayerState;
    for (int h = 0; h < 2; ++h)
    {
        const HandView &v = s_out.hands[h];
        if (v.item < 0 || v.kind != ItemKind::Gun || v.data < 0 || v.data >= 3)
            continue;
        const int w = h == 1 && s_specialWeapon && !v.dwLeft ? s_specialWeapon
                      : v.dwLeft                             ? s_slotLeftWeapon[v.data]
                                                             : s_slotWeapon[v.data];
        if (w <= 0)
            continue;
        bool shown = true;
        if (AmmoPoseDvar()->current.enabled && !HudPersistentDvar()->current.enabled)
        {
            // shown only when the gun is brought up and turned on its side to look at (rolled outward: a right hand's
            // gun to the right, a left hand's to the left), as a gun is inspected
            float up[3], fwd[3];
            const float kU[3] = { 0.0f, 1.0f, 0.0f }, kF[3] = { 0.0f, 0.0f, -1.0f };
            RotateByQuat(v.pose.rot, kU, up);
            RotateByQuat(v.pose.rot, kF, fwd);
            float side[3] = { -fwd[2], 0.0f, fwd[0] }; // (the horizontal to the gun's right: fwd x world up)
            const float sl = sqrtf(side[0] * side[0] + side[2] * side[2]);
            if (sl < 0.2f)
                continue;
            const float roll = (up[0] * side[0] + up[2] * side[2]) / sl * (h == 1 ? 1.0f : -1.0f);
            const bool raised = v.pose.pos[1] > s_in.head.pos[1] - 0.60f;
            if (roll < 0.30f || !raised)
                shown = false;
        }
        HudLabel l = {};
        l.shown = shown;
        // above the gun, a little behind its grip (where the eye falls on it)
        float p[3];
        const float local[3] = { 0.0f, 0.10f, 0.02f };
        GunPoint(v.pose, h == 0, local, p);
        ToWorld(p, l.pos);
        const WeaponVariantDef *vd = BG_GetWeaponVariantDef(w);
        const char *name = vd && vd->szDisplayName ? SEH_StringEd_GetString((char *)(const char *)vd->szDisplayName) : nullptr;
        // a dual-wield weapon's guns told apart by hand
        const bool pair = s_slotLeftWeapon[v.data] > 0 && w != s_specialWeapon;
        snprintf(l.name, sizeof(l.name), "%s%s",
                 name && *name ? name : vd && vd->szInternalName ? (const char *)vd->szInternalName : "?",
                 pair ? (v.dwLeft ? " (L)" : " (R)") : "");
        const int clip = BG_GetAmmoInClip(ps, w), reserve = BG_GetAmmoNotInClip(ps, w);
        const char *state = v.open ? "  OPEN" : !v.magIn ? "  NO MAG" : (!v.chambered && clip > 0) ? "  RACK" : "";
        snprintf(l.ammo, sizeof(l.ammo), "%d / %d%s", clip, reserve, state);
        l.low = clip == 0 || (vd && vd->iClipSize > 0 && clip * 4 <= vd->iClipSize);
        GunStep(v, s_in.reload[v.data], clip, reserve, vd ? vd->iClipSize : 0, h, l.step, sizeof(l.step));
        if (shown || l.step[0])
            out.push_back(l);
    }
}

bool DiegeticHud()
{
    return HandsActive() && !StaticHudDvar()->current.enabled;
}

void AimPoints(int localClientNum, std::vector<AimPoint> &out)
{
    out.clear();
    if (!s_have)
        return;
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    for (int h = 0; h < 2; ++h)
    {
        const HandView &v = s_out.hands[h];
        if (v.item < 0 || v.kind != ItemKind::Gun)
            continue;
        // along the barrel to the first thing it would hit (a zombie, a wall), up to 100 m: the crosshair's at the
        // right depth for both eyes
        float a[3], b[3], wa[3], wb[3];
        const float kMuzzle[3] = { 0.0f, 0.03f, -0.30f }, kFar[3] = { 0.0f, 0.03f, -1.30f };
        GunPoint(v.pose, h == 0, kMuzzle, a);
        GunPoint(v.pose, h == 0, kFar, b);
        ToWorld(a, wa);
        ToWorld(b, wb);
        float d[3] = { wb[0] - wa[0], wb[1] - wa[1], wb[2] - wa[2] };
        const float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (len < 1e-3f)
            continue;
        float end[3];
        for (int k = 0; k < 3; ++k)
            end[k] = wa[k] + d[k] / len * 4000.0f;
        trace_t tr;
        CG_LocationalTrace(&tr, wa, end, cg->clientNum, 0x280E833, false, nullptr);
        AimPoint p = {};
        for (int k = 0; k < 3; ++k)
            p.pos[k] = wa[k] + (end[k] - wa[k]) * tr.fraction;
        p.hand = h;
        p.ready = v.chambered && v.magIn && !v.open;
        out.push_back(p);
    }
}

bool ForearmPanel(int localClientNum, float pos[3], float right[3], float up[3])
{
    (void)localClientNum;
    if (!s_have || !s_in.hand[0].tracked)
        return false;
    // the left forearm raised in front of the face, its top (a watch's face) turned to the eyes
    const Pose &g = s_in.hand[0].grip;
    auto PoseTransform = [](const Pose &p, const float local[3], float out[3]) {
        RotateByQuat(p.rot, local, out);
        for (int i = 0; i < 3; ++i)
            out[i] += p.pos[i];
    };
    const float kWatch[3] = { 0.0f, 0.045f, 0.075f }; // on top of the wrist, where a watch is
    float w[3];
    PoseTransform(g, kWatch, w);
    float toEye[3] = { s_in.head.pos[0] - w[0], s_in.head.pos[1] - w[1], s_in.head.pos[2] - w[2] };
    const float dist = sqrtf(toEye[0] * toEye[0] + toEye[1] * toEye[1] + toEye[2] * toEye[2]);
    const bool always = HudPersistentDvar()->current.enabled;
    if (!always && (dist < 0.10f || dist > 0.65f || w[1] < s_in.head.pos[1] - 0.45f))
        return false;
    // not a gun in that hand, nor that hand steadying the other's
    if ((s_out.hands[0].item >= 0 && s_out.hands[0].kind == ItemKind::Gun) || s_out.hands[1].twoHanded)
        return false;
    float top[3], back[3], fwd[3];
    const float kUp[3] = { 0.0f, 1.0f, 0.0f }, kBackAx[3] = { 0.0f, 0.0f, 1.0f }, kFwd[3] = { 0.0f, 0.0f, -1.0f };
    RotateByQuat(g.rot, kUp, top);
    RotateByQuat(g.rot, kBackAx, back);
    RotateByQuat(s_in.head.rot, kFwd, fwd);
    const float facing = (top[0] * toEye[0] + top[1] * toEye[1] + top[2] * toEye[2]) / dist;
    // turned to the eyes, and across the view rather than pointing ahead (a hand reaching out isn't a look at it)
    if (!always && (facing < 0.35f || fabsf(back[0] * fwd[0] + back[1] * fwd[1] + back[2] * fwd[2]) > 0.85f))
        return false;
    // the panel's axes: across the forearm and along it, in the world
    float along[3], ax[3], wa[3], wx[3];
    const float kAlong[3] = { 0.0f, 0.045f, 0.075f - 0.0254f }, kAcross[3] = { 0.0254f, 0.045f, 0.075f };
    PoseTransform(g, kAlong, along);
    PoseTransform(g, kAcross, ax);
    ToWorld(w, pos);
    ToWorld(along, wa);
    ToWorld(ax, wx);
    for (int k = 0; k < 3; ++k)
    {
        up[k] = wa[k] - pos[k];
        right[k] = wx[k] - pos[k];
    }
    return true;
}

bool XrHeadWorldAngles(float out[3], bool world)
{
#if defined(BO1Z_HAS_OPENXR)
    Pose head;
    if (StereoMode() != 2 || !XrHead(head))
        return false;
    // the head's axes (the game's forward, left, up from OpenXR's -z, -x, y), turned by the body's yaw (the client's
    // angles; world: and the server's offset to them, delta_angles)
    static const float kBasis[3][3] = { { 0, 0, -1 }, { -1, 0, 0 }, { 0, 1, 0 } };
    const float y = (BodyYaw() + (world ? DeltaYaw() : 0.0f)) * 3.14159265f / 180.0f, c = cosf(y), sn = sinf(y);
    float ax[3][3];
    for (int a = 0; a < 3; ++a)
    {
        float v[3];
        RotateByQuat(head.rot, kBasis[a], v);
        // OpenXR (x right, y up, z back) to the body's frame (forward, left, up), then the yaw
        const float f = -v[2], l = -v[0], u = v[1];
        ax[a][0] = f * c - l * sn;
        ax[a][1] = f * sn + l * c;
        ax[a][2] = u;
    }
    AxisToAngles(ax, out);
    return true;
#else
    (void)out;
    (void)world;
    return false;
#endif
}

void XrTurn(float viewangles[3], float deltaYaw)
{
#if defined(BO1Z_HAS_OPENXR)
    if (StereoMode() != 2)
        return;
    // the right stick across: a snap turn (45 degrees; vr_turn 0) or a smooth one (vr_turn degrees a second)
    const float x = s_xrc.stick[1][0];
    static bool s_armed = true;
    static auto s_last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const float dt = std::min(0.1f, std::chrono::duration<float>(now - s_last).count());
    s_last = now;
    const float rate = TurnDvar()->current.value;
    if (rate <= 0.0f)
    {
        if (fabsf(x) < 0.3f)
            s_armed = true;
        else if (s_armed && fabsf(x) > 0.7f)
        {
            s_armed = false;
            viewangles[1] += x > 0.0f ? -45.0f : 45.0f;
        }
    }
    else if (fabsf(x) > 0.2f)
        viewangles[1] -= x * rate * dt;
    viewangles[0] = 0.0f; // (the head pitches, not the body)
    SetBodyYaw(viewangles[1], deltaYaw);
#else
    (void)viewangles;
    (void)deltaYaw;
#endif
}

void XrMove(float cmdYaw, char &forward, char &right)
{
#if defined(BO1Z_HAS_OPENXR)
    if (StereoMode() != 2)
        return;
    // the left stick: walking where the head looks, put into the frame of the command's yaw (the gun's)
    float x = s_xrc.stick[0][0], y = s_xrc.stick[0][1];
    if (x * x + y * y < 0.04f)
        return;
    float head[3];
    if (!XrHeadWorldAngles(head, false))
        return;
    const float d = (head[1] - cmdYaw) * 3.14159265f / 180.0f;
    // the move in the head's frame (forward y, right x) turned by d into the command's
    const float f = y * cosf(d) + x * sinf(d), r = x * cosf(d) - y * sinf(d);
    auto clampc = [](float v) { return (char)(signed char)std::max(-127.0f, std::min(127.0f, v * 127.0f)); };
    forward = clampc(f);
    right = clampc(r);
#else
    (void)cmdYaw;
    (void)forward;
    (void)right;
#endif
}

bool GunAimAngles(const float headIn[3], float out[3])
{
    float headXr[3];
    const bool xr = XrHeadWorldAngles(headXr, false);
    const float *head = xr ? headXr : headIn;
    if (!s_have || !s_aimValid || !AimDvar()->current.enabled)
    {
        // the headset without a gun in hand: the command looks where the head does
        if (xr)
            memcpy(out, headXr, sizeof(headXr));
        return xr;
    }
    float h[3][3], g[3][3];
    AnglesToAxis(head, h);
    for (int a = 0; a < 3; ++a)
        for (int i = 0; i < 3; ++i)
            g[a][i] = s_aimRel[a][0] * h[0][i] + s_aimRel[a][1] * h[1][i] + s_aimRel[a][2] * h[2][i];
    AxisToAngles(g, out);
    if (s_aimPointValid && AimParallaxDvar()->current.enabled)
    {
        // from the game's eye (where the shot starts) at what the barrel points at
        const playerState_s *ps = &CG_GetLocalClientGlobals(s_lc)->predictedPlayerState;
        const float eye[3] = { ps->origin[0], ps->origin[1], ps->origin[2] + ps->viewHeightCurrent };
        const float d[3] = { s_aimPoint[0] - eye[0], s_aimPoint[1] - eye[1], s_aimPoint[2] - eye[2] };
        if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > 16.0f * 16.0f)
        {
            // (in the world; the command's angles are the world's less the server's offset, delta_angles)
            float a[3];
            vectoangles(d, a);
            out[0] = a[0];
            out[1] = a[1] - DeltaYaw();
        }
        static int s_an;
        if (++s_an % 400 == 1 && GunLogDvarOn())
            Com_Printf(8, "[vr] aim from the eye %.0f %.0f %.0f (view %.0f %.0f %.0f) at %.0f %.0f %.0f\n", eye[0], eye[1],
                       eye[2], s_viewOrg[0], s_viewOrg[1], s_viewOrg[2], s_aimPoint[0], s_aimPoint[1], s_aimPoint[2]);
    }
    static int s_n;
    if (++s_n % 400 == 1)
        Com_Printf(8, "[vr] aim: head %.1f %.1f, gun %.1f %.1f\n", head[0], head[1], out[0], out[1]);
    return true;
}

bool HeadFromAim(float angles[3])
{
    // the headset: the view is the head itself (in the world: the server's angles)
    if (XrHeadWorldAngles(angles, true))
        return true;
    if (!s_have || !s_aimValid || !AimDvar()->current.enabled)
        return false;
    float g[3][3], h[3][3];
    AnglesToAxis(angles, g);
    for (int b = 0; b < 3; ++b)
        for (int i = 0; i < 3; ++i)
            h[b][i] = s_aimRel[0][b] * g[0][i] + s_aimRel[1][b] * g[1][i] + s_aimRel[2][b] * g[2][i];
    AxisToAngles(h, angles);
    return true;
}

bool WeaponPlacement(const float viewOrigin[3], const float (*viewAxis)[3], float origin[3], float axis[3][3], bool *hide)
{
    {
        static int s_wn;
        if (s_wn++ % 600 == 0 && GunLogDvarOn())
            Com_Printf(8, "[vr] gun parts: placing the game's gun (have %d, gun hand %d)\n", s_have ? 1 : 0, s_out.gunHandForActive);
    }
    (void)viewOrigin;
    (void)viewAxis;
    *hide = false;
    if (!s_have)
        return false;
    if (s_gameModelHand != 1)
    {
        *hide = true; // in no hand (holstered, dropped), or in the left (drawn as its model alone: BuildDrawList)
        return false;
    }
    float hand[3], ha[3][3];
    // (tag_weapon's place: the controller's, moved so the game's own grip is in the controller: GameGunTag)
    if (!GameGunTag(hand, ha, true))
        return false;
    memcpy(origin, hand, sizeof(hand));
    memcpy(axis, ha, sizeof(ha));
    {
        // (testing: where the slide and the foregrip are reached for, against where the game's gun draws them)
        static int s_sn;
        if (s_sn++ % 600 == 0 && GunLogDvarOn())
        {
            const int slot = s_in.activeSlot >= 0 && s_in.activeSlot < 3 ? s_in.activeSlot : 0;
            const GunProfile &gp = ProfileFor(s_in, slot);
            float sb[3], sw[3], fb[3], fw[3];
            GunPoint(s_in.hand[1].grip, false, gp.slide, sb);
            GunPoint(s_in.hand[1].grip, false, gp.foregrip, fb);
            ToWorld(sb, sw);
            ToWorld(fb, fw);
            float rp[3], rr[3][3];
            const char *names[] = { "j_slide", "tag_slide", "j_bolt", "j_charging_handle", "j_cocking_handle", "j_pump" };
            for (const char *n : names)
                if (ViewModelBoneInTag(n, rp, rr))
                {
                    float vw[3];
                    for (int k = 0; k < 3; ++k)
                        vw[k] = hand[k] + rp[0] * ha[0][k] + rp[1] * ha[1][k] + rp[2] * ha[2][k];
                    const float d[3] = { vw[0] - sw[0], vw[1] - sw[1], vw[2] - sw[2] };
                    Com_Printf(8, "[vr] gun parts: %s drawn %.1f in from where it's reached for (foregrip reach at %.0f %.0f %.0f)\n", n,
                               sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), fw[0], fw[1], fw[2]);
                    break;
                }
            float wp2[3], r2[3][3];
            const bool wr = ViewModelBoneInTag("j_wrist_ri", wp2, r2);
            Com_Printf(8, "[vr] gun parts: the game's right wrist %s, at %.1f %.1f %.1f from tag_weapon\n", wr ? "found" : "not found",
                       wr ? wp2[0] : 0.0f, wr ? wp2[1] : 0.0f, wr ? wp2[2] : 0.0f);
        }
    }
    // the game's view model holds its gun at tag_weapon, somewhere ahead of and below its own origin (where the
    // camera would be) and moving with its animations: placed so that tag_weapon is in the hand, the gun is where
    // the hand is and as the other guns are held (AddHandGuns), not floating off by the view model's offset
    cg_s *cg = CG_GetLocalClientGlobals(s_lc);
    ViewModelInfo *vmi = CG_GetLocalClientViewModelInfo(s_lc);
    DObj *vm = vmi ? (DObj *)vmi->viewModelDObj.get() : nullptr;
    unsigned char bone = 254;
    if (vm && DObjGetBoneIndex(vm, scr_const.tag_weapon, &bone, -1))
    {
        const DObjAnimMat *m = CG_DObjGetLocalBoneMatrix(&cg->viewModelPose, vm, bone);
        if (m)
        {
            // (the skeleton is in the world, computed with the view model's last placement: back into the model's own
            // frame through that placement)
            float wt[3][3], pa[3][3], tm[3][3], tp[3];
            ConvertQuatToMat(m, wt);
            const cpose_t &vp = cg->viewModelPose;
            AnglesToAxis(vp.angles, pa);
            const float rel[3] = { m->trans[0] - vp.origin[0], m->trans[1] - vp.origin[1], m->trans[2] - vp.origin[2] };
            for (int i = 0; i < 3; ++i)
            {
                tp[i] = rel[0] * pa[i][0] + rel[1] * pa[i][1] + rel[2] * pa[i][2];
                for (int j = 0; j < 3; ++j)
                    tm[i][j] = wt[i][0] * pa[j][0] + wt[i][1] * pa[j][1] + wt[i][2] * pa[j][2];
            }
            // the tag's axes (tm, in the model) to be the hand's: the model's axes are tm^T times the hand's
            for (int j = 0; j < 3; ++j)
                for (int k = 0; k < 3; ++k)
                    axis[j][k] = tm[0][j] * ha[0][k] + tm[1][j] * ha[1][k] + tm[2][j] * ha[2][k];
            for (int k = 0; k < 3; ++k)
                origin[k] = hand[k] - (tp[0] * axis[0][k] + tp[1] * axis[1][k] + tp[2] * axis[2][k]);
            static int s_n;
            if (++s_n % 300 == 1)
                Com_Printf(8, "[vr] view model tag_weapon %d: at %.1f %.1f %.1f (w %.2f), quat %.2f %.2f %.2f %.2f; hand %.0f %.0f %.0f, "
                              "model at %.0f %.0f %.0f\n", bone, tp[0], tp[1], tp[2], m->transWeight,
                           m->quat[0], m->quat[1], m->quat[2], m->quat[3], hand[0], hand[1], hand[2], origin[0], origin[1],
                           origin[2]);
        }
    }
    return true;
}

void AddPropDrawSurfs()
{
    if (!s_have)
        return;
    GfxScaledPlacement pl;
    static int s_frame;
    ++s_frame;
    for (auto &kv : s_props)
    {
        Prop &p = kv.second;
        if (!p.model || s_droppedDrawn.count(kv.first))
            continue;
        Vec3Copy(p.pos, pl.base.origin);
        memcpy(pl.base.quat, p.quat, sizeof(pl.base.quat));
        pl.scale = 1.0f;
        // pointed at by a hand: highlighted (it swells and bobs, lifted a little)
        if (s_out.hands[0].hover == kv.first || s_out.hands[1].hover == kv.first)
        {
            pl.scale = 1.12f + 0.06f * sinf(s_frame * 0.25f);
            pl.base.origin[2] += 2.0f + 1.5f * sinf(s_frame * 0.12f);
        }
        if (IsRoundStack(p.kind, p.data))
        {
            // a dropped magazine of rounds: drawn as its stack (its physics is one round's box)
            float axis[3][3];
            UnitQuatToAxis(p.quat, axis);
            const float base[3] = { pl.base.origin[0], pl.base.origin[1], pl.base.origin[2] };
            float ra[3][3];
            RoundAxis(axis, ra);
            AxisToQuat(ra, pl.base.quat);
            for (int i = 0; i < kMagRounds; ++i)
            {
                float off[3];
                RoundStackOffset(i, axis, off);
                for (int k = 0; k < 3; ++k)
                    pl.base.origin[k] = base[k] + off[k];
                R_FilterXModelIntoScene(p.model, &pl, 0, &p.lighting, 0.0f);
            }
            continue;
        }
        R_FilterXModelIntoScene(p.model, &pl, 0, &p.lighting, 0.0f);
    }
    for (size_t i = 0; i < s_draw.size(); ++i)
    {
        const DrawItem &d = s_draw[i];
        Vec3Copy(d.pos, pl.base.origin);
        memcpy(pl.base.quat, d.quat, sizeof(pl.base.quat));
        pl.scale = d.scale;
        R_FilterXModelIntoScene(d.model, &pl, 0, &s_drawLighting[i], 0.0f);
    }
}
const dvar_s *ArmFadeDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_armFade", 3.0f, 0.0f, 12.0f, 1u,
                                "VR: the upper arms fade out toward their cut edge, on the chest's side, over this many inches (0: a hard edge)");
    return d;
}

void ArmFadeVerts(const void *surface, void *vertsV, unsigned count, const float viewOffset[3])
{
    const float len = ArmFadeDvar()->current.value;
    if (!surface || !vertsV || !count || len <= 0.0f)
        return;
    float line[2][2][3], armLen[2];
    bool set[2];
    {
        std::lock_guard<std::mutex> lk(s_fadeMx);
        memcpy(line, s_armLine, sizeof(line));
        memcpy(armLen, s_armLen, sizeof(armLen));
        memcpy(set, s_armLineSet, sizeof(set));
    }
    if (!set[0] && !set[1])
        return;
    for (int h = 0; h < 2; ++h)
        for (int k = 0; k < 3; ++k)
            line[h][0][k] -= viewOffset[k]; // (the skinned vertices are less the view offset)
    // which surfaces are the arms' (their draws faded)
    bool known = false;
    for (auto &a : s_armSurfs)
        if (a.load() == surface)
            known = true;
    for (int i = 0; !known && i < 24; ++i)
    {
        const void *e = nullptr;
        if (s_armSurfs[i].compare_exchange_strong(e, surface))
            known = true;
    }
    GfxPackedVertex *v = (GfxPackedVertex *)vertsV;
    // each vertex's arm (the line it's nearer), how far along it from the shoulder; the cut edge: the least along
    float minAlong[2] = { 1e9f, 1e9f };
    auto along = [&](const float p[3], int &arm) {
        float best = 1e9f, a = 0.0f;
        arm = -1;
        for (int h = 0; h < 2; ++h)
        {
            if (!set[h])
                continue;
            const float d[3] = { p[0] - line[h][0][0], p[1] - line[h][0][1], p[2] - line[h][0][2] };
            const float t = d[0] * line[h][1][0] + d[1] * line[h][1][1] + d[2] * line[h][1][2];
            const float perp2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2] - t * t;
            if (perp2 < best)
            {
                best = perp2;
                a = t;
                arm = h;
            }
        }
        // (the upper arm only: near its line (within its girth), short of the elbow; the forearm, the hand: no)
        return arm >= 0 && best < 4.5f * 4.5f && a < armLen[arm] - 1.0f ? a : 1e9f;
    };
    for (unsigned i = 0; i < count; ++i)
    {
        int arm;
        const float a = along(v[i].xyz, arm);
        if (arm >= 0 && a < 1e8f)
            minAlong[arm] = std::min(minAlong[arm], a);
    }
    // only the cut edge's side toward the chest fades (the inside of the arm, where the cut shows against the body); its
    // outside, seen from the side and behind, stays whole. Toward the chest: from each shoulder toward the point between
    // the two, across the arm
    float toChest[2][3] = {};
    bool chest[2] = { false, false };
    if (set[0] && set[1])
        for (int h = 0; h < 2; ++h)
        {
            float c[3];
            for (int k = 0; k < 3; ++k)
                c[k] = (line[0][0][k] + line[1][0][k]) * 0.5f - line[h][0][k];
            const float t = c[0] * line[h][1][0] + c[1] * line[h][1][1] + c[2] * line[h][1][2];
            for (int k = 0; k < 3; ++k)
                c[k] -= t * line[h][1][k];
            const float l = sqrtf(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
            if (l > 0.5f)
            {
                for (int k = 0; k < 3; ++k)
                    toChest[h][k] = c[k] / l;
                chest[h] = true;
            }
        }
    for (unsigned i = 0; i < count; ++i)
    {
        int arm;
        const float a = along(v[i].xyz, arm);
        float f = 1.0f;
        if (arm >= 0 && a < 1e8f && minAlong[arm] < 1e8f)
        {
            f = std::max(0.0f, std::min(1.0f, (a - minAlong[arm]) / len));
            if (chest[arm] && f < 1.0f)
            {
                float r[3];
                for (int k = 0; k < 3; ++k)
                    r[k] = v[i].xyz[k] - line[arm][0][k] - a * line[arm][1][k];
                const float rl = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
                const float inner = rl > 1e-3f ? (r[0] * toChest[arm][0] + r[1] * toChest[arm][1] + r[2] * toChest[arm][2]) / rl : 1.0f;
                // (full on the chest's side, none from the arm's side round to its outside: eased between)
                const float x = std::max(0.0f, std::min(1.0f, (inner + 0.25f) / 0.75f));
                const float w = x * x * (3.0f - 2.0f * x);
                f = 1.0f - w * (1.0f - f);
            }
        }
        // anything of the arms right at the eye (a gun raised to the face to aim: the forearm behind the hand swings
        // back past the cheek, into the view): faded out there, from 7 inches in to gone by 3 (these vertices are
        // the eye's own: the view's origin at it)
        {
            const float *p = v[i].xyz;
            const float de = sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
            if (de < 7.0f)
                f *= std::max(0.0f, (de - 3.0f) / 4.0f);
        }
        v[i].color.array[3] = (unsigned char)(f * 255.0f + 0.5f);
    }
    {
        // (testing, vr_gunLog: what the fade did)
        static std::atomic<int> s_n{ 0 };
        if (s_n.fetch_add(1) % 900 == 0 && GunLogDvarOn())
        {
            int faded = 0;
            for (unsigned i = 0; i < count; ++i)
                faded += v[i].color.array[3] < 250;
            Com_Printf(8, "[vr] arm fade: surface %p, %u vertices, %d faded; cut at %.1f / %.1f in along the arms\n",
                       surface, count, faded, minAlong[0], minAlong[1]);
        }
    }
}

bool IsArmSurface(const void *surface)
{
    if (!surface || ArmFadeDvar()->current.value <= 0.0f)
        return false;
    for (auto &a : s_armSurfs)
        if (a.load() == surface)
            return true;
    return false;
}

bool ArmTaper(const void *boneMat, int bone, const float viewOffset[3], float point[3], float axis[3], float *scale)
{
    if (!boneMat)
        return false;
    // (the renderer's copy of the skeleton: the arm's bone known by where it is)
    const float *t = ((const DObjAnimMat *)boneMat)->trans;
    for (ArmTaperFrame &f : s_taper)
    {
        if (!f.mats.load())
            continue;
        for (int i = 0; i < 6; ++i)
            if (f.bone[i] == bone && fabsf(f.key[i][0] - t[0]) < 0.05f && fabsf(f.key[i][1] - t[1]) < 0.05f &&
                fabsf(f.key[i][2] - t[2]) < 0.05f)
            {
                std::lock_guard<std::mutex> lk(s_taperMx);
                for (int k = 0; k < 3; ++k)
                {
                    point[k] = f.point[i][k] - viewOffset[k];
                    axis[k] = f.axis[i][k];
                }
                *scale = f.scale[i];
                s_taperHits.fetch_add(1);
                return true;
            }
    }
    return false;
}

} // namespace bo1vr

// a VR player's shot with a gun that isn't their weapon in use (cgame_mp/cg_servercmds_mp.cpp "bo1_vrshot"): its sound
// (the third-person one) and its world flash where the shooter is, for every other player, VR or flatscreen
void CG_VrRemoteShot(int localClientNum, int clientNum, int weapon, const float *muzzle)
{
    cg_s *cg = CG_GetLocalClientGlobals(localClientNum);
    if (clientNum == cg->predictedPlayerState.clientNum || weapon <= 0)
        return;
    const WeaponDef *d = BG_GetWeaponDef((unsigned)weapon);
    if (!d)
        return;
    // the shooter's model's right hand would be better; their eye (the server's muzzle point) is close enough to hear
    float org[3] = { muzzle[0], muzzle[1], muzzle[2] - 6.0f };
    if (d->fireSound)
        CG_PlaySound(localClientNum, org, 0, false, 1.0f, (const char *)d->fireSound);
    if (d->worldFlashEffect)
    {
        const float axis[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
        FX_PlayOrientedEffect(localClientNum, d->worldFlashEffect, cg->time, org, axis);
    }
}
