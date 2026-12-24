// BOZportable VR: the body and hands in the game (see bo1_vr_body.h): their events become the game's own commands, and
// the gun is drawn where the gun hand holds it.
//
// Without a headset the hands are simulated (vr_previewHands 1, with vr_preview): the gun hand in front, low and to the
// side, and "vr_simGesture grenade | reload | shoulder1 | shoulder2 | hip | melee" plays one gesture through the whole
// path, so the holsters, the commands and the gun's placement can be tried on a PC or handheld.
#include "bo1_vr.h"
#include "bo1_vr_body.h"

#include <qcommon/cmd.h>
#include <universal/dvar.h>
#include <universal/com_math.h>

#include <cmath>
#include <cstring>
#include <string>

void __cdecl Com_Printf(int channel, const char *fmt, ...);
void __cdecl Cbuf_AddText(int localClientNum, const char *text);

namespace bo1vr
{
namespace
{
Body s_body;
BodyOutput s_out;
BodyInput s_in;
bool s_haveInput;
std::string s_nextFrameCmds; // a key's release, a frame after its press
int s_weaponSlot;

const dvar_s *HandsDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterInt("vr_previewHands", 0, 0, 2, 0,
                              "VR groundwork: 1 simulates the controllers (with vr_preview): the gun held by a hand, "
                              "vr_simGesture to play a gesture; 2 plays every gesture in turn");
    return d;
}

const dvar_s *GunHandDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterInt("vr_gunHand", 1, 0, 1, 1u, "VR: the hand that holds the gun (1 right, 0 left)");
    return d;
}

const dvar_s *GunOffsetDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterVec3("vr_gunOffset", 0.0f, 0.0f, 0.0f, -50.0f, 50.0f, 1u,
                               "VR: from the gun hand's grip to where the game's gun model is placed (inches: forward, "
                               "left, up, in the gun's frame)");
    return d;
}

// a scripted gesture for the simulated hands
struct Gesture
{
    int kind = -1; // 0 grenade, 1 reload, 2 shoulder (gun side), 3 shoulder (other), 4 hip, 5 melee
    int frame = 0;
} s_gesture;

const char *const kGestures[] = { "grenade", "reload", "shoulder1", "shoulder2", "hip", "melee" };

void SimGesture_f()
{
    const char *name = Cmd_Argv(1);
    for (int i = 0; i < 6; ++i)
        if (!strcmp(name, kGestures[i]))
        {
            s_gesture.kind = i;
            s_gesture.frame = 0;
            Com_Printf(0, "vr_simGesture: %s\n", name);
            return;
        }
    Com_Printf(0, "vr_simGesture grenade | reload | shoulder1 | shoulder2 | hip | melee\n");
}
cmd_function_s s_simGestureCmd;

void Lerp3(const float a[3], const float b[3], float t, float out[3])
{
    for (int i = 0; i < 3; ++i)
        out[i] = a[i] + (b[i] - a[i]) * t;
}

// the simulated controllers: rest poses, and the gesture's keyframes
void Simulate(BodyInput &in)
{
    const int gun = s_body.cfg.gunHand, off = 1 - gun;
    const float side = gun == 1 ? 1.0f : -1.0f;
    in.head = { { 0.0f, 1.7f, 0.0f }, { 0.0f, 0.0f, 0.0f, 1.0f } };
    for (int h = 0; h < 2; ++h)
    {
        HandInput &hi = in.hand[h];
        hi.tracked = true;
        hi.grip.rot[0] = hi.grip.rot[1] = hi.grip.rot[2] = 0.0f;
        hi.grip.rot[3] = 1.0f;
        memset(hi.vel, 0, sizeof(hi.vel));
        hi.squeeze = 0.0f;
        hi.buttonB = false;
    }
    // at rest: the gun low and to the side, the off hand under it
    const float gunRest[3] = { 0.17f * side, 1.42f, -0.38f }, offRest[3] = { 0.10f * side, 1.36f, -0.30f };
    memcpy(in.hand[gun].grip.pos, gunRest, sizeof(gunRest));
    memcpy(in.hand[off].grip.pos, offRest, sizeof(offRest));
    if (s_gesture.kind < 0)
        return;
    const int f = s_gesture.frame++;
    float zone[3], t;
    switch (s_gesture.kind)
    {
    case 0: // off hand: chest, grab, throw forward
        s_body.ZonePoint(in.head, Body::ZoneChest, zone);
        t = std::fmin(1.0f, f / 10.0f);
        Lerp3(offRest, zone, t, in.hand[off].grip.pos);
        if (f >= 12 && f < 24)
            in.hand[off].squeeze = 1.0f;
        if (f >= 20 && f <= 24) // moving fast up to and at the release: a throw
        {
            in.hand[off].grip.pos[2] -= 0.1f * (f - 19);
            in.hand[off].vel[2] = -4.0f;
            in.hand[off].vel[1] = 1.0f;
        }
        if (f > 30)
            s_gesture.kind = -1;
        break;
    case 1: // gun hand's B (the magazine drops), off hand: hip, grab, to the magwell
    {
        in.hand[gun].buttonB = f < 3;
        s_body.ZonePoint(in.head, off == 0 ? Body::ZoneHipLeft : Body::ZoneHipRight, zone);
        if (f < 15)
            Lerp3(offRest, zone, std::fmin(1.0f, f / 10.0f), in.hand[off].grip.pos);
        else
        {
            float mw[3];
            RotateByQuat(in.hand[gun].grip.rot, s_body.cfg.magwell, mw);
            for (int i = 0; i < 3; ++i)
                mw[i] += in.hand[gun].grip.pos[i];
            Lerp3(zone, mw, std::fmin(1.0f, (f - 15) / 10.0f), in.hand[off].grip.pos);
        }
        if (f >= 12 && f < 30)
            in.hand[off].squeeze = 1.0f;
        if (f > 34)
            s_gesture.kind = -1;
        break;
    }
    case 2:
    case 3:
    case 4: // gun hand: over a shoulder (or to its hip), grab, back
    {
        const Body::Zone z = s_gesture.kind == 4 ? (gun == 1 ? Body::ZoneHipRight : Body::ZoneHipLeft)
                             : (s_gesture.kind == 2) == (gun == 1) ? Body::ZoneShoulderRight
                                                                   : Body::ZoneShoulderLeft;
        s_body.ZonePoint(in.head, z, zone);
        t = f < 14 ? std::fmin(1.0f, f / 10.0f) : std::fmax(0.0f, 1.0f - (f - 14) / 10.0f);
        Lerp3(gunRest, zone, t, in.hand[gun].grip.pos);
        if (f >= 11 && f < 14)
            in.hand[gun].squeeze = 1.0f;
        if (f > 26)
            s_gesture.kind = -1;
        break;
    }
    case 5: // off hand: a fast swing
        in.hand[off].vel[0] = 3.5f * side;
        if (f > 2)
            s_gesture.kind = -1;
        break;
    }
}

// the events, as the game's commands (a press now, its release next frame)
void Apply(int localClientNum, const BodyOutput &out)
{
    if (!s_nextFrameCmds.empty())
    {
        Cbuf_AddText(localClientNum, s_nextFrameCmds.c_str());
        s_nextFrameCmds.clear();
    }
    for (const BodyEvent &e : out.events)
    {
        switch (e.type)
        {
        case BodyEventType::GrenadeGrab:
            Cbuf_AddText(localClientNum, "+frag\n");
            break;
        case BodyEventType::GrenadeThrow:
        case BodyEventType::GrenadeDrop:
            // (the throw's direction and strength from the hand's velocity: a later step; the game throws forward)
            Cbuf_AddText(localClientNum, "-frag\n");
            break;
        case BodyEventType::MagInsert:
            Cbuf_AddText(localClientNum, "+reload\n");
            s_nextFrameCmds += "-reload\n";
            break;
        case BodyEventType::Melee:
            Cbuf_AddText(localClientNum, "+melee\n");
            s_nextFrameCmds += "-melee\n";
            break;
        case BodyEventType::WeaponSlot:
            // the game cycles its weapons: one step to another slot (the inventory's own order; a later step: pick
            // the slot's weapon itself)
            if (e.slot != s_weaponSlot)
            {
                Cbuf_AddText(localClientNum, "weapnext\n");
                s_weaponSlot = e.slot;
            }
            break;
        default:
            break;
        }
        static const char *const kNames[] = { "grenade grab", "grenade throw", "grenade drop", "magazine eject",
                                              "magazine grab", "magazine in (reload)", "weapon slot", "melee",
                                              "holster reached" };
        Com_Printf(8, "[vr] %s (hand %d, slot %d)\n", kNames[(int)e.type], e.hand, e.slot);
    }
}
} // namespace

bool BodyFrame(int localClientNum, float dt)
{
    static bool s_registered;
    if (!s_registered)
    {
        s_registered = true;
        Cmd_AddCommandInternal("vr_simGesture", SimGesture_f, &s_simGestureCmd);
    }
    s_haveInput = false;
    if (StereoMode() == 1 && HandsDvar()->current.integer)
    {
        // vr_previewHands 2: every gesture in turn, one every 2 s (a test run)
        static int s_loop;
        if (HandsDvar()->current.integer == 2 && s_gesture.kind < 0 && ++s_loop % 120 == 0)
        {
            // (no grenade in the loop: one thrown into the spawn room's furniture keeps killing the player)
            s_gesture.kind = 1 + (s_loop / 120 - 1) % 5;
            s_gesture.frame = 0;
            Com_Printf(8, "[vr] gesture: %s\n", kGestures[s_gesture.kind]);
        }
        s_body.cfg.gunHand = GunHandDvar()->current.integer;
        Simulate(s_in);
        s_haveInput = true;
    }
    // (the headset's controllers: OpenXR's actions fill s_in here)
    if (!s_haveInput)
        return false;
    s_in.dt = dt > 0.0f ? dt : 1.0f / 60.0f;
    s_body.Update(s_in, s_out);
    Apply(localClientNum, s_out);
    return true;
}

bool WeaponPlacement(const float viewOrigin[3], const float (*viewAxis)[3], float origin[3], float axis[3][3])
{
    if (!s_haveInput || !s_out.weaponValid)
        return false;
    // the gun's pose relative to the head (the game's view is the head)
    const Pose &w = s_out.weapon, &head = s_in.head;
    const float headInv[4] = { -head.rot[0], -head.rot[1], -head.rot[2], head.rot[3] };
    float rel[3] = { w.pos[0] - head.pos[0], w.pos[1] - head.pos[1], w.pos[2] - head.pos[2] }, relHead[3];
    RotateByQuat(headInv, rel, relHead);
    float off[3];
    XrToGame(viewAxis, relHead, off);
    // the gun's axes: OpenXR's forward / left / up turned by its rotation relative to the head, into the world
    static const float kBasis[3][3] = { { 0, 0, -1 }, { -1, 0, 0 }, { 0, 1, 0 } };
    for (int a = 0; a < 3; ++a)
    {
        float v[3], vh[3];
        RotateByQuat(w.rot, kBasis[a], v);
        RotateByQuat(headInv, v, vh);
        const float m[3] = { vh[0] / 39.3701f, vh[1] / 39.3701f, vh[2] / 39.3701f };
        XrToGame(viewAxis, m, axis[a]);
    }
    const float *g = GunOffsetDvar()->current.vector;
    for (int i = 0; i < 3; ++i)
        origin[i] = viewOrigin[i] + off[i] + axis[0][i] * g[0] + axis[1][i] * g[1] + axis[2][i] * g[2];
    return true;
}
} // namespace bo1vr
