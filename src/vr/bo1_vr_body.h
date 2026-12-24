// BOZportable VR: the player's body, hands and the things they hold (bo1_vr_body.cpp).
//
// Both hands work alike and on their own: either can hold a gun (ambidextrous: a gun's grip, foregrip, magwell, slide and
// ejection port mirror for the left hand), a grenade, a magazine or shotgun shell, a perk soda, or nothing. Things let go
// of anywhere but a holster fall into the world as physical objects; an empty hand pointed at one highlights it, and
// squeezing pulls it to the hand (a telekinetic grab), or picks it up directly when it is in reach.
//
//   guns      trigger fires only with a round chambered; the gun hand's B / Y drops the magazine (it falls); a
//             magazine taken from a hip and pushed into the magwell reloads; an empty gun is racked by pulling its
//             slide / charging handle / bolt / pump back with the other hand (a live round flies out if one was
//             chambered); the other hand on the foregrip steadies the aim; let go over a shoulder or at the hip
//             holsters it, anywhere else drops it
//   grenades  taken from the chest with the pin in; the other hand pulls the pin (or the holding hand's trigger); let
//             go with the pin out: the lever flies and it is thrown with the hand's velocity; with the pin in it just
//             falls (and can be picked up again)
//   sodas     a bought perk's bottle appears in front of the player: drink it by tipping it at the mouth
//
// Everything here is in OpenXR's frame (metres; x right, y up, -z forward) and touches no engine code: the world the
// things fall into is behind the World interface (the engine's physics in the game, a simple one in
// tools/vr_body_test.cpp).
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

// the kinds of gun: where things are on them (GunProfiles in bo1_vr_body.cpp)
enum class GunType : uint8_t
{
    Pistol,     // slide on top, magazine in the grip
    Smg,
    Rifle,      // charging handle at the back
    Mg,
    PumpShotgun, // shells one at a time into the loading port, the pump racks
    AutoShotgun,
    BoltSniper, // the bolt racks
    Launcher,   // no slide: a round straight into the breech
    Wonder,     // ray gun, thundergun ...: a cell into the magwell, no slide
    Count
};

struct BodyInput
{
    Pose head = { { 0, 1.7f, 0 }, { 0, 0, 0, 1 } };
    HandInput hand[2]; // 0 left, 1 right
    float dt = 1.0f / 90.0f;
    // the game's side: its weapons (by slot), the one in use, its rounds
    int weaponCount = 1;
    GunType gunType[3] = { GunType::Pistol, GunType::Pistol, GunType::Pistol };
    int activeSlot = 0;
    int clipAmmo = 8;
    int grenades = 2; // the game's frag grenades left (the chest pouch is empty without)
};

enum class ItemKind : uint8_t
{
    Gun,      // data: the weapon slot
    Grenade,
    Magazine,
    Shell,
    Soda,     // data: the perk's letter (bo1_bottom.h); empty once drunk
    Pin,
};

// the world the things fall into (the engine's physics); poses in OpenXR's tracking space
struct World
{
    virtual ~World() = default;
    virtual void Spawn(int item, ItemKind kind, int data, const Pose &pose, const float vel[3]) = 0;
    virtual bool GetPose(int item, Pose &pose) = 0; // false: gone (fell out of the world)
    virtual void Remove(int item) = 0;
};

enum class BodyEventType : uint8_t
{
    Fire,          // the trigger of the gun in use, with a round chambered (+attack)
    FireRelease,   // (-attack)
    DryFire,       // the trigger with nothing chambered (a click)
    SelectSlot,    // the game should switch to this slot's weapon (a gun in hand that isn't the one in use)
    MagEject,      // the magazine dropped out
    MagInsert,     // a magazine went into the magwell: a reload (+reload)
    ShellInsert,   // a shell into a tube-fed shotgun
    Rack,          // the slide / bolt / pump went back and forward
    RoundEjected,  // a live round flew out of the port
    GrenadeTaken,
    PinPulled,
    GrenadeThrow,  // pin out, let go: thrown with vel (the game's +frag / -frag)
    SodaDrunk,     // data: the perk's letter
    ItemDropped,
    ItemGrabbed,   // in reach, or pulled in
    PullStart,     // a telekinetic pull began
    Holstered,
    Melee,
    ZoneEnter,
};

struct BodyEvent
{
    BodyEventType type;
    int hand;
    int slot; // the weapon slot, the item, the zone, or the soda's letter
    float vel[3];
};

struct BodyConfig
{
    float torsoFollowDeg = 40.0f;
    float zoneRadius = 0.14f;
    float throwSpeed = 1.2f;
    float meleeSpeed = 2.6f;
    float reach = 0.12f;         // a hand this close to a thing grabs it
    float partReach = 0.07f;     // ... to a magwell, a slide, a pin
    float foregripReach = 0.20f;
    float pointConeDeg = 12.0f;  // telekinesis: how far off the hand's pointing a thing can be
    float pointRange = 6.0f;
    float pullTime = 0.35f;
    float drinkTime = 0.6f;
    float squeezeOn = 0.7f, squeezeOff = 0.35f;
    float triggerOn = 0.6f, triggerOff = 0.3f;
};

// where a gun's parts are, from its grip (metres, the gun's frame: x right, y up, -z along the barrel); right-handed
struct GunProfile
{
    float foregrip[3];
    float magwell[3];   // or the loading port / breech
    float slide[3];     // what the other hand pulls back (pump: the foregrip)
    float slideTravel;  // how far it goes back
    float port[3];      // where empty cases and live rounds fly out
    bool hasSlide;
    bool tubeFed;       // shells one at a time
    bool pumpIsForegrip;
};
const GunProfile &GetGunProfile(GunType t);
// a part's point in the tracking space, for a gun held in a hand (the left hand mirrors it)
void GunPoint(const Pose &grip, bool leftHand, const float local[3], float out[3]);

struct HandView
{
    int item = -1;       // what the hand holds (-1 nothing)
    ItemKind kind = ItemKind::Gun;
    int data = 0;
    Pose pose;           // where to draw it (the gun: its grip, steadied when two-handed)
    bool twoHanded = false;
    bool pinPulled = false;
    float slideBack = 0.0f; // 0..1, for drawing the slide back
    int hover = -1;      // a thing in the world it points at (highlighted)
};

struct PulledItem
{
    int item;
    ItemKind kind;
    int data;
    Pose pose;
};

struct BodyOutput
{
    std::vector<BodyEvent> events;
    float haptic[2] = {};
    HandView hands[2];
    std::vector<PulledItem> pulling; // things flying to a hand (not in the world's physics meanwhile)
    int gunHandForActive = -1;       // the hand holding the gun the game is using (its model is drawn there)
    bool magIn = true, chambered = true;
    float torsoYaw = 0.0f;
};

class Body
{
public:
    BodyConfig cfg;
    void Update(const BodyInput &in, World &world, BodyOutput &out);
    // a bought perk's soda, floating in front of the player
    void SpawnSoda(const BodyInput &in, World &world, char letter);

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

    // the state, for tests
    struct Item
    {
        ItemKind kind;
        int data;
        int where;   // 0 gone, 1 hand, 2 holster, 3 world, 4 pulled
        int hand;    // 1: which hand; 4: the hand pulling it
        int zone;    // 2: which holster
        bool pinPulled = false;
        // a gun's
        bool magIn = true, chambered = true;
        // a soda's: drunk
        bool empty = false;
        // a pull's flight
        Pose from;
        float t = 0.0f;
    };
    std::vector<Item> items;
    int HeldItem(int hand) const { return m_hand[hand].item; }

private:
    struct HandState
    {
        int item = -1;
        bool squeezing = false, triggering = false, bWas = false;
        int inZone = -1;
        float meleeCooldown = 0.0f;
        int hover = -1;
        // working a part of the gun in the other hand
        int onSlide = -1;     // the gun item
        float slideStart = 0.0f, slideBack = 0.0f;
        bool slideWentBack = false;
        bool onPin = false;
        float pinStart[3] = {};
        float drinkTime = 0.0f;
    };
    HandState m_hand[2];
    float m_torsoYaw = 0.0f;
    bool m_torsoInit = false;
    int m_lastActive = -1;
    int m_lastClip = -1;

    int NewItem(ItemKind kind, int data);
    void Grab(int hand, int item, World &world, BodyOutput &out);
    void Release(int hand, const BodyInput &in, World &world, BodyOutput &out, const float zonePts[][3]);
    void SyncGuns(const BodyInput &in, BodyOutput &out);
    int GunForSlot(int slot) const;
};
} // namespace bo1vr
