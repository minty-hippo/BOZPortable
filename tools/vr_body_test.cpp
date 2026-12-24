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
        // the right hand puts its gun over its shoulder first
        r.HandTo(1, Body::ZoneShoulderRight);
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
        r.in.hand[0].vel[2] = -4.0f;
        r.Clear();
        r.Squeeze(0, false);
        const BodyEvent *t = nullptr;
        CHECK(r.N(BodyEventType::GrenadeThrow) == 1);
        (void)t;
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
        const int gun = 0;
        CHECK(r.world.GetPose(gun, gp));
        // the left hand, 1.5 m away, pointing at it
        float hand[3] = { gp.pos[0] - 1.0f, gp.pos[1] + 1.0f, gp.pos[2] + 0.5f };
        float d[3] = { gp.pos[0] - hand[0], gp.pos[1] - hand[1], gp.pos[2] - hand[2] };
        const float l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        for (float &v : d)
            v /= l;
        // a rotation taking -z to d
        const float f[3] = { 0.0f, 0.0f, -1.0f };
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
        // there into the other hand, asks the game to switch when its trigger is pulled
        Rig r;
        r.in.weaponCount = 2;
        r.in.activeSlot = 1;
        r.Step();
        CHECK(r.body.HeldItem(1) >= 0 && r.body.items[r.body.HeldItem(1)].data == 1);
        r.HandTo(0, Body::ZoneShoulderRight);
        r.Squeeze(0, true);
        CHECK(r.body.HeldItem(0) >= 0 && r.body.items[r.body.HeldItem(0)].data == 0);
        CHECK(Count(r.out, BodyEventType::SelectSlot) == 1);
        r.Rest(0);
        r.Step();
        r.Trigger(1, true);
        CHECK(Count(r.out, BodyEventType::Fire) == 1); // the right hand's gun is still the one in use
        r.Trigger(0, true);
        CHECK(Count(r.out, BodyEventType::SelectSlot) == 1 && Find(r.out, BodyEventType::SelectSlot)->slot == 0);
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
        const float a = 30.0f * 3.14159265f / 180.0f * 0.5f;
        r.in.head.rot[1] = sinf(a);
        r.in.head.rot[3] = cosf(a);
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
    }
    printf("%s (%d failures)\n", s_fails ? "FAILED" : "all passed", s_fails);
    return s_fails ? 1 : 0;
}
