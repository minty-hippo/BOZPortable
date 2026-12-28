// Tests for the VR body / hands / items logic (src/vr/bo1_vr_body.cpp), with scripted head and hand motion and a
// simple world (gravity, a floor at y = 0).
// Build: clang++ -std=c++17 -Isrc tools/vr_body_test.cpp src/vr/bo1_vr_body.cpp src/vr/bo1_vr_math.cpp -o vr_body_test
#include "vr/bo1_vr_body.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

using namespace bo1vr;

static int s_fails;
#define CHECK(c)                                                                                                       \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(c))                                                                                                      \
        {                                                                                                              \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                       \
            ++s_fails;                                                                                                 \
        }                                                                                                              \
    } while (0)

struct SimpleWorld : World
{
    struct Obj
    {
        Pose pose;
        float vel[3];
        ItemKind kind;
    };
    std::map<int, Obj> objs;
    void Spawn(int item, ItemKind kind, int, const Pose &pose, const float vel[3]) override
    {
        Obj o = { pose, { vel[0], vel[1], vel[2] }, kind };
        objs[item] = o;
    }
    bool GetPose(int item, Pose &pose) override
    {
        auto it = objs.find(item);
        if (it == objs.end())
            return false;
        pose = it->second.pose;
        return true;
    }
    void Remove(int item) override { objs.erase(item); }
    void Step(float dt)
    {
        for (auto &kv : objs)
        {
            Obj &o = kv.second;
            o.vel[1] -= 9.8f * dt;
            for (int i = 0; i < 3; ++i)
                o.pose.pos[i] += o.vel[i] * dt;
            if (o.pose.pos[1] < 0.02f)
            {
                o.pose.pos[1] = 0.02f;
                o.vel[0] = o.vel[1] = o.vel[2] = 0.0f;
            }
        }
    }
};

static int Count(const BodyOutput &o, BodyEventType t)
{
    int n = 0;
    for (const auto &e : o.events)
        n += e.type == t;
    return n;
}

static const BodyEvent *Find(const BodyOutput &o, BodyEventType t)
{
    for (const auto &e : o.events)
        if (e.type == t)
            return &e;
    return nullptr;
}

struct Rig
{
    Body body;
    BodyInput in;
    BodyOutput out;
    SimpleWorld world;
    int counts[32] = {}; // events over every step since Clear
    Rig()
    {
        for (int h = 0; h < 2; ++h)
        {
            in.hand[h].tracked = true;
            Rest(h);
        }
        Step();
    }
    void Rest(int h)
    {
        in.hand[h].grip.pos[0] = h ? 0.2f : -0.2f;
        in.hand[h].grip.pos[1] = 1.3f;
        in.hand[h].grip.pos[2] = -0.35f;
        memset(in.hand[h].vel, 0, sizeof(in.hand[h].vel));
    }
    void Step(int frames = 1)
    {
        for (int i = 0; i < frames; ++i)
        {
            body.Update(in, world, out);
            for (const auto &e : out.events)
                ++counts[(int)e.type];
            world.Step(in.dt);
        }
    }
    void Clear() { memset(counts, 0, sizeof(counts)); }
    int N(BodyEventType t) const { return counts[(int)t]; }
    void HandTo(int h, Body::Zone z)
    {
        body.ZonePoint(in.head, z, in.hand[h].grip.pos);
        memset(in.hand[h].vel, 0, sizeof(in.hand[h].vel));
        Step();
    }
    void HandAt(int h, const float p[3])
    {
        memcpy(in.hand[h].grip.pos, p, sizeof(float) * 3);
        Step();
    }
    void Squeeze(int h, bool on)
    {
        in.hand[h].squeeze = on ? 1.0f : 0.0f;
        Step();
    }
    void Trigger(int h, bool on)
    {
        in.hand[h].trigger = on ? 1.0f : 0.0f;
        Step();
    }
    // a point on the gun held by a hand
    void GunPart(int gunHand, const float local[3], float out3[3])
    {
        GunPoint(in.hand[gunHand].grip, gunHand == 0, local, out3);
    }
};

int main()
{
    {
        // a rifle held two-handed, the left gripping its forend: the right hand lets go (to work its bolt) and the rifle
        // stays, held by its forend in the left; the right takes its grip back
        Rig r;
        r.in.gunType[0] = GunType::Rifle;
        r.in.reload[0] = ReloadType::StripperBolt;
        r.Step(5);
        r.in.hand[1].squeeze = 1.0f;
        r.Step(5);
        float fg[3];
        r.GunPart(1, GetGunProfile(GunType::Rifle).foregrip, fg);
        r.HandAt(0, fg);
        r.Squeeze(0, true);
        r.Step(60);
        printf("forend: right holds %d, left holds %d, hold %.2f firm %d\n", r.body.HeldItem(1), r.body.HeldItem(0),
               r.out.hands[0].hold, (int)r.out.hands[0].firmHold);
        const int gun = r.body.HeldItem(1);
        r.Squeeze(1, false);
        r.Step(5);
        printf("forend: after the grip let go: left holds %d (the gun %d), foreHeld %d\n", r.body.HeldItem(0), gun,
               (int)r.out.hands[0].foreHeld);
        CHECK(gun >= 0 && r.body.HeldItem(0) == gun && r.out.hands[0].foreHeld);
        // its grip where it was: taken back by the right hand
        memcpy(r.in.hand[1].grip.pos, r.out.hands[0].pose.pos, sizeof(float) * 3);
        r.Step();
        r.Squeeze(1, true);
        r.Step(3);
        CHECK(r.body.HeldItem(1) == gun && r.body.HeldItem(0) < 0);
    }
    {
        // the gun starts in the right hand, fires with a round chambered, clicks when empty
        Rig r;
        CHECK(r.body.HeldItem(1) >= 0 && r.body.items[r.body.HeldItem(1)].kind == ItemKind::Gun);
        CHECK(r.out.gunHandForActive == 1);
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1);
        r.Trigger(1, false);
        CHECK(Count(r.out, BodyEventType::FireRelease) == 1);
        r.in.clipAmmo = 0; // the game's magazine ran dry: the slide locks back
        r.Step();
        CHECK(!r.out.chambered);
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::DryFire) == 1);
        r.Trigger(1, false);
    }
    {
        // reload: drop the magazine (it falls to the floor), a new one from the left hip into the magwell, rack the slide
        Rig r;
        r.in.clipAmmo = 0;
        r.Step();
        r.in.hand[1].buttonB = true;
        r.Step();
        CHECK(Count(r.out, BodyEventType::MagEject) == 1);
        r.in.hand[1].buttonB = false;
        r.Step(60);
        CHECK(r.world.objs.size() == 1 && r.world.objs.begin()->second.pose.pos[1] < 0.05f);
        r.HandTo(0, Body::ZoneHipLeft);
        r.Squeeze(0, true);
        CHECK(r.body.HeldItem(0) >= 0 && r.body.items[r.body.HeldItem(0)].kind == ItemKind::Magazine);
        float p[3];
        r.GunPart(1, GetGunProfile(GunType::Pistol).magwell, p);
        // held sideways (turned 90 degrees about the barrel): it won't go in
        const float qs = sqrtf(0.5f);
        const float side[4] = { 0.0f, 0.0f, qs, qs }, level[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        memcpy(r.in.hand[0].grip.rot, side, sizeof(side));
        r.Clear();
        r.HandAt(0, p);
        CHECK(r.N(BodyEventType::MagInsert) == 0);
        CHECK(r.body.HeldItem(0) >= 0);
        // lined up with the well: it seats
        memcpy(r.in.hand[0].grip.rot, level, sizeof(level));
        r.Clear();
        r.HandAt(0, p);
        CHECK(r.N(BodyEventType::MagInsert) == 1);
        CHECK(r.body.HeldItem(0) < 0);
        r.Squeeze(0, false);
        r.in.clipAmmo = 8; // the game reloaded
        // still nothing chambered: the slide, pulled back and let go
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::DryFire) == 1);
        r.Trigger(1, false);
        r.GunPart(1, GetGunProfile(GunType::Pistol).slide, p);
        r.HandAt(0, p);
        r.Squeeze(0, true);
        float back[3];
        const float kBack[3] = { 0.0f, 0.0f, 0.06f };
        RotateByQuat(r.in.hand[1].grip.rot, kBack, back);
        for (int i = 0; i < 3; ++i)
            p[i] += back[i];
        r.Clear();
        r.HandAt(0, p);
        CHECK(r.out.hands[1].slideBack > 0.85f);
        r.Squeeze(0, false);
        CHECK(r.N(BodyEventType::Rack) == 1);
        CHECK(r.N(BodyEventType::RoundEjected) == 0); // it was empty
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1);
    }
    {
        // a grenade: pin pulled by the other hand (which then holds the pin), thrown with the hand's velocity
        Rig r;
        // the right hand puts its gun (a pistol) in its holster at the right hip first
        r.HandTo(1, Body::ZoneHipRight);
        r.Squeeze(1, true);
        r.Clear();
        r.Squeeze(1, false);
        CHECK(r.N(BodyEventType::Holstered) == 1);
        r.Rest(1);
        r.Step();
        r.HandTo(0, Body::ZoneChest);
        r.Squeeze(0, true);
        CHECK(Count(r.out, BodyEventType::GrenadeTaken) == 1);
        float pin[3];
        const float kPin[3] = { 0.0f, 0.07f, 0.0f };
        RotateByQuat(r.in.hand[0].grip.rot, kPin, pin);
        for (int i = 0; i < 3; ++i)
            pin[i] += r.in.hand[0].grip.pos[i];
        r.HandAt(1, pin);
        r.Squeeze(1, true);
        pin[0] += 0.1f;
        r.Clear();
        r.HandAt(1, pin);
        CHECK(r.N(BodyEventType::PinPulled) == 1);
        CHECK(r.body.HeldItem(1) >= 0 && r.body.items[r.body.HeldItem(1)].kind == ItemKind::Pin);
        // swung at 6 m/s, let go as the hand slows (2 m/s): thrown at about the swing's speed
        r.in.hand[0].vel[2] = -6.0f;
        r.Step(3);
        r.in.hand[0].vel[2] = -2.0f;
        r.Clear();
        r.Squeeze(0, false);
        CHECK(r.N(BodyEventType::GrenadeThrow) == 1);
        {
            const BodyEvent *t = nullptr;
            for (const auto &e : r.out.events)
                if (e.type == BodyEventType::GrenadeThrow)
                    t = &e;
            CHECK(t && t->vel[2] < -4.5f);
        }
        r.in.hand[0].vel[2] = 0.0f;
        // the pin let go of falls to the floor
        r.Squeeze(1, false);
        r.Step(60);
        CHECK(r.world.objs.size() == 1 && r.world.objs.begin()->second.kind == ItemKind::Pin);
    }
    {
        // one-handed: the holding hand's trigger pulls the pin; with the pin in, a grenade let go just falls (and can be
        // picked up again)
        Rig r;
        r.HandTo(0, Body::ZoneChest);
        r.Squeeze(0, true);
        r.Rest(0);
        r.Step();
        r.Clear();
        r.Squeeze(0, false);
        CHECK(r.N(BodyEventType::ItemDropped) == 1 && r.N(BodyEventType::GrenadeThrow) == 0);
        r.Step(60);
        // picked up from the floor
        float floorPos[3];
        Pose gp;
        const int g = (int)r.body.items.size() - 1;
        CHECK(r.world.GetPose(g, gp));
        memcpy(floorPos, gp.pos, sizeof(floorPos));
        floorPos[1] += 0.05f;
        r.HandAt(0, floorPos);
        r.Squeeze(0, true);
        CHECK(r.body.HeldItem(0) == g);
        r.Trigger(0, true);
        CHECK(Count(r.out, BodyEventType::PinPulled) == 1);
        CHECK(r.world.objs.size() == 1); // the pin
        r.in.hand[0].vel[1] = 3.0f;
        r.Squeeze(0, false);
        CHECK(Count(r.out, BodyEventType::GrenadeThrow) == 1);
    }
    {
        // a gun let go of near a holster (not quite in it), or slowly against the chest, is holstered, not dropped
        for (int where = 0; where < 2; ++where)
        {
            Rig r;
            r.Squeeze(1, true);
            float p[3];
            if (where == 0)
            {
                r.body.ZonePoint(r.in.head, Body::ZoneHipRight, p);
                p[0] += 0.12f;
                p[1] += 0.12f;
            }
            else
            {
                p[0] = 0.05f;
                p[1] = r.in.head.pos[1] - 0.45f;
                p[2] = r.in.head.pos[2] - 0.12f;
            }
            r.HandAt(1, p);
            r.Clear();
            r.Squeeze(1, false);
            CHECK(r.N(BodyEventType::Holstered) == 1);
            CHECK(r.N(BodyEventType::ItemDropped) == 0);
        }
    }
    {
        // a gun dropped, then pulled back by pointing the other hand at it (telekinesis), and fired left-handed
        Rig r;
        r.in.hand[1].vel[0] = 0.5f;
        r.Squeeze(1, true);
        r.Clear();
        r.Squeeze(1, false); // not at a holster: it falls
        CHECK(r.N(BodyEventType::ItemDropped) == 1);
        r.in.hand[1].vel[0] = 0.0f;
        r.Step(90);
        Pose gp;
        int gun = -1;
        for (int i = 0; i < (int)r.body.items.size() && gun < 0; ++i)
            if (r.body.items[i].kind == ItemKind::Gun)
                gun = i;
        CHECK(r.world.GetPose(gun, gp));
        // the left hand, 1.5 m away, pointing at it
        float hand[3] = { gp.pos[0] - 1.0f, gp.pos[1] + 1.0f, gp.pos[2] + 0.5f };
        float d[3] = { gp.pos[0] - hand[0], gp.pos[1] - hand[1], gp.pos[2] - hand[2] };
        const float l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        for (float &v : d)
            v /= l;
        // a rotation taking the left palm (+x) to d
        const float f[3] = { 1.0f, 0.0f, 0.0f };
        float ax[3] = { f[1] * d[2] - f[2] * d[1], f[2] * d[0] - f[0] * d[2], f[0] * d[1] - f[1] * d[0] };
        const float c = f[0] * d[0] + f[1] * d[1] + f[2] * d[2];
        float q[4] = { ax[0], ax[1], ax[2], 1.0f + c };
        const float ql = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        for (float &v : q)
            v /= ql;
        memcpy(r.in.hand[0].grip.rot, q, sizeof(q));
        r.HandAt(0, hand);
        CHECK(r.out.hands[0].hover == gun);
        r.Clear();
        r.Squeeze(0, true);
        CHECK(r.N(BodyEventType::PullStart) == 1);
        CHECK(r.out.pulling.size() == 1);
        r.Step(40); // the pull takes 0.35 s
        CHECK(r.N(BodyEventType::ItemGrabbed) == 1);
        CHECK(r.body.HeldItem(0) == gun);
        CHECK(r.out.gunHandForActive == 0);
        r.Trigger(0, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1);
    }
    {
        // a second weapon: in the hand that held the first (which goes over its shoulder); the first, taken back from
        // there into the other hand, fires too (any two guns at once), through the server
        Rig r;
        r.in.weaponCount = 2;
        r.in.activeSlot = 1;
        r.Step();
        CHECK(r.body.HeldItem(1) >= 0 && r.body.items[r.body.HeldItem(1)].data == 1);
        r.HandTo(0, Body::ZoneHipRight);
        r.Squeeze(0, true);
        CHECK(r.body.HeldItem(0) >= 0 && r.body.items[r.body.HeldItem(0)].data == 0);
        CHECK(Count(r.out, BodyEventType::SelectSlot) == 0); // the right hand's gun stays the game's
        r.Rest(0);
        r.Step();
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1 && Find(r.out, BodyEventType::Fire)->slot == 1);
        r.Trigger(0, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1 && Find(r.out, BodyEventType::Fire)->slot == 0);
        // the right hand lets its gun fall: the left hand's becomes the game's
        r.Trigger(1, false);
        r.Trigger(0, false);
        r.Squeeze(1, true);
        r.Clear();
        r.Squeeze(1, false);
        CHECK(r.N(BodyEventType::SelectSlot) == 1);
    }
    {
        // a dual-wield weapon: a gun for each hand, each firing on its own
        Rig r;
        r.in.dual[0] = true;
        r.in.dualClip[0] = 12;
        r.Step();
        CHECK(r.body.HeldItem(0) >= 0 && r.body.items[r.body.HeldItem(0)].dwLeft);
        r.Trigger(0, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1 && Find(r.out, BodyEventType::Fire)->dwLeft);
        r.in.dualClip[0] = 0; // the left gun ran dry
        r.Step();
        r.Trigger(0, false);
        r.Trigger(0, true);
        CHECK(Count(r.out, BodyEventType::DryFire) == 1);
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1 && !Find(r.out, BodyEventType::Fire)->dwLeft);
    }
    {
        // a weapon traded for another in the same slot: the old gun is gone from the hand, the new one in its place;
        // a weapon sold (an empty slot): its gun gone
        Rig r;
        r.in.weaponCount = 2;
        r.in.slotId[0] = 11;
        r.in.slotId[1] = 22;
        r.Step();
        const int old = r.body.HeldItem(1);
        CHECK(old >= 0 && r.body.items[old].data == 0);
        r.in.slotId[0] = 33; // the gun in use replaced (a wall buy, the box)
        r.Step();
        CHECK(r.body.items[old].where == 0);
        CHECK(r.body.HeldItem(1) >= 0 && r.body.HeldItem(1) != old && r.body.items[r.body.HeldItem(1)].data == 0);
        auto gunFor = [&](int slot) {
            for (int i = 0; i < (int)r.body.items.size(); ++i)
                if (r.body.items[i].kind == ItemKind::Gun && r.body.items[i].data == slot && r.body.items[i].where != 0)
                    return i;
            return -1;
        };
        const int other = gunFor(1);
        CHECK(other >= 0 && r.body.items[other].where == 2);
        r.in.slotEmpty[1] = true;
        r.Step();
        CHECK(gunFor(1) < 0);
    }
    {
        // a tactical (a monkey bomb): from the left of the chest, no pin, thrown as it is let go; put back, it stays
        Rig r;
        r.in.tacticals = 1;
        r.HandTo(0, Body::ZoneChestLeft);
        r.Squeeze(0, true);
        CHECK(r.body.HeldItem(0) >= 0 && r.body.items[r.body.HeldItem(0)].kind == ItemKind::Grenade &&
              r.body.items[r.body.HeldItem(0)].data == 1);
        r.Clear();
        r.Squeeze(0, false);
        CHECK(r.N(BodyEventType::GrenadeThrow) == 0); // back in its pouch
        r.HandTo(0, Body::ZoneChestLeft);
        r.Squeeze(0, true);
        r.Rest(0);
        r.Step();
        r.in.hand[0].vel[2] = -5.0f;
        r.Clear();
        r.Squeeze(0, false);
        CHECK(r.N(BodyEventType::GrenadeThrow) == 1);
        // none left: the pouch is empty
        Rig e;
        e.HandTo(0, Body::ZoneChestLeft);
        e.Squeeze(0, true);
        CHECK(e.body.HeldItem(0) < 0);
    }
    {
        // a bolt action: the bolt worked after every shot
        Rig r;
        r.in.gunType[0] = GunType::BoltSniper;
        r.in.reload[0] = ReloadType::MagazineBolt;
        r.Step();
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1);
        r.Trigger(1, false);
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::DryFire) == 1);
        r.Trigger(1, false);
        float p[3];
        r.GunPart(1, GetGunProfile(GunType::BoltSniper).slide, p);
        r.HandAt(0, p);
        r.Squeeze(0, true);
        float back[3];
        const float kBack[3] = { 0.0f, 0.0f, 0.10f };
        RotateByQuat(r.in.hand[1].grip.rot, kBack, back);
        for (int i = 0; i < 3; ++i)
            p[i] += back[i];
        r.HandAt(0, p);
        r.Clear();
        r.Squeeze(0, false);
        CHECK(r.N(BodyEventType::Rack) == 1 && r.N(BodyEventType::RoundEjected) == 0);
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1);
    }
    {
        // the knife from the waist: a quick slash is a melee; let go, it's back in its sheath
        Rig r;
        r.HandTo(0, Body::ZoneKnife);
        r.Squeeze(0, true);
        const int k = r.body.HeldItem(0);
        CHECK(k >= 0 && r.body.items[k].kind == ItemKind::Knife);
        r.Rest(0);
        r.Step(30);
        r.Clear();
        r.in.hand[0].vel[2] = -2.0f; // a stab: slower than a punch has to be
        r.Step();
        CHECK(r.N(BodyEventType::Melee) == 1);
        r.in.hand[0].vel[2] = 0.0f;
        r.Step(5);
        r.Squeeze(0, false);
        CHECK(r.body.HeldItem(0) < 0 && r.body.items[k].where == 2);
        r.HandTo(0, Body::ZoneKnife);
        r.Squeeze(0, true);
        CHECK(r.body.HeldItem(0) == k);
    }
    {
        // a mine from the belt: let go of up high it goes back; low down, planted
        Rig r;
        r.in.mines = 2;
        r.Step();
        r.HandTo(0, Body::ZoneBelt);
        r.Squeeze(0, true);
        CHECK(r.body.HeldItem(0) >= 0);
        r.Rest(0);
        r.Step();
        r.Clear();
        r.Squeeze(0, false);
        CHECK(r.N(BodyEventType::MinePlaced) == 0 && r.N(BodyEventType::ItemDropped) == 0);
        r.HandTo(0, Body::ZoneBelt);
        r.Squeeze(0, true);
        r.Trigger(0, true); // no pin
        r.Trigger(0, false);
        const float low[3] = { -0.1f, 0.3f, -0.4f };
        r.HandAt(0, low);
        r.Clear();
        r.Squeeze(0, false);
        CHECK(r.N(BodyEventType::MinePlaced) == 1 && r.N(BodyEventType::PinPulled) == 0);
    }
    {
        // a stripper-clip bolt action (Kar98k): fired, the bolt back stays open, a clip in at the top, pushed home
        Rig r;
        r.in.gunType[0] = GunType::BoltSniper;
        r.in.reload[0] = ReloadType::StripperBolt;
        r.in.clipSize[0] = 5;
        r.in.clipAmmo = 1;
        r.Step();
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1);
        r.Trigger(1, false);
        r.in.clipAmmo = 0;
        const GunProfile &gp = GetGunProfile(GunType::BoltSniper);
        float p[3], back[3];
        r.GunPart(1, gp.slide, p);
        r.HandAt(0, p);
        r.Squeeze(0, true);
        const float kBack[3] = { 0.0f, 0.0f, gp.slideTravel };
        RotateByQuat(r.in.hand[1].grip.rot, kBack, back);
        for (int i = 0; i < 3; ++i)
            p[i] += back[i];
        r.Clear();
        r.HandAt(0, p);
        CHECK(r.N(BodyEventType::Opened) == 1);
        r.Squeeze(0, false); // let go back there: it stays open
        CHECK(r.N(BodyEventType::Rack) == 0);
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::DryFire) == 1);
        r.Trigger(1, false);
        // a stripper clip from the hip, in through the top
        r.HandTo(0, Body::ZoneHipLeft);
        r.Squeeze(0, true);
        CHECK(r.body.HeldItem(0) >= 0);
        r.GunPart(1, gp.slide, p);
        r.Clear();
        r.HandAt(0, p);
        r.Squeeze(0, false);
        CHECK(r.N(BodyEventType::MagInsert) == 1);
        r.in.clipAmmo = 5; // the game counted them
        // the bolt grabbed open and pushed home
        r.GunPart(1, gp.slide, p);
        for (int i = 0; i < 3; ++i)
            p[i] += back[i];
        r.HandAt(0, p);
        r.Squeeze(0, true);
        r.GunPart(1, gp.slide, p);
        r.Clear();
        r.HandAt(0, p);
        CHECK(r.N(BodyEventType::Closed) == 1 && r.N(BodyEventType::Rack) == 1);
        r.Squeeze(0, false);
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1);
    }
    {
        // the other hand on the foregrip stays on as the two hands drift apart a little (the gun swinging), and lets
        // go once well away
        Rig r;
        r.in.gunType[0] = GunType::Rifle;
        r.Step();
        float fg[3];
        r.GunPart(1, GetGunProfile(GunType::Rifle).foregrip, fg);
        r.HandAt(0, fg);
        r.Step(30);
        CHECK(r.out.hands[0].hold > 0.95f);
        // drifted 10 cm (past where it would ease on from)
        fg[1] -= 0.10f;
        r.HandAt(0, fg);
        r.Step(30);
        CHECK(r.out.hands[0].hold > 0.95f);
        // (the hand drawn on the foregrip where the gun is drawn, a few cm from the controller)
        {
            float drawn[3];
            GunPoint(r.out.hands[1].pose, false, GetGunProfile(GunType::Rifle).foregrip, drawn);
            const float d[3] = { r.out.hands[0].pose.pos[0] - drawn[0], r.out.hands[0].pose.pos[1] - drawn[1],
                                 r.out.hands[0].pose.pos[2] - drawn[2] };
            CHECK(sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) < 0.05f);
        }
        // well away: off
        fg[1] -= 0.25f;
        r.HandAt(0, fg);
        r.Step(30);
        CHECK(r.out.hands[0].hold < 0.05f);
        // back to 14 cm off it (where it stayed on before): not taken again from there, only from closer
        fg[1] += 0.21f;
        r.HandAt(0, fg);
        r.Step(30);
        CHECK(r.out.hands[0].hold < 0.2f);
    }
    {
        // a long gun held anywhere along its handguard: taken further out than the foregrip, the hand holds it there
        Rig r;
        r.in.gunType[0] = GunType::Rifle;
        r.Step();
        const GunProfile &gp = GetGunProfile(GunType::Rifle);
        const float out[3] = { gp.foregrip[0], gp.foregrip[1], gp.foregrip[2] * 1.25f };
        float p[3];
        r.GunPart(1, out, p);
        r.HandAt(0, p);
        r.Step(30);
        CHECK(r.out.hands[1].hold > 0.95f);
        float fixedFg[3];
        r.GunPart(1, gp.foregrip, fixedFg);
        auto dist = [](const float *a, const float *b) {
            return sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
        };
        const float dHere = dist(r.out.hands[0].pose.pos, p), dFixed = dist(r.out.hands[0].pose.pos, fixedFg);
        CHECK(dHere < 0.05f && dFixed > dHere);
    }
    {
        // the vest's pouches don't take a reach meant for the gun: the free hand at the chest's grenade while also at
        // the rifle's magazine well takes no grenade; the gun moved away, the same reach does
        Rig r;
        r.in.gunType[0] = GunType::Rifle;
        r.in.grenades = 2;
        r.Step();
        float chest[3];
        r.body.ZonePoint(r.in.head, Body::ZoneChest, chest);
        const GunProfile &gp = GetGunProfile(GunType::Rifle);
        for (int k = 0; k < 3; ++k)
            r.in.hand[1].grip.pos[k] = chest[k] - gp.magwell[k];
        r.Step();
        r.HandAt(0, chest);
        r.Clear();
        r.Squeeze(0, true);
        CHECK(r.N(BodyEventType::GrenadeTaken) == 0);
        r.Squeeze(0, false);
        r.Rest(1);
        r.Rest(0);
        r.Step(5);
        r.HandAt(0, chest);
        r.Clear();
        r.Squeeze(0, true);
        CHECK(r.N(BodyEventType::GrenadeTaken) == 1);
    }
    {
        // a heavy gun held in one hand lags the wrist's sudden turn, then catches up; a pistol doesn't lag
        for (int heavy = 0; heavy < 2; ++heavy)
        {
            Rig r;
            r.in.gunType[0] = heavy ? GunType::Mg : GunType::Pistol;
            r.Step();
            const float a = 30.0f * 3.14159265f / 180.0f * 0.5f;
            const float q[4] = { 0.0f, sinf(a), 0.0f, cosf(a) };
            memcpy(r.in.hand[1].grip.rot, q, sizeof(q));
            r.Step();
            const float d0 = fabsf(r.out.hands[1].pose.rot[1] - q[1]);
            CHECK(heavy ? d0 > 0.05f : d0 < 1e-4f);
            r.Step(120);
            CHECK(fabsf(r.out.hands[1].pose.rot[1] - q[1]) < 1e-3f);
        }
    }
    {
        // an en-bloc rifle (M1 Garand): the last round pings the clip out, a full one in closes the bolt
        Rig r;
        r.in.gunType[0] = GunType::Rifle;
        r.in.reload[0] = ReloadType::EnBloc;
        r.in.clipSize[0] = 8;
        r.in.clipAmmo = 1;
        r.Step();
        r.Clear();
        r.Trigger(1, true);
        CHECK(r.N(BodyEventType::Fire) == 1 && r.N(BodyEventType::MagEject) == 1);
        r.Trigger(1, false);
        r.in.clipAmmo = 0;
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::DryFire) == 1);
        r.Trigger(1, false);
        const GunProfile &gp = GetGunProfile(GunType::Rifle);
        r.HandTo(0, Body::ZoneHipLeft);
        r.Squeeze(0, true);
        float p[3];
        r.GunPart(1, gp.slide, p);
        r.Clear();
        r.HandAt(0, p);
        r.Squeeze(0, false);
        CHECK(r.N(BodyEventType::MagInsert) == 1);
        r.in.clipAmmo = 8;
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1); // no rack: the bolt closed on the clip
        r.Trigger(1, false);
        // no topping off: a second clip doesn't go in
        r.HandTo(0, Body::ZoneHipLeft);
        r.Squeeze(0, true);
        r.GunPart(1, gp.slide, p);
        r.Clear();
        r.HandAt(0, p);
        r.Squeeze(0, false);
        CHECK(r.N(BodyEventType::MagInsert) == 0);
    }
    {
        // a break-action: opened, a shell into each barrel (no third), closed
        Rig r;
        r.in.gunType[0] = GunType::BreakShotgun;
        r.in.reload[0] = ReloadType::BreakAction;
        r.in.clipSize[0] = 2;
        r.in.clipAmmo = 0;
        r.Step();
        r.in.hand[1].buttonA = true;
        r.Step();
        CHECK(Count(r.out, BodyEventType::Opened) == 1);
        r.in.hand[1].buttonA = false;
        r.Step(60); // (the barrels drop open on the hinge)
        CHECK(r.body.items[r.body.HeldItem(1)].hinge > 0.5f);
        r.Clear();
        for (int n = 0; n < 3; ++n)
        {
            r.HandTo(0, Body::ZoneHipLeft);
            r.Squeeze(0, true);
            float p[3];
            r.GunPart(1, GetGunProfile(GunType::BreakShotgun).magwell, p);
            r.HandAt(0, p);
            r.Squeeze(0, false);
        }
        CHECK(r.N(BodyEventType::ShellInsert) == 2);
        r.in.clipAmmo = 2; // the game counted them
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::DryFire) == 1); // still open
        r.Trigger(1, false);
        r.Clear();
        r.in.hand[1].buttonA = true;
        r.Step();
        r.in.hand[1].buttonA = false;
        r.Step(20); // (pushed shut: they swing up and latch)
        CHECK(r.N(BodyEventType::Closed) == 1);
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1);
        r.Trigger(1, false);
        // opened again and flicked shut: the gun hand jerked up and stopped
        r.in.hand[1].buttonA = true;
        r.Step();
        r.in.hand[1].buttonA = false;
        r.Step(60);
        r.Clear();
        r.in.hand[1].vel[1] = 3.0f;
        r.Step(4);
        r.in.hand[1].vel[1] = 0.0f;
        r.Step(30);
        CHECK(r.N(BodyEventType::Closed) == 1);
    }
    {
        // a perk's bottle given to the empty hand (no squeeze: bought with the stick's click) stays, is drunk at the mouth
        Rig r;
        r.Step();
        BodyOutput o;
        r.body.GiveSoda(0, r.in, r.world, o, 'J');
        r.Step(20);
        CHECK(r.body.HoldingSoda());
        // (the rig's head is unturned: the mouth just below and ahead of it)
        const float mouth[3] = { r.in.head.pos[0], r.in.head.pos[1] - 0.09f, r.in.head.pos[2] - 0.07f };
        // (the bottle's top at the mouth, tipped: the hand under it, its top pointing back toward the face)
        r.in.hand[0].grip.pos[0] = mouth[0];
        r.in.hand[0].grip.pos[1] = mouth[1] - 0.02f;
        r.in.hand[0].grip.pos[2] = mouth[2] - 0.08f;
        const float tip[4] = { 0.7071f, 0.0f, 0.0f, 0.7071f }; // (its top turned toward the face: up to +z)
        memcpy(r.in.hand[0].grip.rot, tip, sizeof(tip));
        r.Clear();
        r.Step(200);
        CHECK(r.N(BodyEventType::SodaDrunk) == 1);
    }
    {
        // as bought in the game: given to the gun hand (redirected to the empty one), squeezed throughout, drunk
        Rig r;
        r.Squeeze(1, true);
        r.Step();
        BodyOutput o;
        r.body.GiveSoda(1, r.in, r.world, o, 'Q');
        r.in.hand[0].squeeze = 1.0f;
        r.Step(20);
        CHECK(r.body.HoldingSoda());
        const float mouth[3] = { r.in.head.pos[0], r.in.head.pos[1] - 0.09f, r.in.head.pos[2] - 0.07f };
        r.in.hand[0].grip.pos[0] = mouth[0];
        r.in.hand[0].grip.pos[1] = mouth[1] - 0.02f;
        r.in.hand[0].grip.pos[2] = mouth[2] - 0.08f;
        const float tip[4] = { 0.7071f, 0.0f, 0.0f, 0.7071f };
        memcpy(r.in.hand[0].grip.rot, tip, sizeof(tip));
        r.Clear();
        r.Step(200);
        CHECK(r.N(BodyEventType::SodaDrunk) == 1);
    }
    {
        // Speed Cola: B tapped only lets the magazine go; B held reloads (once)
        Rig r;
        r.in.autoReload = true;
        r.in.clipAmmo = 3;
        r.Step();
        r.Clear();
        r.in.hand[1].buttonB = true;
        r.Step(10);
        r.in.hand[1].buttonB = false;
        r.Step(5);
        CHECK(r.N(BodyEventType::AutoReload) == 0);
        r.in.hand[1].buttonB = true;
        r.Step(80);
        r.in.hand[1].buttonB = false;
        r.Step();
        CHECK(r.N(BodyEventType::AutoReload) == 1);
    }
    {
        // a break-action held open with the hand's tracking jittering: the barrels rest against their stop (no
        // rattle of thunks), and a shell goes in with its tip (not the hand) at the breech
        Rig r;
        r.in.gunType[0] = GunType::BreakShotgun;
        r.in.reload[0] = ReloadType::BreakAction;
        r.in.clipSize[0] = 2;
        r.in.clipAmmo = 0;
        r.Step();
        r.in.hand[1].buttonA = true;
        r.Step();
        r.in.hand[1].buttonA = false;
        r.Step(60);
        r.Clear();
        unsigned seed = 1;
        for (int i = 0; i < 180; ++i)
        {
            for (int k = 0; k < 3; ++k)
            {
                seed = seed * 1103515245u + 12345u;
                r.in.hand[1].vel[k] = ((seed >> 16) % 1000 / 1000.0f - 0.5f) * 0.12f; // (+-6 cm/s)
            }
            r.Step();
        }
        memset(r.in.hand[1].vel, 0, sizeof(r.in.hand[1].vel));
        CHECK(r.N(BodyEventType::HingeStop) == 0);
        CHECK(r.body.items[r.body.HeldItem(1)].open);
        r.HandTo(0, Body::ZoneHipLeft);
        r.Squeeze(0, true);
        float p[3];
        r.GunPart(1, GetGunProfile(GunType::BreakShotgun).magwell, p);
        p[2] += 0.075f; // (the hand back, the shell's tip at the breech)
        p[1] -= 0.03f;
        r.Clear();
        r.HandAt(0, p);
        r.Squeeze(0, false);
        CHECK(r.N(BodyEventType::ShellInsert) == 1);
    }
    {
        // a revolver: the cylinder out, a speedloader in, the cylinder shut
        Rig r;
        r.in.gunType[0] = GunType::Revolver;
        r.in.reload[0] = ReloadType::Revolver;
        r.in.clipSize[0] = 6;
        r.in.clipAmmo = 0;
        r.Step();
        r.in.hand[1].buttonA = true;
        r.Step();
        r.in.hand[1].buttonA = false;
        r.in.hand[1].vel[1] = -2.0f; // (a flick down, then still: the cylinder thrown out)
        r.Step(3);
        r.in.hand[1].vel[1] = 0.0f;
        r.Step(60);
        CHECK(r.body.items[r.body.HeldItem(1)].hinge > 1.0f);
        CHECK(r.N(BodyEventType::CasesOut) == 0); // (held level: the cases stay in)
        // tipped muzzle up: the ejector dumps the cases
        const float qu = sqrtf(0.5f);
        const float up[4] = { qu, 0.0f, 0.0f, qu }, level[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        memcpy(r.in.hand[1].grip.rot, up, sizeof(up));
        r.Step();
        CHECK(r.N(BodyEventType::CasesOut) == 1);
        memcpy(r.in.hand[1].grip.rot, level, sizeof(level));
        r.Step(10);
        r.HandTo(0, Body::ZoneHipLeft);
        r.Squeeze(0, true);
        CHECK(r.body.HeldItem(0) >= 0 && r.body.items[r.body.HeldItem(0)].kind == ItemKind::Magazine);
        float p[3];
        r.GunPart(1, GetGunProfile(GunType::Revolver).magwell, p);
        r.Clear();
        r.HandAt(0, p);
        CHECK(r.N(BodyEventType::MagInsert) == 1);
        r.in.clipAmmo = 6;
        r.in.hand[1].buttonA = true;
        r.Step();
        r.in.hand[1].buttonA = false;
        r.Step(20);
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1);
    }
    {
        // a single-shot launcher: a round into the breech after every shot
        Rig r;
        r.in.gunType[0] = GunType::Launcher;
        r.in.reload[0] = ReloadType::SingleRound;
        r.in.clipSize[0] = 1;
        r.in.clipAmmo = 1;
        r.Step();
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1);
        r.Trigger(1, false);
        r.in.clipAmmo = 0;
        r.Step();
        r.HandTo(0, Body::ZoneHipLeft);
        r.Squeeze(0, true);
        CHECK(r.body.HeldItem(0) >= 0 && r.body.items[r.body.HeldItem(0)].kind == ItemKind::Shell);
        float p[3];
        r.GunPart(1, GetGunProfile(GunType::Launcher).magwell, p);
        r.Clear();
        r.HandAt(0, p);
        CHECK(r.N(BodyEventType::ShellInsert) == 1);
        r.in.clipAmmo = 1;
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1);
    }
    {
        // a perk soda: appears in front, taken, tipped at the mouth
        Rig r;
        r.body.SpawnSoda(r.in, r.world, 'J');
        Pose sp;
        const int soda = (int)r.body.items.size() - 1;
        CHECK(r.world.GetPose(soda, sp));
        r.HandAt(0, sp.pos);
        r.Squeeze(0, true);
        CHECK(r.body.HeldItem(0) == soda);
        // the bottle's top at the mouth, tipped (its up pointing back at the face)
        const float a = 1.4f;
        r.in.hand[0].grip.rot[0] = sinf(a / 2);
        r.in.hand[0].grip.rot[1] = r.in.hand[0].grip.rot[2] = 0.0f;
        r.in.hand[0].grip.rot[3] = cosf(a / 2);
        float top[3];
        const float kTop[3] = { 0.0f, 0.10f, 0.0f };
        RotateByQuat(r.in.hand[0].grip.rot, kTop, top);
        float hand[3] = { 0.0f - top[0], 1.7f - 0.09f - top[1], -0.07f - top[2] };
        r.Clear();
        r.HandAt(0, hand);
        r.Step(70);
        CHECK(r.N(BodyEventType::SodaDrunk) == 1);
    }
    {
        // a pump shotgun: the off hand on the pump steadies it and racks it (back and forward)
        Rig r;
        r.in.gunType[0] = GunType::PumpShotgun;
        r.in.reload[0] = ReloadType::TubePump;
        r.in.clipSize[0] = 8;
        r.in.clipAmmo = 6;
        r.Step();
        float p[3];
        r.GunPart(1, GetGunProfile(GunType::PumpShotgun).foregrip, p);
        r.HandAt(0, p);
        r.Squeeze(0, true);
        CHECK(r.out.hands[1].twoHanded);
        float back[3];
        const float kBack[3] = { 0.0f, 0.0f, 0.10f };
        RotateByQuat(r.in.hand[1].grip.rot, kBack, back);
        float pb[3] = { p[0] + back[0], p[1] + back[1], p[2] + back[2] };
        r.Clear();
        r.HandAt(0, pb);
        r.HandAt(0, p);
        CHECK(r.N(BodyEventType::Rack) == 1);
        CHECK(r.N(BodyEventType::RoundEjected) == 1); // one was chambered: it flies out
        // shells from the hip, not magazines
        r.Squeeze(0, false);
        r.HandTo(0, Body::ZoneHipLeft);
        r.Squeeze(0, true);
        CHECK(r.body.HeldItem(0) >= 0 && r.body.items[r.body.HeldItem(0)].kind == ItemKind::Shell);
        r.GunPart(1, GetGunProfile(GunType::PumpShotgun).magwell, p);
        r.Clear();
        r.HandAt(0, p);
        CHECK(r.N(BodyEventType::ShellInsert) == 1);
        // no magazine to drop
        r.in.hand[1].buttonB = true;
        r.Step();
        CHECK(Count(r.out, BodyEventType::MagEject) == 0);
    }
    {
        // the holsters stay with the body when the head turns a little, and follow it past the limit
        Rig r;
        float chest0[3], chest1[3];
        r.body.ZonePoint(r.in.head, Body::ZoneChest, chest0);
        // (the head turned about the neck, 10 cm under and 9 cm behind the eyes: the eyes move round it)
        const float neck[3] = { r.in.head.pos[0], r.in.head.pos[1] - 0.10f, r.in.head.pos[2] + 0.09f };
        auto turnHead = [&](float half) {
            r.in.head.rot[1] = sinf(half);
            r.in.head.rot[3] = cosf(half);
            const float toNeck[3] = { 0.0f, -0.10f, 0.09f };
            float n[3];
            RotateByQuat(r.in.head.rot, toNeck, n);
            for (int k = 0; k < 3; ++k)
                r.in.head.pos[k] = neck[k] - n[k];
        };
        const float a = 30.0f * 3.14159265f / 180.0f * 0.5f;
        turnHead(a);
        r.Step();
        r.body.ZonePoint(r.in.head, Body::ZoneChest, chest1);
        CHECK(fabsf(chest1[0] - chest0[0]) < 1e-4f && fabsf(chest1[2] - chest0[2]) < 1e-4f);
        const float b = 90.0f * 3.14159265f / 180.0f * 0.5f;
        r.in.head.rot[1] = sinf(b);
        r.in.head.rot[3] = cosf(b);
        r.Step();
        CHECK(fabsf(r.out.torsoYaw - 50.0f * 3.14159265f / 180.0f) < 1e-3f);
    }
    {
        // a fast swing of the empty hand: melee, once (cooldown)
        Rig r;
        r.in.hand[0].vel[0] = 3.5f;
        r.Step();
        CHECK(Count(r.out, BodyEventType::Melee) == 1);
        r.Step(5);
        CHECK(Count(r.out, BodyEventType::Melee) == 0);
    {
        // the left hand eases onto the pistol's foregrip: none far away, soft near it, firm squeezing; a shot kicks
        // the gun, less with a hold
        auto kick = [](int holdMode) {
            Rig r;
            r.in.clipAmmo = r.in.clip[0] = 8;
            r.Step(5);
            float fg[3];
            r.GunPart(1, GetGunProfile(GunType::Pistol).foregrip, fg);
            if (holdMode >= 1)
            {
                r.HandAt(0, fg);
                if (holdMode == 2)
                    r.Squeeze(0, true);
                r.Step(60);
            }
            float rest[4];
            memcpy(rest, r.out.hands[1].pose.rot, sizeof(rest));
            r.in.hand[1].trigger = 1.0f;
            r.Step();
            r.in.clip[0] = 7;
            r.Clear();
            float most = 0.0f;
            for (int i = 0; i < 20; ++i)
            {
                r.Step();
                const float *q = r.out.hands[1].pose.rot;
                const float d = fabsf(q[0] * rest[0] + q[1] * rest[1] + q[2] * rest[2] + q[3] * rest[3]);
                most = fmaxf(most, 2.0f * acosf(fminf(1.0f, d)));
            }
            CHECK(r.N(BodyEventType::Shot) == 1);
            if (holdMode >= 1)
            {
                CHECK(r.out.hands[0].hold > 0.9f);
                CHECK(r.out.hands[0].firmHold == (holdMode == 2));
            }
            else
                CHECK(r.out.hands[0].hold == 0.0f);
            r.Step(60);
            return most;
        };
        const float free = kick(0), soft = kick(1), firm = kick(2);
        printf("kick: one hand %.1f deg, soft %.1f, firm %.1f\n", free * 57.3f, soft * 57.3f, firm * 57.3f);
        CHECK(free > 0.04f);
        CHECK(soft < free * 0.8f);
        CHECK(firm < soft * 0.8f);
        // halfway there: halfway eased
        Rig r;
        r.Step(5);
        float fg[3];
        r.GunPart(1, GetGunProfile(GunType::Pistol).foregrip, fg);
        fg[0] -= 0.105f;
        r.HandAt(0, fg);
        r.Step(60);
        CHECK(r.out.hands[0].hold > 0.2f && r.out.hands[0].hold < 0.8f);
    }
    }
    printf("%s (%d failures)\n", s_fails ? "FAILED" : "all passed", s_fails);
    return s_fails ? 1 : 0;
}
