// BOZportable VR: the player's body and hands (bo1_vr_body.cpp).
//
// From the head and the two controllers' poses this works out what the hands are doing: holding the gun (and, with the
// other hand on its front, aiming it two-handed), taking a grenade from the chest and throwing it, taking a magazine
// from the hip and putting it into the gun (a reload), reaching over a shoulder for another weapon, and swinging a hand
// for a melee. The game reacts to the events it produces (bo1_vr.cpp turns them into the game's own commands), and the
// gun is drawn where the weapon pose says.
//
// Everything here is in OpenXR's frame (metres; x right, y up, -z forward), relative to the tracking space's floor-level
// origin; nothing here touches the engine, so it can be tested on its own (tools/vr_body_test.cpp).
#pragma once

#include "bo1_vr.h"

#include <cstdint>
#include <vector>

namespace bo1vr
{
struct HandInput
{
    bool tracked = false;
    Pose grip = { { 0, 0, 0 }, { 0, 0, 0, 1 } }; // the controller's grip pose (the palm)
    float vel[3] = {};                           // linear velocity, m/s
    float trigger = 0.0f, squeeze = 0.0f;        // 0..1
    bool buttonA = false, buttonB = false;       // A / X, B / Y
};

struct BodyInput
{
    Pose head = { { 0, 1.7f, 0 }, { 0, 0, 0, 1 } };
    HandInput hand[2]; // 0 left, 1 right
    float dt = 1.0f / 90.0f;
};

enum class BodyEventType : uint8_t
{
    GrenadeGrab,  // a hand took a grenade from the chest (the game starts cooking it: +frag)
    GrenadeThrow, // and let go of it moving: thrown with vel (-frag)
    GrenadeDrop,  // let go of it still: put back (the game throws it at the feet for now: -frag)
    MagEject,     // the gun's magazine dropped (the button on the gun hand)
    MagGrab,      // the other hand took a magazine from its hip
    MagInsert,    // and put it into the gun: a reload (+reload)
    WeaponSlot,   // a hand reached over a shoulder (slot 0 right, 1 left) or to the gun-side hip (slot 2) for a weapon
    Melee,        // a fast swing of an empty hand (+melee)
    ZoneEnter,    // an empty hand reached a holster (a haptic tick)
};

struct BodyEvent
{
    BodyEventType type;
    int hand;
    int slot;
    float vel[3];
};

struct BodyConfig
{
    int gunHand = 1;               // 1 right-handed, 0 left-handed
    float torsoFollowDeg = 40.0f;  // the body turns after the head when it turns further than this
    float zoneRadius = 0.14f;      // holsters' size, metres
    float throwSpeed = 1.2f;       // a grenade let go faster than this is thrown
    float meleeSpeed = 2.6f;       // a swing faster than this is a melee
    float magwellReach = 0.12f;    // a magazine this close to the magwell goes in
    float foregripReach = 0.22f;   // the off hand this close to the foregrip steadies the gun
    float squeezeOn = 0.7f, squeezeOff = 0.35f;
    // where things are on the gun (from the grip pose, metres, the gun's frame: x right, y up, -z along the barrel)
    float magwell[3] = { 0.0f, -0.06f, -0.10f };
    float foregrip[3] = { 0.0f, -0.02f, -0.30f };
};

struct BodyOutput
{
    std::vector<BodyEvent> events;
    float haptic[2] = {};    // 0..1, this frame's pulse per hand
    bool weaponValid = false;
    Pose weapon;             // the gun (its grip), steadied by the off hand when two-handed
    bool twoHanded = false;
    bool magOut = false;     // the magazine has been dropped and not yet replaced
    int holding[2] = {};     // per hand: 0 nothing, 1 the gun, 2 a grenade, 3 a magazine
    float torsoYaw = 0.0f;   // radians, the body's facing (the holsters follow it)
};

class Body
{
public:
    BodyConfig cfg;
    void Update(const BodyInput &in, BodyOutput &out);

    // the holsters, as points in the tracking space (for drawing them, and for the tests)
    enum Zone
    {
        ZoneChest,
        ZoneHipLeft,
        ZoneHipRight,
        ZoneShoulderLeft,
        ZoneShoulderRight,
        ZoneCount
    };
    void ZonePoint(const Pose &head, Zone z, float out[3]) const;

private:
    float m_torsoYaw = 0.0f;
    bool m_torsoInit = false;
    bool m_squeezing[2] = {};
    bool m_bWas[2] = {};
    int m_holding[2] = { 0, 0 };
    int m_inZone[2] = { -1, -1 };
    float m_meleeCooldown[2] = {};
    bool m_magOut = false;
};
} // namespace bo1vr
