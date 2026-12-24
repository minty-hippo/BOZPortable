// Tests for the VR body / holster logic (src/vr/bo1_vr_body.cpp), with scripted head and hand motion.
// Build: clang++ -std=c++17 -Isrc tools/vr_body_test.cpp src/vr/bo1_vr_body.cpp src/vr/bo1_vr_math.cpp -o vr_body_test
#include "vr/bo1_vr_body.h"

#include <cmath>
#include <cstdio>
#include <cstring>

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

static int Count(const BodyOutput &o, BodyEventType t)
{
    int n = 0;
    for (const auto &e : o.events)
        n += e.type == t;
    return n;
}

static void YawQuat(float yawDeg, float q[4])
{
    const float a = yawDeg * 3.14159265f / 180.0f * 0.5f;
    q[0] = 0.0f;
    q[1] = sinf(a);
    q[2] = 0.0f;
    q[3] = cosf(a);
}

struct Rig
{
    Body body;
    BodyInput in;
    BodyOutput out;
    Rig()
    {
        in.head.pos[0] = 0.0f;
        in.head.pos[1] = 1.7f;
        in.head.pos[2] = 0.0f;
        for (int h = 0; h < 2; ++h)
        {
            in.hand[h].tracked = true;
            in.hand[h].grip.pos[0] = h ? 0.2f : -0.2f;
            in.hand[h].grip.pos[1] = 1.3f;
            in.hand[h].grip.pos[2] = -0.35f;
        }
    }
    void Step(int frames = 1)
    {
        for (int i = 0; i < frames; ++i)
            body.Update(in, out);
    }
    // a hand to a holster (still), one frame
    void HandTo(int hand, Body::Zone z)
    {
        body.ZonePoint(in.head, z, in.hand[hand].grip.pos);
        for (float &v : in.hand[hand].vel)
            v = 0.0f;
        Step();
    }
};

int main()
{
    {
        // a grenade from the chest, thrown
        Rig r;
        r.Step();
        r.HandTo(0, Body::ZoneChest);
        CHECK(Count(r.out, BodyEventType::ZoneEnter) == 1);
        r.in.hand[0].squeeze = 1.0f;
        r.Step();
        CHECK(Count(r.out, BodyEventType::GrenadeGrab) == 1);
        CHECK(r.out.holding[0] == 2);
        r.in.hand[0].vel[2] = -3.0f; // forward, fast
        r.in.hand[0].grip.pos[2] = -0.5f;
        r.in.hand[0].squeeze = 0.0f;
        r.Step();
        CHECK(Count(r.out, BodyEventType::GrenadeThrow) == 1);
        CHECK(Count(r.out, BodyEventType::Melee) == 0); // holding a grenade when let go: no melee that frame
        CHECK(r.out.holding[0] == 0);
    }
    {
        // a grenade let go still: dropped, not thrown
        Rig r;
        r.Step();
        r.HandTo(0, Body::ZoneChest);
        r.in.hand[0].squeeze = 1.0f;
        r.Step();
        r.in.hand[0].squeeze = 0.0f;
        r.Step();
        CHECK(Count(r.out, BodyEventType::GrenadeDrop) == 1);
    }
    {
        // reload: drop the magazine, take one from the hip, put it into the magwell
        Rig r;
        r.Step();
        r.in.hand[1].buttonB = true;
        r.Step();
        CHECK(Count(r.out, BodyEventType::MagEject) == 1);
        CHECK(r.out.magOut);
        r.Step(); // held: no second eject
        CHECK(Count(r.out, BodyEventType::MagEject) == 0);
        r.in.hand[1].buttonB = false;
        r.HandTo(0, Body::ZoneHipLeft);
        r.in.hand[0].squeeze = 1.0f;
        r.Step();
        CHECK(Count(r.out, BodyEventType::MagGrab) == 1);
        // to the magwell (just under the gun hand's grip, in front)
        float mw[3];
        const float local[3] = { 0.0f, -0.06f, -0.10f };
        RotateByQuat(r.in.hand[1].grip.rot, local, mw);
        for (int i = 0; i < 3; ++i)
            r.in.hand[0].grip.pos[i] = r.in.hand[1].grip.pos[i] + mw[i] + 0.02f;
        r.Step();
        CHECK(Count(r.out, BodyEventType::MagInsert) == 1);
        CHECK(!r.out.magOut);
    }
    {
        // the gun hand can't take a magazine (its hip is the third weapon)
        Rig r;
        r.Step();
        r.HandTo(1, Body::ZoneHipRight);
        r.in.hand[1].squeeze = 1.0f;
        r.Step();
        CHECK(Count(r.out, BodyEventType::MagGrab) == 0);
        CHECK(Count(r.out, BodyEventType::WeaponSlot) == 1 && r.out.events[0].slot == 2);
    }
    {
        // over the shoulders: the gun-side one is the first weapon, the other the second
        Rig r;
        r.Step();
        r.HandTo(1, Body::ZoneShoulderRight);
        r.in.hand[1].squeeze = 1.0f;
        r.Step();
        CHECK(Count(r.out, BodyEventType::WeaponSlot) == 1 && r.out.events[0].slot == 0);
        r.in.hand[1].squeeze = 0.0f;
        r.Step();
        r.HandTo(1, Body::ZoneShoulderLeft);
        r.in.hand[1].squeeze = 1.0f;
        r.Step();
        CHECK(Count(r.out, BodyEventType::WeaponSlot) == 1 && r.out.events[0].slot == 1);
    }
    {
        // left-handed: the slots swap with the hands
        Rig r;
        r.body.cfg.gunHand = 0;
        r.Step();
        r.HandTo(0, Body::ZoneShoulderLeft);
        r.in.hand[0].squeeze = 1.0f;
        r.Step();
        CHECK(Count(r.out, BodyEventType::WeaponSlot) == 1 && r.out.events[0].slot == 0);
    }
    {
        // the holsters stay with the body when the head turns a little, and follow it past the limit
        Rig r;
        r.Step();
        float chest0[3], chest1[3];
        r.body.ZonePoint(r.in.head, Body::ZoneChest, chest0);
        YawQuat(30.0f, r.in.head.rot);
        r.Step();
        r.body.ZonePoint(r.in.head, Body::ZoneChest, chest1);
        CHECK(fabsf(chest1[0] - chest0[0]) < 1e-4f && fabsf(chest1[2] - chest0[2]) < 1e-4f);
        YawQuat(90.0f, r.in.head.rot);
        r.Step();
        CHECK(fabsf(r.out.torsoYaw - 50.0f * 3.14159265f / 180.0f) < 1e-3f);
        // the chest is now to the left (yaw +: turned left, facing -x)
        r.body.ZonePoint(r.in.head, Body::ZoneChest, chest1);
        CHECK(chest1[0] < -0.05f);
    }
    {
        // a fast swing of the empty off hand: melee, once (cooldown)
        Rig r;
        r.Step();
        r.in.hand[0].vel[0] = 3.5f;
        r.Step();
        CHECK(Count(r.out, BodyEventType::Melee) == 1);
        r.Step(5);
        CHECK(Count(r.out, BodyEventType::Melee) == 0);
    }
    {
        // two-handed: the off hand at the foregrip points the gun from the gun hand to it
        Rig r;
        r.in.hand[1].grip.pos[0] = 0.0f;
        r.in.hand[0].grip.pos[0] = 0.2f; // off hand forward and to the right
        r.in.hand[0].grip.pos[1] = 1.3f;
        r.in.hand[0].grip.pos[2] = -0.35f - 0.25f;
        r.in.hand[0].squeeze = 1.0f;
        r.Step();
        CHECK(r.out.twoHanded);
        float fwd[3];
        const float kFwd[3] = { 0.0f, 0.0f, -1.0f };
        RotateByQuat(r.out.weapon.rot, kFwd, fwd);
        // towards (0.2, 0, -0.25), normalised
        const float l = sqrtf(0.2f * 0.2f + 0.25f * 0.25f);
        CHECK(fabsf(fwd[0] - 0.2f / l) < 1e-3f && fabsf(fwd[2] + 0.25f / l) < 1e-3f && fabsf(fwd[1]) < 1e-3f);
    }
    printf("%s (%d failures)\n", s_fails ? "FAILED" : "all passed", s_fails);
    return s_fails ? 1 : 0;
}
