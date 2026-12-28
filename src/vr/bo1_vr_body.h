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
    Revolver,   // the cylinder swings out (A / X), a speedloader in, swung shut
    BreakShotgun, // breaks open (A / X), shells into the barrels, snapped shut
    Count
};

// how a gun is reloaded and chambered
enum class ReloadType : uint8_t
{
    Magazine,     // a magazine into the magwell; racked when it ran dry
    MagazineBolt, // and the bolt worked after every shot
    TubePump,     // shells one at a time into the port; the pump worked after every shot
    TubeAuto,     // shells one at a time; it chambers itself
    BreakAction,  // opened, a shell into each barrel, closed
    Revolver,     // the cylinder out, a speedloader, the cylinder in
    SingleRound,  // a round (rocket, bolt, grenade, blade) into the breech after every shot
    Cell,         // a cell / battery into the slot; nothing to rack
    StripperBolt, // a bolt-action fed from the top: the bolt drawn back stays open, a stripper clip (or a round) in,
                  // the bolt pushed home chambers (Kar98k, Type 99); worked after every shot
    EnBloc,       // an en-bloc clip: it pings out with the last round and the bolt stays open; a full clip in from the
                  // top and the bolt closes itself (M1 Garand); no topping off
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
struct BodyInput
{
    Pose head = { { 0, 1.7f, 0 }, { 0, 0, 0, 1 } };
    HandInput hand[2]; // 0 left, 1 right
    float dt = 1.0f / 90.0f;
    // the game's side: its weapons (by slot), the one in use, its rounds
    int weaponCount = 1;
    GunType gunType[3] = { GunType::Pistol, GunType::Pistol, GunType::Pistol };
    float power[3] = { 1.0f, 1.0f, 1.0f }; // each slot's gun's kick against its kind's (the game's own view kick)
    int activeSlot = 0;
    int clipAmmo = 8;
    // each slot's: how it reloads, its rounds (and capacity), and a dual-wield weapon's left gun's rounds
    ReloadType reload[3] = { ReloadType::Magazine, ReloadType::Magazine, ReloadType::Magazine };
    int clip[3] = { 8, 8, 8 };
    int clipSize[3] = { 8, 8, 8 };
    bool dual[3] = { false, false, false };
    int dualClip[3] = { 0, 0, 0 };
    // which weapon each slot is (any id; a slot whose id changes gets a new gun: the old one is gone), and slots
    // with no weapon (one sold or traded away) among the first weaponCount
    int slotId[3] = { 0, 0, 0 };
    bool slotEmpty[3] = { false, false, false };
    int grenades = 2; // the game's frag grenades left (the chest pouch is empty without)
    bool stickGrenade = false; // the lethal is a stick grenade (its cord pulled from the bottom of its handle)
    int tacticals = 0;
    int mines = 0; // the placeable mines carried
    // each slot's gun's parts where its own model has them (its muzzle, its ejection port: the foregrip under the
    // barrel, the cases out of the port), else its kind's (GetGunProfile)
    GunProfile profile[3] = {};
    bool hasProfile[3] = { false, false, false };
    bool autoReload = false; // (Speed Cola in VR: B held reloads the gun in hand, the game's own reload playing)
    bool hasAlt[3] = { false, false, false }; // a slot's weapon has a second mode (A / X switches) // the tactical (monkey bomb ...) left: the left of the chest; no pin, thrown as it is let go
};

enum class ItemKind : uint8_t
{
    Gun,      // data: the weapon slot
    Grenade,
    Magazine,
    Shell,
    Soda,     // data: the perk's letter (bo1_bottom.h); empty once drunk
    Pin,
    Knife,    // the melee weapon (the knife, the Bowie knife, the sickle: the game's), sheathed at the waist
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
    Fire,          // a trigger, with a round chambered (dwLeft: a dual-wield weapon's left gun). The game's weapon in
                   // use fires as usual (+attack); any other gun in a hand fires through the server (bo1_vrfire)
    FireRelease,   // (-attack)
    DryFire,       // the trigger with nothing chambered (a click)
    SelectSlot,    // the game should switch to this slot's weapon (the gun now in the right hand, or the only one held)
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
    Opened,        // a break-action or revolver opened (spent cases out)
    Closed,
    AltMode,       // A / X on a gun with a second mode (an underbarrel launcher or shotgun): switch to it and back
    MinePlaced,    // a mine let go of low down, near the floor: planted there (pos: where)
    Shot,          // a round went off from a gun in a hand (its rounds went down): the kick, the case (slot; dwLeft)
    SlideBack,     // the slide / bolt / handle pulled to its stop (vel[0]: how hard, 0..1)
    HingeStop,     // a break-action's barrels or a revolver's cylinder hit fully open (vel[0]: how hard)
    CasesOut,      // ... and everything in it fell out (the live rounds back to the pouch)
    AutoReload,    // B / Y held with Speed Cola: the gun reloaded by the game's own reload (its animation), the hands following
    GrenadeCook,   // a lethal grenade's lever let go in the hand (A / X, its pin out): its fuse burning (the game's +frag held)
    Count
};

struct BodyEvent
{
    BodyEventType type;
    int hand;
    int slot; // the weapon slot, the item, the zone, or the soda's letter
    float vel[3];
    bool dwLeft;
};

struct BodyConfig
{
    float torsoFollowDeg = 40.0f;
    float zoneRadius = 0.18f;
    float gunWeight = 1.0f; // how much a heavy gun held one-handed lags the wrist's turns (0: none)
    float throwSpeed = 1.2f;
    float meleeSpeed = 2.6f;
    float knifeSpeed = 1.6f; // a slash or stab with the knife in hand: a melee
    float reach = 0.12f;         // a hand this close to a thing grabs it
    float partReach = 0.09f;     // ... to a magwell, a slide, a pin
    float foregripReach = 0.20f;
    float pointConeDeg = 18.0f;  // telekinesis: how far off the hand's pointing a thing can be
    float pointRange = 6.0f;
    float pullTime = 0.35f;
    float drinkTime = 0.6f;
    float squeezeOn = 0.7f, squeezeOff = 0.35f;
    float triggerOn = 0.9f, triggerOff = 0.6f; // (fires at the end of the pull: before it, the trigger only moves)
    // the other hand near a held gun's foregrip eases onto it: from holdReach away (none) to holdSnap (on it); not
    // squeezing it rests there (a soft hold: half steadied), squeezing grips it (a firm hold: steadied)
    float holdReach = 0.16f, holdSnap = 0.05f, holdRate = 9.0f;
    // the kick of a shot, as a share of the gun's own: one-handed, a soft hold, a firm hold
    float recoilFree = 1.0f, recoilSoft = 0.6f, recoilFirm = 0.3f;
};

// a gun's kick: the muzzle's climb (degrees) and how far it comes back (metres); a slide or bolt that cycles itself
struct GunRecoil
{
    float climbDeg, back;
    bool cycles;
};
const GunRecoil &GetGunRecoil(GunType t);

const GunProfile &GetGunProfile(GunType t);
// a slot's gun's: its own model's where measured, else its kind's
const GunProfile &ProfileFor(const BodyInput &in, int slot);
// how far a break-action's barrels / a revolver's cylinder open on their hinge (rad)
float HingeMax(ReloadType rt);
// an empty hand on a part of a gun, turned as a hand takes it (partSide: the part's x in the gun's frame)
void PartGrip(const Pose &gun, bool gunLeft, bool workerLeft, float partSide, const float at[3], Pose &hand,
              bool fromBelow = false);
// where a hand takes a break-action's barrels / a revolver's cylinder at an angle, and the angle a hand there puts them at
void HingeGrabPoint(const Pose &grip, bool leftHand, const GunProfile &gp, ReloadType rt, float angle, float out[3]);
float HingeAngleAt(const Pose &grip, bool leftHand, const GunProfile &gp, ReloadType rt, const float hand[3]);
// the kind of gun a reload type is drawn as, where they differ
bool ReloadUsesShells(ReloadType r);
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
    bool cooking = false; // a grenade: its lever gone, its fuse burning in the hand
    bool dwLeft = false, open = false, chambered = true, magIn = true, slideLocked = false;
    float slideBack = 0.0f; // 0..1, for drawing the slide back (worked by hand)
    float boltLift = 0.0f;  // a bolt-action's handle turned up (0..1)
    float cycle = 0.0f;     // 0..1, the slide / bolt cycling itself as a round goes off
    float hold = 0.0f;      // an empty hand: how far it has eased onto the other hand's gun (0..1); a gun: its support
    bool firmHold = false;  // ... gripped (squeezing), not resting
    bool foreHeld = false;  // a gun held by its forend: pose is its grip (the gun), handPose the hand on the forend
    Pose handPose;
    int hover = -1;      // a thing in the world it points at (highlighted)
    bool onSlide = false; // an empty hand drawn on the other hand's gun's slide or bolt, working it
    float drink = 0.0f; // (a bottle held at the mouth: how long, s)
    bool slidePinch = false; // ... a top slide pinched at its rear (thumb and index), not palmed over the top
    bool casesOut = false; // a gun opened: its cases thrown out this opening
    float hinge = 0.0f;   // a gun: a break-action's barrels / a revolver's cylinder open on the hinge (0 shut .. 1 fully)
    bool onBarrel = false; // an empty hand drawn on the other hand's gun's barrels or cylinder, swinging them
};

struct PulledItem
{
    int item;
    ItemKind kind;
    int data;
    Pose pose;
};

struct HolsterView
{
    int slot;    // the gun's weapon slot
    int zone;    // Body::Zone
    bool dwLeft; // a dual-wield weapon's left gun
};
struct BodyOutput
{
    std::vector<HolsterView> holstered; // the guns in holsters (drawn there)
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
    // a perk's bottle straight into a hand (the one that used the machine; else the other, if empty; else in front)
    void GiveSoda(int hand, const BodyInput &in, World &world, BodyOutput &out, char letter);
    // a hand holds an unopened bottle (any perk's)
    bool HoldingSoda() const;

    enum Zone
    {
        ZoneChest,
        ZoneHipLeft,
        ZoneHipRight,
        ZoneShoulderLeft,
        ZoneShoulderRight,
        ZoneChestLeft, // the tactical (a monkey bomb, a Gersh device, a QED, dolls)
        ZoneBelt,      // the front of the belt: mines (claymores, Bouncing Betties, Spikemores)
        ZoneKnife,     // the right of the waist, forward: the knife's sheath
        ZoneCount
    };
    void ZonePoint(const Pose &head, Zone z, float out[3]) const;
    int FreeGunZone(const BodyInput &in, int slot, int self) const;
    float TorsoYaw() const { return m_torsoYaw; } // (radians: the body's facing, the zones turn with it)

    // the state, for tests
    struct Item
    {
        ItemKind kind;
        int data;
        int where;   // 0 gone, 1 hand, 2 holster, 3 world, 4 pulled
        int hand;    // 1: which hand; 4: the hand pulling it
        int zone;    // 2: which holster
    int home = -1;  // a gun's own holster (where it goes back to)
        bool pinPulled = false;
        bool cooking = false; // (a lethal grenade: its lever let go in the hand, its fuse burning)
        // a gun's
        bool magIn = true, chambered = true;
        bool slideLocked = false; // the slide held back (the last round fired with a magazine in)
        bool dwLeft = false; // a dual-wield weapon's left gun
        // held by its forend in the hand that steadied it (the grip hand let go: working a bolt): where its grip is
        // from that hand (its frame), and its right-handedness kept
        bool foreHeld = false;
        bool foreMirror = false;
        float foreOff[3] = {}, foreRot[4] = { 0, 0, 0, 1 };
        bool open = false;   // a break-action / revolver unlatched (its barrels or cylinder free on the hinge)
        float hinge = 0.0f, hingeVel = 0.0f; // its barrels' / cylinder's angle on the hinge (rad), and speed
        bool casesOut = false; // its spent cases thrown out this opening
        bool closing = false;  // being pushed shut
        float openFor = 0.0f;  // (a break-action: how long it has been open, s)
        int pending = 0;     // rounds loaded the game hasn't counted yet
        // a soda's: drunk
        bool empty = false;
        // a pull's flight
        Pose from;
        float t = 0.0f;
    };
    std::vector<Item> items;
    int HeldItem(int hand) const { return m_hand[hand].item; }

private:
    // the pose a held gun's grip has (its holding hand's grip, or for one held by its forend, where its grip is)
    Pose GunGrip(const BodyInput &in, int item) const;
    void SwingHinge(const BodyInput &in, int h, Item &it, int slot, ReloadType rt, World &world, BodyOutput &out);
    struct HandState
    {
        int item = -1;
        bool squeezing = false, triggering = false, bWas = false, aWas = false, firing = false;
        int inZone = -1;
        float meleeCooldown = 0.0f;
        int hover = -1;
        // working a part of the gun in the other hand
        int onSlide = -1;     // the gun item
        bool slidePinch = false; // (a top slide taken from behind: pinched at its rear)
        float slideStart = 0.0f, slideBack = 0.0f;
        int onBarrel = -1;   // the gun whose barrels / cylinder this hand holds on their hinge
        float bHeld = 0.0f; // (how long B / Y has been held: Speed Cola's reload at 0.4 s)
        bool sodaStuck = false; // (a bottle given to it: kept until squeezed and let go once)
        float stopQuiet = 0.0f; // (a hinge stop just felt: no other for a moment)
        float prevVel[3] = {}, prevRoll = 0.0f; // (the hand's motion last frame: its acceleration, its roll's)
        Pose prevGrip = { { 0, 0, 0 }, { 0, 0, 0, 1 } };
        bool slideStopHit = false;
        // a bolt-action's bolt handle: lifted (turned up) before it slides back (0..1); where the hand took it
        float boltLift = 0.0f, liftUp0 = 0.0f;
        float liftRot0[4] = { 0, 0, 0, 1 };
        float pullBuzz = 0.0f; // (the pull's felt ramp)
        float pinSep0 = 0.0f;  // (a pin taken: how far apart the hands were)
        float lag[4] = { 0, 0, 0, 1 }; // a heavy gun held one-handed: where it's turned, lagging the wrist
        bool lagSet = false;
        float velHist[6][3] = {}; // (the hand's last few frames' speeds: a throw is as fast as the swing was)
        int velAt = 0;
        bool onGun = false;
        float guardAt[3] = {}; // where (the gun's frame) it holds the other hand's long gun along its handguard // on the other hand's gun's foregrip (held there through its swings)
        bool slideWentBack = false;
        bool onPin = false;
        float pinStart[3] = {};
        float drinkTime = 0.0f;
        // on the other hand's gun's foregrip (eased: 0..1), and gripping it
        float hold = 0.0f;
        bool firm = false;
        // the held gun's kick: the muzzle's climb (radians) and how far back (metres), as springs; its slide cycling
        float climb = 0.0f, climbVel = 0.0f, back = 0.0f, backVel = 0.0f, cycleT = 1.0f;
    };
    HandState m_hand[2];
    float m_torsoYaw = 0.0f;
    bool m_torsoInit = false;
    int m_lastActive = -1;
    int m_lastClip = -1;
    int m_lastSlotClip[3] = { -1, -1, -1 }, m_lastDualClip[3] = { -1, -1, -1 };
    int m_lastSlotId[3] = { 0, 0, 0 };
    float m_selectCooldown = 0.0f;
    int m_lastDualDraw = -2; // the slot in use when a dual-wield pair was last brought to the hands
    int m_shotClip[3] = { -1, -1, -1 }, m_shotDual[3] = { -1, -1, -1 }, m_shotSlotId[3] = { 0, 0, 0 };
    void Shots(const BodyInput &in, BodyOutput &out);
    int GunForSlot(int slot, bool dwLeft) const;
    int Clip(const BodyInput &in, const Item &g) const;

    int NewItem(ItemKind kind, int data);
    void Grab(int hand, int item, World &world, BodyOutput &out);
    void Release(int hand, const BodyInput &in, World &world, BodyOutput &out, const float zonePts[][3]);
    void SyncGuns(const BodyInput &in, World &world, BodyOutput &out);
    int GunForSlot(int slot) const;
};
} // namespace bo1vr
