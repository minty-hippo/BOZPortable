// BOZportable VR: the player's body and hands (see bo1_vr_body.h)
#include "bo1_vr_body.h"

#include <cmath>

namespace bo1vr
{
namespace
{
const float kPi = 3.14159265f;

float Len(const float v[3])
{
    return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

float Dist(const float a[3], const float b[3])
{
    const float d[3] = { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
    return Len(d);
}

void Normalize(float v[3])
{
    const float l = Len(v);
    if (l > 1e-6f)
        for (int i = 0; i < 3; ++i)
            v[i] /= l;
}

void Cross(const float a[3], const float b[3], float out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

float WrapPi(float a)
{
    while (a > kPi)
        a -= 2.0f * kPi;
    while (a < -kPi)
        a += 2.0f * kPi;
    return a;
}

// a point given in a pose's own frame, in the tracking space
void PoseTransform(const Pose &p, const float local[3], float out[3])
{
    RotateByQuat(p.rot, local, out);
    for (int i = 0; i < 3; ++i)
        out[i] += p.pos[i];
}

// a rotation from its frame's axes (columns: x right, y up, z back)
void QuatFromAxes(const float x[3], const float y[3], const float z[3], float q[4])
{
    const float m00 = x[0], m11 = y[1], m22 = z[2];
    const float tr = m00 + m11 + m22;
    if (tr > 0.0f)
    {
        const float s = sqrtf(tr + 1.0f) * 2.0f;
        q[3] = 0.25f * s;
        q[0] = (y[2] - z[1]) / s;
        q[1] = (z[0] - x[2]) / s;
        q[2] = (x[1] - y[0]) / s;
    }
    else if (m00 > m11 && m00 > m22)
    {
        const float s = sqrtf(1.0f + m00 - m11 - m22) * 2.0f;
        q[3] = (y[2] - z[1]) / s;
        q[0] = 0.25f * s;
        q[1] = (y[0] + x[1]) / s;
        q[2] = (z[0] + x[2]) / s;
    }
    else if (m11 > m22)
    {
        const float s = sqrtf(1.0f + m11 - m00 - m22) * 2.0f;
        q[3] = (z[0] - x[2]) / s;
        q[0] = (y[0] + x[1]) / s;
        q[1] = 0.25f * s;
        q[2] = (z[1] + y[2]) / s;
    }
    else
    {
        const float s = sqrtf(1.0f + m22 - m00 - m11) * 2.0f;
        q[3] = (x[1] - y[0]) / s;
        q[0] = (z[0] + x[2]) / s;
        q[1] = (z[1] + y[2]) / s;
        q[2] = 0.25f * s;
    }
    const float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (int i = 0; i < 4; ++i)
        q[i] /= l;
}

// the holsters, in the body's frame (metres from the head: x right, y up, z back)
const float kZones[Body::ZoneCount][3] = {
    { 0.00f, -0.30f, -0.10f }, // chest: grenades
    { -0.19f, -0.62f, 0.00f }, // left hip
    { 0.19f, -0.62f, 0.00f },  // right hip
    { -0.17f, -0.10f, 0.14f }, // over the left shoulder
    { 0.17f, -0.10f, 0.14f },  // over the right shoulder
};

void Push(BodyOutput &out, BodyEventType t, int hand, int slot = 0, const float *vel = nullptr)
{
    BodyEvent e = { t, hand, slot, { 0, 0, 0 } };
    if (vel)
        for (int i = 0; i < 3; ++i)
            e.vel[i] = vel[i];
    out.events.push_back(e);
}
} // namespace

void Body::ZonePoint(const Pose &head, Zone z, float out[3]) const
{
    const float c = cosf(m_torsoYaw), s = sinf(m_torsoYaw);
    const float right[3] = { c, 0.0f, -s }, back[3] = { s, 0.0f, c };
    const float *o = kZones[z];
    for (int i = 0; i < 3; ++i)
        out[i] = head.pos[i] + right[i] * o[0] + back[i] * o[2];
    out[1] += o[1];
}

void Body::Update(const BodyInput &in, BodyOutput &out)
{
    out.events.clear();
    out.haptic[0] = out.haptic[1] = 0.0f;
    const int gun = cfg.gunHand ? 1 : 0, off = 1 - gun;

    // the body's facing follows the head's, late (looking over a shoulder doesn't turn the holsters)
    float fwd[3];
    static const float kForward[3] = { 0.0f, 0.0f, -1.0f };
    RotateByQuat(in.head.rot, kForward, fwd);
    const float headYaw = atan2f(-fwd[0], -fwd[2]);
    if (!m_torsoInit)
    {
        m_torsoYaw = headYaw;
        m_torsoInit = true;
    }
    const float follow = cfg.torsoFollowDeg * kPi / 180.0f;
    const float diff = WrapPi(headYaw - m_torsoYaw);
    if (diff > follow)
        m_torsoYaw = WrapPi(m_torsoYaw + diff - follow);
    else if (diff < -follow)
        m_torsoYaw = WrapPi(m_torsoYaw + diff + follow);
    out.torsoYaw = m_torsoYaw;

    float zone[ZoneCount][3];
    for (int z = 0; z < ZoneCount; ++z)
        ZonePoint(in.head, (Zone)z, zone[z]);

    const HandInput &g = in.hand[gun];
    // the gun's frame: the gun hand's grip
    Pose gunPose = g.grip;
    float magwell[3] = {}, foregrip[3] = {};
    PoseTransform(gunPose, cfg.magwell, magwell);
    PoseTransform(gunPose, cfg.foregrip, foregrip);

    for (int h = 0; h < 2; ++h)
    {
        const HandInput &hi = in.hand[h];
        if (!hi.tracked)
        {
            m_squeezing[h] = false;
            m_inZone[h] = -1;
            continue;
        }
        if (m_holding[h] == 0 && h == gun)
            m_holding[h] = 1;
        m_meleeCooldown[h] = std::fmax(0.0f, m_meleeCooldown[h] - in.dt);

        // which holster the hand is at (the nearest one in reach)
        int at = -1;
        float best = cfg.zoneRadius;
        for (int z = 0; z < ZoneCount; ++z)
        {
            const float d = Dist(hi.grip.pos, zone[z]);
            if (d < best)
            {
                best = d;
                at = z;
            }
        }
        const bool emptyish = m_holding[h] == 0 || (h == gun && m_holding[h] == 1);
        if (at >= 0 && at != m_inZone[h] && emptyish)
        {
            Push(out, BodyEventType::ZoneEnter, h, at);
            out.haptic[h] = std::fmax(out.haptic[h], 0.3f);
        }
        m_inZone[h] = at;

        const bool wasSqueezing = m_squeezing[h];
        bool letGo = false; // a grenade or magazine let go this frame (a throw is no melee)
        m_squeezing[h] = wasSqueezing ? hi.squeeze > cfg.squeezeOff : hi.squeeze > cfg.squeezeOn;
        if (m_squeezing[h] && !wasSqueezing && emptyish)
        {
            if (at == ZoneChest)
            {
                m_holding[h] = 2;
                Push(out, BodyEventType::GrenadeGrab, h);
                out.haptic[h] = 0.6f;
            }
            else if (h == off && (at == ZoneHipLeft || at == ZoneHipRight))
            {
                m_holding[h] = 3;
                Push(out, BodyEventType::MagGrab, h);
                out.haptic[h] = 0.5f;
            }
            else if (h == gun && (at == ZoneShoulderLeft || at == ZoneShoulderRight))
            {
                // the gun-side shoulder: the first weapon, the other shoulder: the second
                const bool gunSide = (at == ZoneShoulderRight) == (gun == 1);
                Push(out, BodyEventType::WeaponSlot, h, gunSide ? 0 : 1);
                out.haptic[h] = 0.6f;
            }
            else if (h == gun && at == (gun == 1 ? ZoneHipRight : ZoneHipLeft))
            {
                Push(out, BodyEventType::WeaponSlot, h, 2);
                out.haptic[h] = 0.6f;
            }
        }
        else if (!m_squeezing[h] && wasSqueezing)
        {
            letGo = m_holding[h] >= 2;
            if (m_holding[h] == 2)
            {
                Push(out, Len(hi.vel) > cfg.throwSpeed ? BodyEventType::GrenadeThrow : BodyEventType::GrenadeDrop, h, 0,
                     hi.vel);
                m_holding[h] = h == gun ? 1 : 0;
            }
            else if (m_holding[h] == 3)
                m_holding[h] = 0; // the magazine dropped
        }

        // a magazine brought to the magwell goes in
        if (h == off && m_holding[h] == 3 && in.hand[gun].tracked && Dist(hi.grip.pos, magwell) < cfg.magwellReach)
        {
            m_holding[h] = 0;
            m_magOut = false;
            Push(out, BodyEventType::MagInsert, h);
            out.haptic[h] = 0.8f;
            out.haptic[gun] = std::fmax(out.haptic[gun], 0.5f);
        }

        // a swing: melee (not while holding a grenade or a magazine, nor at a holster)
        if (m_holding[h] < 2 && !letGo && at < 0 && m_meleeCooldown[h] <= 0.0f && Len(hi.vel) > cfg.meleeSpeed)
        {
            m_meleeCooldown[h] = 0.6f;
            Push(out, BodyEventType::Melee, h, 0, hi.vel);
            out.haptic[h] = 1.0f;
        }
    }

    // the gun hand's B / Y: the magazine drops
    if (g.tracked && g.buttonB && !m_bWas[gun] && !m_magOut)
    {
        m_magOut = true;
        Push(out, BodyEventType::MagEject, gun);
        out.haptic[gun] = std::fmax(out.haptic[gun], 0.4f);
    }
    m_bWas[gun] = g.tracked && g.buttonB;

    // the gun: in the gun hand; the off hand squeezing at the foregrip points it (two-handed)
    out.weaponValid = g.tracked;
    out.twoHanded = false;
    if (g.tracked)
    {
        out.weapon = gunPose;
        const HandInput &o = in.hand[off];
        if (o.tracked && m_squeezing[off] && m_holding[off] == 0 && Dist(o.grip.pos, foregrip) < cfg.foregripReach)
        {
            float z[3] = { g.grip.pos[0] - o.grip.pos[0], g.grip.pos[1] - o.grip.pos[1], g.grip.pos[2] - o.grip.pos[2] };
            Normalize(z); // back along the barrel
            float up[3];
            static const float kUp[3] = { 0.0f, 1.0f, 0.0f };
            RotateByQuat(g.grip.rot, kUp, up);
            float x[3], y[3];
            Cross(up, z, x);
            Normalize(x);
            Cross(z, x, y);
            QuatFromAxes(x, y, z, out.weapon.rot);
            out.twoHanded = true;
        }
    }
    out.magOut = m_magOut;
    out.holding[0] = m_holding[0];
    out.holding[1] = m_holding[1];
}
} // namespace bo1vr
