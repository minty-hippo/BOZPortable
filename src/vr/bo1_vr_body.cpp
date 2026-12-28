// BOZportable VR: the player's body, hands and the things they hold (see bo1_vr_body.h)
#include "bo1_vr_body.h"

#include <cmath>
#include <cstring>

namespace bo1vr
{
namespace
{
const float kPi = 3.14159265f;
const float kForward[3] = { 0.0f, 0.0f, -1.0f };
const float kBack[3] = { 0.0f, 0.0f, 1.0f };
const float kUp[3] = { 0.0f, 1.0f, 0.0f };
const float kPin[3] = { 0.0f, 0.07f, 0.0f }; // a grenade's pin, from the hand holding it
const float kCord[3] = { 0.0f, -0.07f, 0.03f }; // a stick grenade's cord: out of the bottom of its handle
const float kZero[3] = { 0.0f, 0.0f, 0.0f };

float Len(const float v[3])
{
    return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

float Dist(const float a[3], const float b[3])
{
    const float d[3] = { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
    return Len(d);
}

float Dot(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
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

void PoseTransform(const Pose &p, const float local[3], float out[3])
{
    RotateByQuat(p.rot, local, out);
    for (int i = 0; i < 3; ++i)
        out[i] += p.pos[i];
}

// the holsters, in the body's frame (metres from the head: x right, y up, z back)
const float kZones[Body::ZoneCount][3] = {
    { 0.13f, -0.46f, -0.08f },  // the right of the chest, on the vest: grenades (the lower chest, out front)
    // the hips' pouches: on the front of the hips, high enough to reach sitting down (a chair's arms and the thighs
    // are where they'd be lower and further out)
    { -0.18f, -0.55f, -0.05f }, // left hip: magazines / shells
    { 0.18f, -0.55f, -0.05f },  // right hip: magazines / shells, and the third weapon
    { -0.17f, -0.10f, 0.14f },  // over the left shoulder: the second weapon
    { 0.17f, -0.10f, 0.14f },   // over the right shoulder: the first weapon
    { -0.13f, -0.46f, -0.08f }, // the left of the chest: the tactical
    { 0.0f, -0.64f, -0.07f },   // the front of the belt: mines
    { -0.26f, -0.56f, 0.06f },  // the left hip, behind the magazines' pouch, handle up: the knife
};
// how near a hand must be to each (the chest's small pouches close together, the shoulders' and hips' larger), as a
// share of BodyConfig::zoneRadius
const float kZoneReach[Body::ZoneCount] = { 0.7f, 1.0f, 1.0f, 1.0f, 1.0f, 0.7f, 0.6f, 0.55f };

// about how far a thing reaches from its middle: a hand that near is on it
float ItemRadius(ItemKind k)
{
    return k == ItemKind::Gun ? 0.15f : k == ItemKind::Knife ? 0.1f : 0.05f;
}

const Body::Zone kSlotZone[3] = { Body::ZoneShoulderRight, Body::ZoneShoulderLeft, Body::ZoneHipRight };
} // namespace

// a new gun's holster: a pistol (a revolver) at the right hip, a long gun over the right shoulder, else the left, the
// first of them no other gun holds
int Body::FreeGunZone(const BodyInput &in, int slot, int self) const
{
    const GunType t = in.gunType[slot >= 0 && slot < 3 ? slot : 0];
    const bool sidearm = t == GunType::Pistol || t == GunType::Revolver;
    const Zone pref[3] = { sidearm ? ZoneHipRight : ZoneShoulderRight, sidearm ? ZoneShoulderRight : ZoneShoulderLeft,
                           sidearm ? ZoneShoulderLeft : ZoneHipRight };
    for (Zone z : pref)
    {
        bool taken = false;
        for (int i = 0; i < (int)items.size(); ++i)
            if (i != self && items[i].kind == ItemKind::Gun && items[i].where != 0 && !items[i].dwLeft && items[i].home == z)
                taken = true;
        if (!taken)
            return z;
    }
    return pref[0];
}
namespace
{

const GunProfile kProfiles[(int)GunType::Count] = {
    // foregrip                 magwell / port            slide / handle / bolt    travel  ejection port          slide  tube   pump
    { { 0.0f, -0.02f, -0.02f }, { 0.0f, -0.10f, 0.01f }, { 0.0f, 0.06f, 0.03f }, 0.045f, { 0.02f, 0.05f, -0.05f }, true, false, false }, // pistol
    { { 0.0f, -0.03f, -0.22f }, { 0.0f, -0.07f, -0.10f }, { 0.04f, 0.03f, -0.12f }, 0.06f, { 0.03f, 0.03f, -0.08f }, true, false, false }, // smg
    { { 0.0f, -0.03f, -0.32f }, { 0.0f, -0.08f, -0.12f }, { 0.0f, 0.06f, 0.10f }, 0.08f, { 0.03f, 0.03f, -0.10f }, true, false, false },   // rifle
    { { 0.0f, -0.03f, -0.38f }, { 0.0f, -0.08f, -0.14f }, { 0.04f, 0.04f, -0.06f }, 0.08f, { 0.03f, 0.03f, -0.12f }, true, false, false }, // mg
    { { 0.0f, -0.04f, -0.34f }, { 0.0f, -0.06f, -0.14f }, { 0.0f, -0.04f, -0.34f }, 0.09f, { 0.03f, 0.03f, -0.10f }, true, true, true },  // pump shotgun
    { { 0.0f, -0.04f, -0.32f }, { 0.0f, -0.08f, -0.12f }, { 0.04f, 0.03f, -0.10f }, 0.07f, { 0.03f, 0.03f, -0.10f }, true, false, false }, // auto shotgun
    { { 0.0f, -0.03f, -0.36f }, { 0.0f, -0.08f, -0.10f }, { 0.05f, 0.04f, 0.00f }, 0.09f, { 0.03f, 0.04f, -0.06f }, true, false, false },  // bolt sniper
    { { 0.0f, -0.04f, -0.30f }, { 0.0f, 0.02f, 0.10f }, { 0.0f, 0.0f, 0.0f }, 0.0f, { 0.0f, 0.0f, 0.0f }, false, false, false },           // launcher
    { { 0.0f, -0.03f, -0.20f }, { 0.0f, -0.07f, -0.06f }, { 0.0f, 0.0f, 0.0f }, 0.0f, { 0.0f, 0.0f, 0.0f }, false, false, false },         // wonder
    { { 0.0f, -0.02f, -0.02f }, { -0.04f, 0.03f, -0.05f }, { 0.0f, 0.0f, 0.0f }, 0.0f, { -0.04f, 0.03f, -0.05f }, false, false, false },    // revolver (the cylinder swung out)
    { { 0.0f, -0.04f, -0.35f }, { 0.0f, 0.03f, -0.10f }, { 0.0f, 0.0f, 0.0f }, 0.0f, { 0.0f, 0.03f, -0.10f }, false, false, false },       // break shotgun (the breech)
};

void Push(BodyOutput &out, BodyEventType t, int hand, int slot = 0, const float *vel = nullptr)
{
    BodyEvent e = { t, hand, slot, { 0, 0, 0 }, false };
    if (vel)
        for (int i = 0; i < 3; ++i)
            e.vel[i] = vel[i];
    out.events.push_back(e);
}

void Haptic(BodyOutput &out, int hand, float v)
{
    out.haptic[hand] = std::fmax(out.haptic[hand], v);
}

// how far a hand is along a gun's barrel axis, backwards, from the gun's grip
float AlongBack(const Pose &gunGrip, const float p[3])
{
    float back[3];
    RotateByQuat(gunGrip.rot, kBack, back);
    return Dot(p, back) - Dot(gunGrip.pos, back);
}
void QMul(const float a[4], const float b[4], float o[4])
{
    o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}

// a to b by t, the short way (normalized lerp: close enough for the small turns here)
void QNlerp(const float a[4], const float b[4], float t, float o[4])
{
    const float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    const float sb = d < 0.0f ? -1.0f : 1.0f;
    float l = 0.0f;
    for (int i = 0; i < 4; ++i)
    {
        o[i] = a[i] * (1.0f - t) + b[i] * t * sb;
        l += o[i] * o[i];
    }
    l = sqrtf(l);
    for (int i = 0; i < 4; ++i)
        o[i] = l > 1e-6f ? o[i] / l : (i == 3 ? 1.0f : 0.0f);
}

float SmoothStep(float edge0, float edge1, float x)
{
    float t = (x - edge0) / (edge1 - edge0);
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    return t * t * (3.0f - 2.0f * t);
}

const GunRecoil kRecoil[(int)GunType::Count] = {
    { 7.0f, 0.025f, true },   // pistol
    { 3.0f, 0.015f, true },   // smg
    { 4.0f, 0.020f, true },   // rifle
    { 3.5f, 0.020f, true },   // mg
    { 12.0f, 0.050f, false }, // pump shotgun
    { 8.0f, 0.035f, true },   // auto shotgun
    { 10.0f, 0.045f, false }, // bolt sniper
    { 9.0f, 0.040f, false },  // launcher
    { 5.0f, 0.020f, false },  // wonder
    { 11.0f, 0.030f, false }, // revolver
    { 13.0f, 0.050f, false }, // break shotgun
};
constexpr float kCycleTime = 0.07f; // a slide's trip back and forward as a round goes off
constexpr float kRecoilOmega = 28.0f; // the kick's spring (rad/s), damped to settle in a few tenths of a second
} // namespace

const GunRecoil &GetGunRecoil(GunType t)
{
    return kRecoil[(int)t < (int)GunType::Count ? (int)t : 0];
}

// rounds gone from a held gun since the last frame (the game counts its rounds): each one kicks the gun in its hand,
// less with the other hand holding it, and cycles its slide
void Body::Shots(const BodyInput &in, BodyOutput &out)
{
    const float dt = std::fmin(in.dt, 1.0f / 30.0f);
    for (int h = 0; h < 2; ++h)
    {
        HandState &hs = m_hand[h];
        // the springs (two steps a frame)
        const float k = kRecoilOmega * kRecoilOmega, c = 2.0f * 0.75f * kRecoilOmega;
        for (int st = 0; st < 2; ++st)
        {
            const float d = dt * 0.5f;
            hs.climbVel += (-k * hs.climb - c * hs.climbVel) * d;
            hs.climb += hs.climbVel * d;
            hs.backVel += (-k * hs.back - c * hs.backVel) * d;
            hs.back += hs.backVel * d;
        }
        hs.cycleT += dt;
    }
    for (int s = 0; s < 3; ++s)
    {
        if (in.slotId[s] != m_shotSlotId[s])
        {
            m_shotSlotId[s] = in.slotId[s];
            m_shotClip[s] = in.clip[s];
            m_shotDual[s] = in.dualClip[s];
            continue;
        }
        for (int left = 0; left < 2; ++left)
        {
            int &last = left ? m_shotDual[s] : m_shotClip[s];
            const int now = left ? in.dualClip[s] : in.clip[s];
            const int fired = last >= 0 ? last - now : 0;
            last = now;
            if (fired <= 0 || fired > 3)
                continue; // (none, or a magazine taken out)
            const int g = GunForSlot(s, left != 0);
            if (g < 0 || items[g].where != 1)
                continue;
            const int h = items[g].hand;
            HandState &hs = m_hand[h];
            if (!hs.triggering && !hs.firing)
                continue; // (not this hand's shot)
            const HandState &os = m_hand[1 - h];
            const GunRecoil &r = GetGunRecoil(in.gunType[s]);
            const float power = std::fmax(0.5f, std::fmin(2.0f, in.power[s]));
            const float scale = power * (os.hold > 0.01f && os.item < 0
                                             ? (os.firm ? cfg.recoilFirm : cfg.recoilFree + (cfg.recoilSoft - cfg.recoilFree) * os.hold)
                                             : cfg.recoilFree);
            // (an impulse that peaks near the gun's own climb and travel)
            hs.climbVel += r.climbDeg * kPi / 180.0f * scale * kRecoilOmega * 2.2f * (float)fired;
            hs.backVel += r.back * scale * kRecoilOmega * 2.2f * (float)fired;
            if (r.cycles)
                hs.cycleT = 0.0f;
            Haptic(out, h, std::fmin(1.0f, 0.4f + 0.45f * scale + 0.15f * (power - 1.0f)));
            if (os.hold > 0.01f && os.item < 0)
                Haptic(out, 1 - h, 0.25f + 0.35f * scale * os.hold);
            BodyEvent e = { BodyEventType::Shot, h, s, { 0, 0, 0 }, left != 0 };
            out.events.push_back(e);
        }
    }
}

const GunProfile &ProfileFor(const BodyInput &in, int slot)
{
    slot = slot >= 0 && slot < 3 ? slot : 0;
    return in.hasProfile[slot] ? in.profile[slot] : GetGunProfile(in.gunType[slot]);
}

const GunProfile &GetGunProfile(GunType t)
{
    return kProfiles[(int)t < (int)GunType::Count ? (int)t : 0];
}

void GunPoint(const Pose &grip, bool leftHand, const float local[3], float out[3])
{
    const float l[3] = { leftHand ? -local[0] : local[0], local[1], local[2] };
    PoseTransform(grip, l, out);
}

// where on a long gun's handguard the other hand at 'hand' holds it: the foregrip's height and side, as far along
// the gun as the hand is (from just ahead of the magazine well to a third past the foregrip), in the gun's frame
void HandguardPoint(const Pose &grip, bool leftHand, const GunProfile &gp, const float hand[3], float local[3])
{
    float U[3], B[3], R[3];
    RotateByQuat(grip.rot, kUp, U);
    RotateByQuat(grip.rot, kBack, B);
    Cross(U, B, R);
    const float d[3] = { hand[0] - grip.pos[0], hand[1] - grip.pos[1], hand[2] - grip.pos[2] };
    const float along = Dot(d, B); // (negative ahead)
    const float nearZ = std::min(gp.foregrip[2] * 0.55f, gp.magwell[2] - 0.04f), farZ = gp.foregrip[2] * 1.35f;
    local[0] = gp.foregrip[0];
    local[1] = gp.foregrip[1];
    local[2] = std::max(farZ, std::min(nearZ, along));
    (void)R;
    (void)leftHand;
}

void Body::ZonePoint(const Pose &head, Zone z, float out[3]) const
{
    // from the neck, not the eyes: the head pitching or rolling (looking down at the vest) moves the eyes forward and
    // down, not the body; the neck sits about 10 cm below and 9 cm behind the eyes, in the head's own frame (the
    // zones are placed from the eyes held level: the same places then)
    const float toNeck[3] = { 0.0f, -0.10f, 0.09f };
    float n[3];
    RotateByQuat(head.rot, toNeck, n);
    const float neck[3] = { head.pos[0] + n[0], head.pos[1] + n[1], head.pos[2] + n[2] };
    const float c = cosf(m_torsoYaw), s = sinf(m_torsoYaw);
    const float right[3] = { c, 0.0f, -s }, back[3] = { s, 0.0f, c };
    const float *o = kZones[z];
    for (int i = 0; i < 3; ++i)
        out[i] = neck[i] + right[i] * o[0] + back[i] * (o[2] - toNeck[2]);
    out[1] += o[1] - toNeck[1];
}

int Body::NewItem(ItemKind kind, int data)
{
    Item it;
    it.kind = kind;
    it.data = data;
    it.where = 0;
    it.hand = -1;
    it.zone = -1;
    it.from = { { 0, 0, 0 }, { 0, 0, 0, 1 } };
    items.push_back(it);
    return (int)items.size() - 1;
}

int Body::GunForSlot(int slot) const
{
    return GunForSlot(slot, false);
}

int Body::GunForSlot(int slot, bool dwLeft) const
{
    for (int i = 0; i < (int)items.size(); ++i)
        if (items[i].kind == ItemKind::Gun && items[i].data == slot && items[i].dwLeft == dwLeft && items[i].where != 0)
            return i;
    return -1;
}

int Body::Clip(const BodyInput &in, const Item &g) const
{
    const int s = g.data >= 0 && g.data < 3 ? g.data : 0;
    if (g.dwLeft)
        return in.dualClip[s];
    return s == in.activeSlot ? in.clipAmmo : in.clip[s]; // the weapon in use: the game's live count
}

// loaded from the top, through the action (near the bolt) rather than into a magwell
bool TopLoaded(ReloadType r)
{
    return r == ReloadType::StripperBolt || r == ReloadType::EnBloc;
}

bool ReloadUsesShells(ReloadType r)
{
    return r == ReloadType::TubePump || r == ReloadType::TubeAuto || r == ReloadType::BreakAction ||
           r == ReloadType::SingleRound;
}

void Body::Grab(int hand, int item, World &world, BodyOutput &out)
{
    Item &it = items[item];
    if (it.where == 3)
        world.Remove(item);
    it.where = 1;
    it.hand = hand;
    m_hand[hand].item = item;
    m_hand[hand].hover = -1;
    Push(out, BodyEventType::ItemGrabbed, hand, item);
    Haptic(out, hand, 0.5f);
}

// a throw's speed: the swing's, not the instant of letting go's (a hand already slowing as it opens): the fastest of
// the last few frames, eased with its neighbours (tracking's jitter), along the swing
void ThrowVelocity(const float hist[6][3], int at, const float now[3], float out[3])
{
    int best = -1;
    float bs = Len(now);
    for (int i = 0; i < 6; ++i)
    {
        const float sp = Len(hist[i]);
        if (sp > bs)
        {
            bs = sp;
            best = i;
        }
    }
    if (best < 0)
    {
        memcpy(out, now, sizeof(float) * 3);
        return;
    }
    const int a = (best + 5) % 6, b = (best + 1) % 6;
    for (int k = 0; k < 3; ++k)
        out[k] = 0.5f * hist[best][k] + 0.25f * hist[a][k] + 0.25f * (b == at ? now[k] : hist[b][k]);
}

Pose Body::GunGrip(const BodyInput &in, int item) const
{
    const Item &it = items[item];
    const int hand = it.where == 1 && it.hand >= 0 && it.hand < 2 ? it.hand : 1;
    const Pose &h = in.hand[hand].grip;
    if (!it.foreHeld)
        return h;
    Pose g;
    QMul(h.rot, it.foreRot, g.rot);
    float w[3];
    RotateByQuat(h.rot, it.foreOff, w);
    for (int k = 0; k < 3; ++k)
        g.pos[k] = h.pos[k] + w[k];
    return g;
}

void Body::Release(int hand, const BodyInput &in, World &world, BodyOutput &out, const float (*zp)[3])
{
    const int item = m_hand[hand].item;
    if (item < 0)
        return;
    Item &it = items[item];
    const HandInput &hi = in.hand[hand];
    m_hand[hand].item = -1;
    m_hand[hand].meleeCooldown = 0.4f; // the hand still moving after a toss is no melee
    const int zone = m_hand[hand].inZone;
    if (it.kind == ItemKind::Knife)
    {
        // let go anywhere: back in its sheath (it isn't thrown away)
        it.where = 2;
        it.zone = ZoneKnife;
        if (zone == ZoneKnife)
        {
            Push(out, BodyEventType::Holstered, hand, -1);
            Haptic(out, hand, 0.4f);
        }
        return;
    }
    if (it.kind == ItemKind::Gun && it.data >= 0 && it.data < 3 && !it.foreHeld)
    {
        // the other hand gripping its forend (squeezing there): it stays in that hand, held by the forend, so this one
        // can work its bolt (a rifle's held up by the left hand while the right works the bolt)
        const int o = 1 - hand;
        HandState &os = m_hand[o];
        const GunProfile &fgp = ProfileFor(in, it.data);
        if (os.item < 0 && os.onSlide == -2 && os.firm && os.hold > 0.8f && in.hand[o].tracked &&
            -fgp.foregrip[2] > 0.10f)
        {
            const Pose &G = out.hands[hand].pose; // (the gun as it was last drawn: two-handed, kick and all)
            const Pose &L = in.hand[o].grip;
            const float li[4] = { -L.rot[0], -L.rot[1], -L.rot[2], L.rot[3] };
            QMul(li, G.rot, it.foreRot);
            const float d[3] = { G.pos[0] - L.pos[0], G.pos[1] - L.pos[1], G.pos[2] - L.pos[2] };
            RotateByQuat(li, d, it.foreOff);
            it.foreHeld = true;
            it.foreMirror = hand == 0;
            it.hand = o;
            os.item = item;
            os.onSlide = -1;
            os.hold = 0.0f;
            os.onGun = false;
            Haptic(out, o, 0.3f);
            return;
        }
    }
    if (it.kind == ItemKind::Gun && it.foreHeld)
        it.foreHeld = false; // (let go of by the forend: it goes where a gun let go of goes)
    if (it.kind == ItemKind::Gun && it.data >= 0 && it.data < 3)
    {
        // a gun let go of goes into a holster readily: its own, or the nearest free one (a shoulder or the right
        // hip) within a generous reach of it; and let go of near the body without being thrown (the hand still
        // slow, by the torso), back in its own. Only one tossed, or let go of held out away from the body, falls
        int to = zone == it.home ? zone : -1;
        if (to < 0 && zp)
        {
            const Zone gz[4] = { (Zone)it.home, ZoneShoulderRight, ZoneShoulderLeft, ZoneHipRight };
            float bd = cfg.zoneRadius * 1.6f;
            for (Zone z : gz)
            {
                if (z < 0 || z >= ZoneCount)
                    continue;
                // (taken only by a gun in it now: one whose holster it was but is in a hand gets another when let go)
                bool taken = false;
                for (int i = 0; i < (int)items.size(); ++i)
                    if (i != item && items[i].kind == ItemKind::Gun && items[i].where == 2 && !items[i].dwLeft &&
                        items[i].zone == z)
                        taken = true;
                const float d = Dist(hi.grip.pos, zp[z]);
                if (!taken && d < bd)
                {
                    bd = d;
                    to = z;
                }
            }
        }
        if (to < 0 && it.home >= 0)
        {
            // (against the chest or at the sides and back, measured along the torso's facing: not out in front,
            // where guns are worked)
            const float dx = hi.grip.pos[0] - in.head.pos[0], dz = hi.grip.pos[2] - in.head.pos[2];
            const float c = cosf(m_torsoYaw), sn = sinf(m_torsoYaw);
            const float fwd = -(dx * sn + dz * c), side = dx * c - dz * sn;
            const float below = in.head.pos[1] - hi.grip.pos[1];
            if (fwd < 0.2f && fabsf(side) < 0.45f && fwd > -0.35f && below > -0.1f && below < 0.95f &&
                Len(hi.vel) < 1.5f)
                to = it.home;
        }
        if (to >= 0)
        {
            it.where = 2;
            it.zone = it.home = to;
            Push(out, BodyEventType::Holstered, hand, it.data);
            Haptic(out, hand, 0.4f);
            return;
        }
    }
    if ((it.kind == ItemKind::Grenade && !it.pinPulled && zone == ZoneChest) ||
        ((it.kind == ItemKind::Magazine || it.kind == ItemKind::Shell) && (zone == ZoneHipLeft || zone == ZoneHipRight)))
    {
        it.where = 0; // back in its pouch
        return;
    }
    if (it.kind == ItemKind::Grenade && it.data == 2)
    {
        // a mine: planted if let go of low (within half a metre of the floor, the floor ~1.6 m under the eyes),
        // else back in its pouch
        it.where = 0;
        if (hi.grip.pos[1] < in.head.pos[1] - 1.1f)
        {
            Push(out, BodyEventType::MinePlaced, hand, item, hi.grip.pos);
            Haptic(out, hand, 0.6f);
        }
        return;
    }
    if (it.kind == ItemKind::Grenade && it.data == 1 && zone == ZoneChestLeft)
    {
        it.where = 0; // a tactical back in its pouch
        return;
    }
    if (it.kind == ItemKind::Grenade && it.pinPulled)
    {
        it.where = 0; // the lever flies (a tactical: let go): the game throws it
        float tv[3];
        ThrowVelocity(m_hand[hand].velHist, m_hand[hand].velAt, hi.vel, tv);
        Push(out, BodyEventType::GrenadeThrow, hand, item, tv);
        return;
    }
    // anything else falls
    it.where = 3;
    it.hand = -1;
    float tv[3];
    ThrowVelocity(m_hand[hand].velHist, m_hand[hand].velAt, hi.vel, tv);
    world.Spawn(item, it.kind, it.kind == ItemKind::Soda && it.empty ? 0 : it.data, hi.grip, tv);
    Push(out, BodyEventType::ItemDropped, hand, item, tv);
}

void Body::SyncGuns(const BodyInput &in, World &world, BodyOutput &out)
{
    // a gun no longer the game's (its slot now another weapon, or none): gone from the hand, holster or floor
    auto drop = [&](int g) {
        if (items[g].where == 1)
            m_hand[items[g].hand].item = -1;
        if (items[g].where == 3)
            world.Remove(g);
        items[g].where = 0;
    };
    for (int s = 0; s < 3; ++s)
        if (in.slotId[s] != m_lastSlotId[s])
        {
            for (int left = 0; left < 2; ++left)
            {
                const int g = GunForSlot(s, left != 0);
                if (g >= 0)
                    drop(g);
            }
            m_lastSlotId[s] = in.slotId[s];
            m_lastSlotClip[s] = m_lastDualClip[s] = -1;
        }
    // the game's weapons: one gun per slot (two for a dual-wield weapon: its left gun is kept at the left hip); a new
    // one in use goes to the hand that held the old one (that one to its holster), its left gun to the other hand
    for (int s = 0; s < 3; ++s)
        for (int left = 0; left < 2; ++left)
        {
            const int g = GunForSlot(s, left != 0);
            const bool wanted = s < in.weaponCount && !in.slotEmpty[s] && (!left || in.dual[s]);
            if (!wanted)
            {
                if (g >= 0)
                    drop(g);
                continue;
            }
            if (g >= 0)
                continue;
            const int ng = NewItem(ItemKind::Gun, s);
            items[ng].dwLeft = left != 0;
            items[ng].where = 2;
            items[ng].zone = items[ng].home = left ? ZoneHipLeft : FreeGunZone(in, s, ng);
            if (s != in.activeSlot)
                continue;
            int hand = -1;
            if (in.dual[s])
                hand = left ? 0 : 1; // (a pair: the right gun in the right hand, the left in the left)
            else if (left)
                hand = m_hand[0].item < 0 ? 0 : m_hand[1].item < 0 ? 1 : -1;
            else
            {
                for (int h = 0; h < 2; ++h)
                    if (m_hand[h].item >= 0 && items[m_hand[h].item].kind == ItemKind::Gun)
                        hand = h;
                if (hand < 0)
                    hand = m_hand[1].item < 0 ? 1 : m_hand[0].item < 0 ? 0 : -1;
            }
            if (hand < 0)
                continue;
            const int old = m_hand[hand].item;
            if (old >= 0)
            {
                if (items[old].kind == ItemKind::Gun)
                {
                    items[old].where = 2;
                    items[old].zone = items[old].home; // (its own holster)
                }
                else
                    continue; // the hand is busy (a grenade, a magazine): the new gun waits in its holster
            }
            items[ng].where = 1;
            items[ng].hand = hand;
            items[ng].zone = -1;
            m_hand[hand].item = ng;
        }
    // a dual-wield pair the game has just switched to (Pack-a-Punched, a mystery box, a weapon swap) while it was
    // holstered: drawn, its right gun to an empty right hand, its left to an empty left hand
    if (in.activeSlot != m_lastDualDraw)
    {
        const int s = in.activeSlot;
        if (s >= 0 && s < 3 && in.dual[s])
            for (int left = 0; left < 2; ++left)
            {
                const int g = GunForSlot(s, left != 0);
                const int hand = left ? 0 : 1;
                if (g >= 0 && items[g].where == 2 && m_hand[hand].item < 0)
                {
                    items[g].where = 1;
                    items[g].hand = hand;
                    items[g].zone = -1;
                    m_hand[hand].item = g;
                }
            }
        m_lastDualDraw = in.activeSlot;
    }
    // a gun whose rounds ran out: nothing chambered (the slide locks back); rounds counted by the game: pending done
    for (int s = 0; s < 3 && s < in.weaponCount; ++s)
        for (int left = 0; left < 2; ++left)
        {
            const int g = GunForSlot(s, left != 0);
            int &last = left ? m_lastDualClip[s] : m_lastSlotClip[s];
            const int now = left ? in.dualClip[s] : in.clip[s];
            if (g >= 0)
            {
                if (last > 0 && now == 0)
                {
                    items[g].chambered = false;
                    items[g].slideLocked = items[g].magIn; // (the magazine's follower holds it back)
                }
                if (now != last)
                    items[g].pending = 0;
            }
            last = now;
        }
    const int ag = GunForSlot(in.activeSlot);
    if (ag >= 0)
    {
        if (m_lastActive == in.activeSlot && m_lastClip > 0 && in.clipAmmo == 0)
        {
            items[ag].chambered = false;
            items[ag].slideLocked = items[ag].magIn;
        }
        out.magIn = items[ag].magIn;
        out.chambered = items[ag].chambered;
    }
    m_lastActive = in.activeSlot;
    m_lastClip = in.clipAmmo;
}

void Body::SpawnSoda(const BodyInput &in, World &world, char letter)
{
    const int s = NewItem(ItemKind::Soda, letter);
    items[s].where = 3;
    // in front of the chest
    float fwd[3];
    RotateByQuat(in.head.rot, kForward, fwd);
    fwd[1] = 0.0f;
    Normalize(fwd);
    Pose p = { { in.head.pos[0] + fwd[0] * 0.45f, in.head.pos[1] - 0.35f, in.head.pos[2] + fwd[2] * 0.45f }, { 0, 0, 0, 1 } };
    world.Spawn(s, ItemKind::Soda, letter, p, kZero);
}

void Body::GiveSoda(int hand, const BodyInput &in, World &world, BodyOutput &out, char letter)
{
    if (hand < 0 || hand > 1 || m_hand[hand].item >= 0)
        hand = hand >= 0 && hand <= 1 && m_hand[1 - hand].item < 0 ? 1 - hand : -1;
    if (hand < 0)
    {
        SpawnSoda(in, world, letter);
        return;
    }
    const int s = NewItem(ItemKind::Soda, letter);
    items[s].where = 0;
    Grab(hand, s, world, out);
    // (held: with the hand's squeeze, or until it squeezes and lets go once)
    m_hand[hand].squeezing = true;
    m_hand[hand].sodaStuck = true;
    Haptic(out, hand, 0.5f);
}

bool Body::HoldingSoda() const
{
    for (const Item &it : items)
        if (it.kind == ItemKind::Soda && !it.empty && it.where != 0)
            return true;
    return false;
}

void Body::Update(const BodyInput &in, World &world, BodyOutput &out)
{
    out.events.clear();
    out.pulling.clear();
    out.haptic[0] = out.haptic[1] = 0.0f;

    // the knife, in its sheath from the start
    bool haveKnife = false;
    for (const Item &it : items)
        haveKnife = haveKnife || (it.kind == ItemKind::Knife && it.where != 0);
    if (!haveKnife)
    {
        const int k = NewItem(ItemKind::Knife, 0);
        items[k].where = 2;
        items[k].zone = ZoneKnife;
    }

    // the body's facing follows the head's, late (looking over a shoulder doesn't turn the holsters)
    float fwd[3];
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

    SyncGuns(in, world, out);

    for (int h = 0; h < 2; ++h)
    {
        HandState &hs = m_hand[h];
        const HandInput &hi = in.hand[h];
        const int o = 1 - h;
        const HandInput &oi = in.hand[o];
        if (!hi.tracked)
        {
            hs.squeezing = hs.triggering = false;
            hs.inZone = -1;
            hs.onSlide = -1;
            hs.onPin = false;
            continue;
        }
        hs.meleeCooldown = std::fmax(0.0f, hs.meleeCooldown - in.dt);

        // the gun in the other hand, and where its parts are
        const int og = oi.tracked && m_hand[o].item >= 0 && items[m_hand[o].item].kind == ItemKind::Gun ? m_hand[o].item : -1;
        // (its frame: its grip, where that is for one held by its forend; and its handedness)
        const Pose oGripV = og >= 0 ? GunGrip(in, og) : oi.grip;
        const bool oMir = og >= 0 && items[og].foreHeld ? items[og].foreMirror : o == 0;
        const GunProfile *op = og >= 0 ? &ProfileFor(in, items[og].data) : nullptr;
        float oSlide[3] = {}, oForegrip[3] = {}, oMagwell[3] = {};
        if (op)
        {
            GunPoint(oGripV, oMir, op->slide, oSlide);
            GunPoint(oGripV, oMir, op->foregrip, oForegrip);
            GunPoint(oGripV, oMir, op->magwell, oMagwell);
        }
        // an open bolt-action's bolt: back where it was left
        float oBolt[3] = { oSlide[0], oSlide[1], oSlide[2] };
        if (op && items[og].open && in.reload[items[og].data >= 0 && items[og].data < 3 ? items[og].data : 0] ==
                                        ReloadType::StripperBolt)
        {
            float back[3];
            RotateByQuat(oGripV.rot, kBack, back);
            for (int k = 0; k < 3; ++k)
                oBolt[k] += back[k] * op->slideTravel;
        }

        // which holster the hand is at (the vest's pouches and the belt's not while the hand is working the gun in
        // the other hand: along it from its grip to past its foregrip, or at its magazine well, its slide)
        bool atGun = false;
        if (op)
        {
            float farPt[3], mw[3];
            const float fl[3] = { op->foregrip[0], op->foregrip[1], op->foregrip[2] * 1.4f - 0.04f };
            GunPoint(oGripV, oMir, fl, farPt);
            GunPoint(oGripV, oMir, op->magwell, mw);
            // (the nearest point of the grip-to-far segment)
            float seg[3], rel[3];
            for (int k = 0; k < 3; ++k)
            {
                seg[k] = farPt[k] - oGripV.pos[k];
                rel[k] = hi.grip.pos[k] - oGripV.pos[k];
            }
            const float t = std::max(0.0f, std::min(1.0f, Dot(rel, seg) / std::max(1e-6f, Dot(seg, seg))));
            float nearPt[3];
            for (int k = 0; k < 3; ++k)
                nearPt[k] = oGripV.pos[k] + seg[k] * t;
            atGun = Dist(hi.grip.pos, nearPt) < 0.12f || Dist(hi.grip.pos, mw) < 0.14f || Dist(hi.grip.pos, oBolt) < 0.12f;
        }
        int at = -1;
        float best = 1.0f;
        for (int z = 0; z < ZoneCount; ++z)
        {
            if (atGun && (z == ZoneChest || z == ZoneChestLeft || z == ZoneKnife || z == ZoneBelt))
                continue;
            const float d = Dist(hi.grip.pos, zone[z]) / (cfg.zoneRadius * kZoneReach[z]);
            if (d < best)
            {
                best = d;
                at = z;
            }
        }
        if (at >= 0 && at != hs.inZone && hs.item < 0)
        {
            Push(out, BodyEventType::ZoneEnter, h, at);
            Haptic(out, h, 0.3f);
        }
        hs.inZone = at;

        // an empty hand's palm turned toward a thing in the world (telekinesis): it is highlighted; the palm's
        // facing (the grip's -x for a right hand, +x for a left), from the middle of the palm
        float point[3], palmAt[3];
        {
            const float side[3] = { h == 1 ? -1.0f : 1.0f, 0.0f, 0.0f };
            RotateByQuat(hi.grip.rot, side, point);
            for (int k = 0; k < 3; ++k)
                palmAt[k] = hi.grip.pos[k] + point[k] * 0.03f;
        }
        const int oldHover = hs.hover;
        hs.hover = -1;
        // (at a hip too: a hand reaching down for something on the floor passes the hips' pouches)
        if (hs.item < 0 && !hs.squeezing && (at < 0 || at == ZoneHipLeft || at == ZoneHipRight))
        {
            // the cone the palm must point within: the thing's own size as seen from the palm, never under the
            // configured one (a gun a hand's width away fills much of the view; one across the room, a few degrees).
            // A hand right over it holds it highlighted unless the palm faces away; the one highlighted already
            // keeps it a little longer, so it doesn't flicker between two
            const float cone = cfg.pointConeDeg * kPi / 180.0f;
            float best = 1.0f;
            for (int i = 0; i < (int)items.size(); ++i)
            {
                if (items[i].where != 3 || items[i].kind == ItemKind::Pin ||
                    (items[i].kind == ItemKind::Shell && items[i].empty))
                    continue;
                Pose p;
                if (!world.GetPose(i, p))
                    continue;
                float v[3] = { p.pos[0] - palmAt[0], p.pos[1] - palmAt[1], p.pos[2] - palmAt[2] };
                const float d = Len(v);
                if (d > cfg.pointRange)
                    continue;
                const float rad = ItemRadius(items[i].kind);
                const float c = d > 1e-3f ? Dot(v, point) / d : 1.0f;
                float score;
                if (d < rad)
                    score = c > -0.5f ? 0.5f * d / rad : 2.0f;
                else
                {
                    const float allowed = std::max(cone, atanf(rad / d)) * (i == oldHover ? 1.3f : 1.0f);
                    score = acosf(std::max(-1.0f, std::min(1.0f, c))) / allowed;
                }
                if (score < best)
                {
                    best = score;
                    hs.hover = i;
                }
            }
            if (hs.hover >= 0 && hs.hover != oldHover)
                Haptic(out, h, 0.15f);
        }

        // squeeze
        bool was = hs.squeezing;
        hs.squeezing = was ? hi.squeeze > cfg.squeezeOff : hi.squeeze > cfg.squeezeOn;
        // a bottle given to the hand (a perk bought): kept until the hand has squeezed it and let go once (bought with
        // the stick's click, the hand wasn't squeezing)
        if (hs.item >= 0 && items[hs.item].kind == ItemKind::Soda && hs.sodaStuck)
        {
            if (hi.squeeze > cfg.squeezeOn)
                hs.sodaStuck = false;
            else
            {
                hs.squeezing = true;
                was = true;
            }
        }
        if (hs.squeezing && !was && hs.item < 0 && og >= 0 && items[og].foreHeld && Dist(hi.grip.pos, oGripV.pos) < 0.11f)
        {
            // its grip taken again (the gun held by its forend in the other hand): back in this hand, the other
            // gripping its forend
            Item &g = items[og];
            g.foreHeld = false;
            g.hand = h;
            hs.item = og;
            m_hand[o].item = -1;
            m_hand[o].onSlide = -2;
            m_hand[o].hold = 1.0f;
            m_hand[o].firm = true;
            m_hand[o].onGun = true;
            m_hand[o].slideBack = 0.0f;
            Haptic(out, h, 0.5f);
        }
        else if (hs.squeezing && !was && hs.item < 0)
        {
            // 1. a part of the gun in the other hand: an unlatched break-action's barrels or revolver's cylinder,
            // its slide (or bolt, charging handle), its foregrip (or pump)
            const ReloadType ort = og >= 0 ? in.reload[items[og].data >= 0 && items[og].data < 3 ? items[og].data : 0]
                                           : ReloadType::Magazine;
            float oBarrel[3] = {};
            if (op && (ort == ReloadType::BreakAction || ort == ReloadType::Revolver))
                HingeGrabPoint(oGripV, oMir, *op, ort, items[og].hinge, oBarrel);
            if (op && items[og].open && (ort == ReloadType::BreakAction || ort == ReloadType::Revolver) &&
                Dist(hi.grip.pos, oBarrel) < cfg.foregripReach)
            {
                hs.onBarrel = og;
                Haptic(out, h, 0.3f);
            }
            else if (op && op->hasSlide && !op->pumpIsForegrip &&
                     // (nearer the foregrip than the handle, it's the foregrip the hand is going for)
                     !(Dist(hi.grip.pos, oForegrip) < cfg.foregripReach &&
                       Dist(hi.grip.pos, oForegrip) < Dist(hi.grip.pos, oBolt)) &&
                     (Dist(hi.grip.pos, oBolt) < cfg.partReach ||
                      // (a top slide also from behind it: reached for at its rear, to pinch)
                      (fabsf(op->slide[0]) < 0.02f && [&]() {
                          float B[3], r[3];
                          RotateByQuat(oGripV.rot, kBack, B);
                          for (int k = 0; k < 3; ++k)
                              r[k] = oBolt[k] + B[k] * 0.06f;
                          return Dist(hi.grip.pos, r) < cfg.partReach;
                      }())))
            {
                hs.onSlide = og;
                {
                    // a top slide: pinched at its rear when the hand comes from behind it (or its palm isn't down on
                    // it), palmed over the top when it comes from above
                    float B[3], U[3], X[3], rel[3];
                    RotateByQuat(oGripV.rot, kBack, B);
                    RotateByQuat(oGripV.rot, kUp, U);
                    const float side[3] = { h == 1 ? -1.0f : 1.0f, 0.0f, 0.0f };
                    RotateByQuat(hi.grip.rot, side, X); // (the palm's facing)
                    for (int k = 0; k < 3; ++k)
                        rel[k] = hi.grip.pos[k] - oBolt[k];
                    hs.slidePinch = fabsf(op->slide[0]) < 0.02f && (Dot(rel, B) > 0.035f || Dot(X, U) > -0.4f);
                }
                hs.slideBack = 0.0f;
                hs.slideWentBack = false;
                hs.slideStart = AlongBack(oGripV, hi.grip.pos);
                {
                    float U[3];
                    RotateByQuat(oGripV.rot, kUp, U);
                    hs.liftUp0 = Dot(hi.grip.pos, U);
                    memcpy(hs.liftRot0, hi.grip.rot, sizeof(hs.liftRot0));
                    hs.boltLift = items[og].open ? 1.0f : 0.0f;
                    hs.pullBuzz = 0.0f;
                }
                const Item &g = items[og];
                if (g.open && in.reload[g.data >= 0 && g.data < 3 ? g.data : 0] == ReloadType::StripperBolt)
                {
                    // an open bolt: grabbed where it is, all the way back
                    hs.slideBack = 1.0f;
                    hs.slideWentBack = true;
                    hs.slideStart -= op->slideTravel;
                }
            }
            else if (op && Dist(hi.grip.pos, oForegrip) < cfg.foregripReach)
            {
                hs.onSlide = op->pumpIsForegrip ? og : -2; // -2: steadying only
                hs.slideBack = 0.0f;
                hs.slideWentBack = false;
                hs.slideStart = AlongBack(oGripV, hi.grip.pos);
            }
            // 2. the pin of the grenade in the other hand
            else if (m_hand[o].item >= 0 && items[m_hand[o].item].kind == ItemKind::Grenade &&
                     items[m_hand[o].item].data != 2 && !items[m_hand[o].item].pinPulled)
            {
                float pin[3];
                PoseTransform(oGripV, in.stickGrenade ? kCord : kPin, pin);
                if (Dist(hi.grip.pos, pin) < std::max(cfg.partReach, 0.12f)) // (the ring: a generous reach)
                {
                    hs.onPin = true;
                    memcpy(hs.pinStart, hi.grip.pos, sizeof(hs.pinStart));
                    hs.pinSep0 = Dist(hi.grip.pos, oi.grip.pos);
                }
            }
            if (hs.onSlide == -1 && !hs.onPin)
            {
                // 3. a thing in reach: the highlighted one first (the palm turned to it, near enough), else the
                // nearest, things the palm faces counted nearer than those behind its back
                int nearest = -1;
                if (oldHover >= 0 && oldHover < (int)items.size() && items[oldHover].where == 3)
                {
                    Pose p;
                    if (world.GetPose(oldHover, p) && Dist(p.pos, palmAt) < cfg.reach * 1.5f)
                        nearest = oldHover;
                }
                float nd = cfg.reach;
                for (int i = 0; nearest < 0 && i < (int)items.size(); ++i)
                {
                    if (items[i].where != 3 || (items[i].kind == ItemKind::Shell && items[i].empty))
                        continue; // (spent cases are left where they fall)
                    Pose p;
                    if (!world.GetPose(i, p))
                        continue;
                    float v[3] = { p.pos[0] - palmAt[0], p.pos[1] - palmAt[1], p.pos[2] - palmAt[2] };
                    const float d = Len(v);
                    const float facing = d > 1e-3f ? Dot(v, point) / d : 1.0f;
                    // (measured to its near side: a long gun is taken by a hand over its barrel or stock too)
                    const float score = std::max(0.0f, d - 0.5f * ItemRadius(items[i].kind)) *
                                        (1.25f - 0.5f * std::max(-1.0f, std::min(1.0f, facing)));
                    if (score < nd)
                    {
                        nd = score;
                        nearest = i;
                    }
                }
                if (nearest >= 0)
                    Grab(h, nearest, world, out);
                // 4. a holster: the weapon kept there, a grenade, a magazine (or shell); at a hip, a thing the palm
                // is on (lit up) is pulled instead (5)
                else if (at >= 0 && !((at == ZoneHipLeft || at == ZoneHipRight) && oldHover >= 0 &&
                                      items[oldHover].where == 3))
                {
                    int holstered = -1;
                    for (int i = 0; i < (int)items.size(); ++i)
                        if (items[i].where == 2 && items[i].zone == at)
                            holstered = i;
                    if (holstered >= 0)
                    {
                        items[holstered].where = 1;
                        items[holstered].hand = h;
                        hs.item = holstered;
                        Haptic(out, h, 0.6f);
                    }
                    else if ((at == ZoneChest && in.grenades > 0) || (at == ZoneChestLeft && in.tacticals > 0))
                    {
                        // a lethal (data 0: its pin pulled by the other hand) or a tactical (data 1: no pin)
                        const bool tactical = at == ZoneChestLeft;
                        hs.item = NewItem(ItemKind::Grenade, tactical ? 1 : 0);
                        items[hs.item].where = 1;
                        items[hs.item].hand = h;
                        items[hs.item].pinPulled = tactical;
                        Push(out, BodyEventType::GrenadeTaken, h, tactical ? 1 : 0);
                        Haptic(out, h, 0.6f);
                    }
                    else if (at == ZoneBelt && in.mines > 0)
                    {
                        // a mine (data 2)
                        hs.item = NewItem(ItemKind::Grenade, 2);
                        items[hs.item].where = 1;
                        items[hs.item].hand = h;
                        Push(out, BodyEventType::GrenadeTaken, h, 2);
                        Haptic(out, h, 0.6f);
                    }
                    else if (at == ZoneHipLeft || at == ZoneHipRight)
                    {
                        // for the gun in the other hand (else the one in use): a magazine (cell, speedloader), or a
                        // shell (round, bolt) for one loaded a round at a time
                        const int s = og >= 0 ? items[og].data : in.activeSlot >= 0 && in.activeSlot < 3 ? in.activeSlot : 0;
                        bool shells = ReloadUsesShells(in.reload[s >= 0 && s < 3 ? s : 0]);
                        // (an open revolver with rounds still in it: a round at a time to top it up, as the game's
                        // own reload does; an empty one, a speedloader)
                        if (og >= 0 && in.reload[s >= 0 && s < 3 ? s : 0] == ReloadType::Revolver && items[og].open &&
                            Clip(in, items[og]) + items[og].pending > 0)
                            shells = true;
                        hs.item = NewItem(shells ? ItemKind::Shell : ItemKind::Magazine, s);
                        items[hs.item].where = 1;
                        items[hs.item].hand = h;
                        Haptic(out, h, 0.5f);
                    }
                }
                // 5. what it points at: pulled to the hand
                else if (oldHover >= 0 && items[oldHover].where == 3)
                {
                    Pose p;
                    if (world.GetPose(oldHover, p))
                    {
                        world.Remove(oldHover);
                        Item &it = items[oldHover];
                        it.where = 4;
                        it.hand = h;
                        it.from = p;
                        it.t = 0.0f;
                        Push(out, BodyEventType::PullStart, h, oldHover);
                        Haptic(out, h, 0.4f);
                    }
                }
            }
        }
        else if (!hs.squeezing && was)
        {
            // let go: of a slide (it springs forward: racked if it went back), a pin, a thing, a pull
            if (hs.onSlide >= 0 && hs.slideWentBack && og == hs.onSlide &&
                in.reload[items[hs.onSlide].data >= 0 && items[hs.onSlide].data < 3 ? items[hs.onSlide].data : 0] ==
                    ReloadType::StripperBolt)
            {
                // a bolt-action's bolt stays where it was let go of: open if it was still back, else closed
                Item &g = items[hs.onSlide];
                if (hs.slideBack < 0.5f && g.open)
                {
                    g.open = false;
                    g.chambered = Clip(in, g) + g.pending > 0;
                    Push(out, BodyEventType::Closed, h, g.data);
                    Push(out, BodyEventType::Rack, h, g.data);
                    Haptic(out, h, 0.7f);
                }
            }
            else if (hs.onSlide >= 0 && hs.slideWentBack && og == hs.onSlide)
            {
                Item &g = items[hs.onSlide];
                if (g.chambered)
                    Push(out, BodyEventType::RoundEjected, h, g.data);
                g.chambered = g.magIn && !g.open && Clip(in, g) + g.pending > 0;
                // (an empty magazine's follower holds it back; else it goes home)
                g.slideLocked = g.magIn && Clip(in, g) + g.pending == 0;
                // (let go of at the back it slams home; ridden forward, it's eased home)
                const float k[3] = { 0.25f + 0.75f * hs.slideBack, 0.0f, 0.0f };
                Push(out, BodyEventType::Rack, h, g.data, k);
                Haptic(out, h, 0.2f + 0.5f * k[0]);
                Haptic(out, o, 0.2f + 0.5f * k[0]);
            }
            if (hs.onBarrel >= 0 && hs.onBarrel < (int)items.size())
                items[hs.onBarrel].hingeVel *= 0.5f; // (let go: swinging on as the hand moved it, a little less)
            hs.onBarrel = -1;
            hs.lagSet = false;
            hs.onSlide = -1;
            hs.slideBack = 0.0f;
            hs.slideStopHit = false;
            hs.onPin = false;
            if (hs.item >= 0)
                Release(h, in, world, out, zone);
            for (int i = 0; i < (int)items.size(); ++i)
                if (items[i].where == 4 && items[i].hand == h)
                {
                    // a pull let go of midway: it falls from where it is
                    Item &it = items[i];
                    it.where = 3;
                    Pose pose = it.from;
                    for (int k = 0; k < 3; ++k)
                        pose.pos[k] = it.from.pos[k] + (hi.grip.pos[k] - it.from.pos[k]) * it.t;
                    world.Spawn(i, it.kind, it.data, pose, kZero);
                }
        }

        // working a slide / bolt / pump: how far back it is; back and forward again racks it
        if (hs.onSlide >= 0 && og == hs.onSlide && op)
        {
            const float travel = AlongBack(oGripV, hi.grip.pos) - hs.slideStart;
            const float before = hs.slideBack;
            const bool boltAction =
                in.reload[items[hs.onSlide].data >= 0 && items[hs.onSlide].data < 3 ? items[hs.onSlide].data : 0] ==
                ReloadType::StripperBolt;
            if (boltAction && hs.boltLift < 1.0f)
            {
                // its handle turned up first: the wrist rolled about the barrel (either way, as the hand holds it), or
                // the handle lifted; a hard pull back lifts it too (never stuck shut)
                float U[3], B[3];
                RotateByQuat(oGripV.rot, kUp, U);
                RotateByQuat(oGripV.rot, kBack, B);
                const float up = Dot(hi.grip.pos, U) - hs.liftUp0;
                const float r0i[4] = { -hs.liftRot0[0], -hs.liftRot0[1], -hs.liftRot0[2], hs.liftRot0[3] };
                float rel[4];
                QMul(hi.grip.rot, r0i, rel);
                // (the turn's part about the barrel: its axis's share along it)
                const float sn = sqrtf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]);
                const float ang = 2.0f * atan2f(sn, fabsf(rel[3]));
                const float along = sn > 1e-5f ? fabsf(rel[0] * B[0] + rel[1] * B[1] + rel[2] * B[2]) / sn : 0.0f;
                const float before = hs.boltLift;
                hs.boltLift = std::fmax(hs.boltLift, std::fmin(1.0f, std::fmax(up / 0.025f, ang * along / (40.0f * kPi / 180.0f))));
                if (travel > 0.035f)
                    hs.boltLift = 1.0f;
                if (hs.boltLift > before + 0.02f)
                    Haptic(out, h, 0.08f + 0.12f * hs.boltLift);
                if (hs.boltLift >= 1.0f && before < 1.0f)
                {
                    Haptic(out, h, 0.35f); // (up: free to come back)
                    hs.slideStart = AlongBack(oGripV, hi.grip.pos);
                }
            }
            hs.slideBack = op->slideTravel > 0.0f && (!boltAction || hs.boltLift >= 1.0f)
                               ? std::fmin(1.0f, std::fmax(0.0f, travel / op->slideTravel))
                               : 0.0f;
            // the pull felt: a mild buzz growing from the start of the pull to its end
            if (hs.slideBack > 0.02f)
            {
                hs.pullBuzz = 0.05f + 0.20f * hs.slideBack;
                Haptic(out, h, hs.pullBuzz);
            }
            // felt as it slides (the faster, the more), and its stop as hard as it's hit
            const float moved = fabsf(hs.slideBack - before);
            if (moved > 0.01f)
            {
                Haptic(out, h, std::fmin(0.35f, 0.04f + moved * 3.0f));
                Haptic(out, o, std::fmin(0.2f, moved * 2.0f));
            }
            if (hs.slideBack >= 0.98f && !hs.slideStopHit)
            {
                hs.slideStopHit = true;
                const float dt = std::max(0.004f, std::min(0.05f, in.dt));
                const float k[3] = { std::fmin(1.0f, moved / dt * op->slideTravel / 1.2f + 0.2f), 0.0f, 0.0f };
                Push(out, BodyEventType::SlideBack, h, items[hs.onSlide].data, k);
                Haptic(out, h, 0.25f + 0.6f * k[0]);
                Haptic(out, o, 0.15f + 0.4f * k[0]);
            }
            else if (hs.slideBack < 0.8f)
                hs.slideStopHit = false;
            const bool stripper =
                in.reload[items[hs.onSlide].data >= 0 && items[hs.onSlide].data < 3 ? items[hs.onSlide].data : 0] ==
                ReloadType::StripperBolt;
            if (hs.slideBack > 0.85f && !hs.slideWentBack)
            {
                hs.slideWentBack = true;
                Haptic(out, h, 0.3f);
                Item &g = items[hs.onSlide];
                if (stripper && !g.open)
                {
                    // the bolt drawn back: the case (or the round) out, open for a clip
                    if (g.chambered)
                        Push(out, BodyEventType::RoundEjected, h, g.data);
                    g.chambered = false;
                    g.open = true;
                    Push(out, BodyEventType::Opened, h, g.data);
                }
            }
            if (stripper && hs.slideWentBack && hs.slideBack < 0.2f)
            {
                // pushed home: a round chambered
                Item &g = items[hs.onSlide];
                g.open = false;
                g.chambered = Clip(in, g) + g.pending > 0;
                Push(out, BodyEventType::Closed, h, g.data);
                Push(out, BodyEventType::Rack, h, g.data);
                Haptic(out, h, 0.7f);
                Haptic(out, o, 0.4f);
                hs.slideWentBack = false;
            }
            else if (hs.slideWentBack && hs.slideBack < 0.2f)
            {
                Item &g = items[hs.onSlide];
                if (g.chambered)
                    Push(out, BodyEventType::RoundEjected, h, g.data);
                g.chambered = g.magIn && !g.open && Clip(in, g) + g.pending > 0;
                Push(out, BodyEventType::Rack, h, g.data);
                Haptic(out, h, 0.7f);
                hs.slideWentBack = false;
            }
        }
        else if (hs.onSlide >= 0 && og != hs.onSlide)
            hs.onSlide = -1; // the gun left the other hand

        // pulling a pin (the pin comes away in this hand)
        if (hs.onPin)
        {
            const int gi = m_hand[o].item;
            if (gi < 0 || items[gi].kind != ItemKind::Grenade)
                hs.onPin = false;
            else if (Dist(hi.grip.pos, in.hand[o].grip.pos) - hs.pinSep0 <= 0.05f)
            {
                // the pin drawn out (the hands apart: however both move): felt in both, harder as it comes (it lets go
                // 5 cm out)
                const float f = std::max(0.0f, Dist(hi.grip.pos, in.hand[o].grip.pos) - hs.pinSep0) / 0.05f;
                Haptic(out, h, 0.1f + 0.35f * f);
                Haptic(out, o, 0.05f + 0.2f * f);
            }
            else
            {
                items[gi].pinPulled = true;
                hs.onPin = false;
                hs.item = NewItem(ItemKind::Pin, 0);
                items[hs.item].where = 1;
                items[hs.item].hand = h;
                Push(out, BodyEventType::PinPulled, h, gi);
                Haptic(out, h, 0.8f);
                Haptic(out, o, 0.3f);
            }
        }

        // the other hand's gun's barrels / cylinder held: swung on their hinge where the hand takes them
        if (hs.onBarrel >= 0 && (hs.onBarrel != og || !items[og].open))
            hs.onBarrel = -1;
        if (hs.onBarrel >= 0 && op)
        {
            Item &g = items[og];
            const ReloadType grt = in.reload[g.data >= 0 && g.data < 3 ? g.data : 0];
            const float a = HingeAngleAt(oGripV, oMir, *op, grt, hi.grip.pos);
            const float dt = std::max(0.004f, std::min(0.05f, in.dt));
            g.hingeVel = (a - g.hinge) / dt;
            g.hinge = a;
        }

        // the trigger, the buttons, and what the held thing does
        const bool twas = hs.triggering;
        hs.triggering = twas ? hi.trigger > cfg.triggerOff : hi.trigger > cfg.triggerOn;
        if (hs.item >= 0)
        {
            Item &it = items[hs.item];
            if (it.kind == ItemKind::Gun)
            {
                const int slot = it.data >= 0 && it.data < 3 ? it.data : 0;
                const GunProfile &gp = ProfileFor(in, slot);
                const ReloadType rt = in.reload[slot];
                const int rounds = Clip(in, it) + it.pending;
                // a break-action has no magazine and nothing to rack: closed with rounds in, it's ready; a revolver's
                // cylinder turns itself
                if (rt == ReloadType::BreakAction)
                {
                    it.magIn = true;
                    it.chambered = !it.open && rounds > 0;
                }
                else if (rt == ReloadType::Revolver)
                    it.chambered = !it.open && it.magIn && rounds > 0;
                const bool magFed = rt == ReloadType::Magazine || rt == ReloadType::MagazineBolt;
                if (hs.triggering && !twas && !it.foreHeld) // (held by its forend: no finger on its trigger)
                {
                    // any gun in either hand fires (the game's weapon in use as usual, any other through the server);
                    // a magazine gun fires the round in its chamber with its magazine out too
                    if (it.chambered && (it.magIn || magFed) && !it.open && rounds > 0)
                    {
                        BodyEvent e = { BodyEventType::Fire, h, slot, { 0, 0, 0 }, it.dwLeft };
                        out.events.push_back(e);
                        hs.firing = true;
                        // worked by hand after every shot: the bolt, the pump; a single-shot weapon's next round
                        if (rt == ReloadType::MagazineBolt || rt == ReloadType::TubePump || rt == ReloadType::SingleRound ||
                            rt == ReloadType::StripperBolt)
                            it.chambered = false;
                        // the next round comes from the magazine: none without one (the slide locks back)
                        else if (rt == ReloadType::Magazine && !it.magIn)
                            it.chambered = false;
                        // the Garand's last round: the clip pings out, the bolt stays open
                        if (rt == ReloadType::EnBloc && rounds <= 1)
                        {
                            it.magIn = false;
                            it.open = true;
                            it.chambered = false;
                            const int clipItem = NewItem(ItemKind::Magazine, slot);
                            items[clipItem].where = 3;
                            items[clipItem].empty = true;
                            Pose cp = hi.grip;
                            GunPoint(hi.grip, h == 0, gp.slide, cp.pos);
                            const float up[3] = { hi.vel[0] * 0.5f, hi.vel[1] + 2.5f, hi.vel[2] * 0.5f };
                            world.Spawn(clipItem, ItemKind::Magazine, slot, cp, up);
                            BodyEvent pe = { BodyEventType::MagEject, h, slot, { 0, 0, 0 }, it.dwLeft };
                            out.events.push_back(pe);
                        }
                    }
                    else
                    {
                        BodyEvent e = { BodyEventType::DryFire, h, slot, { 0, 0, 0 }, it.dwLeft };
                        out.events.push_back(e);
                        Haptic(out, h, 0.2f);
                    }
                }
                else if (!hs.triggering && twas && hs.firing)
                {
                    BodyEvent e = { BodyEventType::FireRelease, h, slot, { 0, 0, 0 }, it.dwLeft };
                    out.events.push_back(e);
                    hs.firing = false;
                }
                // B / Y: the magazine drops out and falls (guns loaded a round at a time have none)
                const bool hasMag = rt == ReloadType::Magazine || rt == ReloadType::MagazineBolt || rt == ReloadType::Cell ||
                                    rt == ReloadType::EnBloc;
                if (hi.buttonB && !hs.bWas && it.magIn && hasMag)
                {
                    it.magIn = false;
                    if (rt == ReloadType::EnBloc)
                    {
                        // the clip latch: a part-spent clip out, the bolt held open
                        it.open = true;
                        it.chambered = false;
                    }
                    const int mag = NewItem(ItemKind::Magazine, slot);
                    items[mag].where = 3;
                    Pose mp = hi.grip;
                    GunPoint(hi.grip, h == 0, gp.magwell, mp.pos);
                    const float down[3] = { hi.vel[0], hi.vel[1] - 0.8f, hi.vel[2] };
                    world.Spawn(mag, ItemKind::Magazine, slot, mp, down);
                    BodyEvent e = { BodyEventType::MagEject, h, slot, { 0, 0, 0 }, it.dwLeft };
                    out.events.push_back(e);
                    Haptic(out, h, 0.4f);
                }
                // B / Y held (0.4 s) with Speed Cola: the whole reload done for the hand (the game's own, animated);
                // the gun as it is after one (a magazine in, a round chambered, the slide home, the barrels or
                // cylinder shut). A tap still only lets the magazine go (a hand reload)
                const float bWas = hs.bHeld;
                hs.bHeld = hi.buttonB ? hs.bHeld + std::max(0.004f, std::min(0.05f, in.dt)) : 0.0f;
                if (in.autoReload && hs.bHeld >= 0.4f && bWas < 0.4f && !it.dwLeft && rounds < in.clipSize[slot])
                {
                    it.magIn = true;
                    it.chambered = true;
                    it.slideLocked = false;
                    it.open = false;
                    it.closing = false;
                    it.hinge = 0.0f;
                    it.hingeVel = 0.0f;
                    it.casesOut = false;
                    it.pending = 0;
                    BodyEvent e = { BodyEventType::AutoReload, h, slot, { 0, 0, 0 }, false };
                    out.events.push_back(e);
                    Haptic(out, h, 0.3f);
                }
                // A / X with the slide locked back on a loaded magazine: the slide release (it runs forward and
                // chambers a round)
                bool released = false;
                if (hi.buttonA && !hs.aWas && magFed && rt == ReloadType::Magazine && it.slideLocked && it.magIn &&
                    !it.open && rounds > 0 && m_hand[o].onSlide != hs.item)
                {
                    it.chambered = true;
                    it.slideLocked = false;
                    released = true;
                    BodyEvent e = { BodyEventType::Rack, h, slot, { 1.0f, 0, 0 }, it.dwLeft };
                    out.events.push_back(e);
                    Haptic(out, h, 0.7f);
                }
                // A / X: a break-action or a revolver opens (its spent cases fall out) and closes
                if (!released && hi.buttonA && !hs.aWas && !it.dwLeft && in.hasAlt[slot] && rt != ReloadType::BreakAction &&
                    rt != ReloadType::Revolver)
                {
                    BodyEvent e = { BodyEventType::AltMode, h, slot, { 0, 0, 0 }, false };
                    out.events.push_back(e);
                    Haptic(out, h, 0.3f);
                }
                // a break-action's barrels / a revolver's cylinder: A / X lets the latch go (they swing free on
                // the hinge, with gravity and with the hand's moves: a flick up shuts the barrels, a quick roll or
                // a flick the cylinder; the other hand can swing them too), A / X again pushes them shut; shut, they
                // latch
                if (rt == ReloadType::BreakAction || rt == ReloadType::Revolver)
                    SwingHinge(in, h, it, slot, rt, world, out);
            }
            else if (it.kind == ItemKind::Grenade && it.data == 0 && it.pinPulled && !it.cooking && hi.buttonA &&
                     !hs.aWas)
            {
                // A / X with its pin out: the lever let go (it flies off), the fuse burning in the hand: cooked
                it.cooking = true;
                Push(out, BodyEventType::GrenadeCook, h, hs.item);
                Haptic(out, h, 0.5f);
            }
            else if (it.kind == ItemKind::Grenade && it.data != 2 && hs.triggering && !twas && !it.pinPulled)
            {
                // the pin pulled with the holding hand's trigger (one-handed): it falls
                it.pinPulled = true;
                const int pin = NewItem(ItemKind::Pin, 0);
                items[pin].where = 3;
                Pose pose = { { 0, 0, 0 }, { 0, 0, 0, 1 } };
                PoseTransform(hi.grip, kPin, pose.pos);
                const float up[3] = { 0.0f, 0.5f, 0.0f };
                world.Spawn(pin, ItemKind::Pin, 0, pose, up);
                Push(out, BodyEventType::PinPulled, h, hs.item);
                Haptic(out, h, 0.8f);
            }
            else if ((it.kind == ItemKind::Magazine || it.kind == ItemKind::Shell) && op && !it.empty &&
                     [&]() {
                         const ReloadType grt = in.reload[items[og].data >= 0 && items[og].data < 3 ? items[og].data : 0];
                         const float *to = TopLoaded(grt) ? oSlide : oMagwell;
                         // (the hand, or what it holds where it goes in: a round's or a clip's tip at the fingertips, a
                         // box magazine's top standing out of the fist)
                         float local[3] = { 0.0f, 0.03f, -0.075f };
                         if (it.kind == ItemKind::Magazine && !TopLoaded(grt) && grt != ReloadType::Revolver)
                         {
                             local[1] = 0.075f;
                             local[2] = -0.02f;
                         }
                         float tip[3];
                         PoseTransform(hi.grip, local, tip);
                         return std::min(Dist(hi.grip.pos, to), Dist(tip, to)) < cfg.partReach;
                     }())
            {
                // into the gun in the other hand, as its kind of reload takes it
                Item &g = items[og];
                const int gs = g.data >= 0 && g.data < 3 ? g.data : 0;
                const ReloadType rt = in.reload[gs];
                const int rounds = Clip(in, g) + g.pending;
                bool in_ = false;
                BodyEventType ev = BodyEventType::MagInsert;
                // a magazine (a cell) goes in only lined up with the well (its top along the gun's up, within 45
                // degrees), seated as hard as it's pushed up into it
                float mu[3], gu[3];
                RotateByQuat(hi.grip.rot, kUp, mu);
                RotateByQuat(oGripV.rot, kUp, gu);
                const bool lined = Dot(mu, gu) > 0.707f;
                const float push = (hi.vel[0] - oi.vel[0]) * gu[0] + (hi.vel[1] - oi.vel[1]) * gu[1] +
                                   (hi.vel[2] - oi.vel[2]) * gu[2];
                float seat = std::max(0.3f, std::min(1.0f, 0.3f + push / 1.2f));
                if (it.kind == ItemKind::Magazine && !g.magIn && lined &&
                    (rt == ReloadType::Magazine || rt == ReloadType::MagazineBolt || rt == ReloadType::Cell))
                {
                    g.magIn = true;
                    if (rt == ReloadType::Cell)
                        g.chambered = true; // nothing to rack
                    in_ = true;
                }
                else if (it.kind == ItemKind::Magazine && rt == ReloadType::EnBloc && !g.magIn)
                {
                    g.magIn = true; // the bolt closes on it
                    g.open = false;
                    g.chambered = true;
                    in_ = true;
                }
                else if (rt == ReloadType::StripperBolt && g.open && rounds < in.clipSize[gs])
                {
                    // a stripper clip (five) or a round, in through the open bolt
                    const int n = it.kind == ItemKind::Magazine ? std::min(5, in.clipSize[gs] - rounds) : 1;
                    g.pending += n;
                    ev = it.kind == ItemKind::Magazine ? BodyEventType::MagInsert : BodyEventType::ShellInsert;
                    in_ = true;
                }
                else if (it.kind == ItemKind::Magazine && rt == ReloadType::Revolver && g.open && !g.magIn &&
                         g.hinge > 0.7f * HingeMax(rt))
                {
                    g.magIn = true; // the speedloader: closing the cylinder chambers it
                    in_ = true;
                }
                else if (it.kind == ItemKind::Shell && rt == ReloadType::Revolver && g.open &&
                         g.hinge > 0.7f * HingeMax(rt) && rounds < in.clipSize[gs])
                {
                    // a round into the cylinder's next empty chamber
                    ev = BodyEventType::ShellInsert;
                    ++g.pending;
                    g.magIn = true;
                    in_ = true;
                }
                else if (it.kind == ItemKind::Shell && rounds < in.clipSize[gs] &&
                         ((rt == ReloadType::TubePump || rt == ReloadType::TubeAuto) ||
                          (rt == ReloadType::BreakAction && g.open && g.hinge > 0.6f * HingeMax(rt)) || (rt == ReloadType::SingleRound && !g.chambered)))
                {
                    ev = BodyEventType::ShellInsert;
                    ++g.pending;
                    if (rt == ReloadType::TubeAuto || rt == ReloadType::SingleRound)
                        g.chambered = true; // it chambers itself / the round is in the breech
                    in_ = true;
                }
                if (in_)
                {
                    it.where = 0;
                    hs.item = -1;
                    if (ev == BodyEventType::ShellInsert)
                        seat = 0.6f;
                    BodyEvent e = { ev, h, gs, { seat, 0, 0 }, g.dwLeft };
                    out.events.push_back(e);
                    Haptic(out, h, 0.3f + 0.6f * seat);
                    Haptic(out, o, 0.2f + 0.5f * seat);
                }
            }
            else if (it.kind == ItemKind::Soda && !it.empty)
            {
                // tipped at the mouth
                float mouth[3], top[3], up[3];
                const float kMouth[3] = { 0.0f, -0.09f, -0.07f }, kTop[3] = { 0.0f, 0.10f, 0.0f };
                PoseTransform(in.head, kMouth, mouth);
                PoseTransform(hi.grip, kTop, top);
                RotateByQuat(hi.grip.rot, kUp, up);
                if (Dist(top, mouth) < 0.10f && up[1] < 0.5f)
                {
                    hs.drinkTime += std::max(0.004f, std::min(0.05f, in.dt));
                    if (hs.drinkTime >= cfg.drinkTime)
                    {
                        it.empty = true;
                        hs.drinkTime = 0.0f;
                        Push(out, BodyEventType::SodaDrunk, h, it.data);
                        Haptic(out, h, 0.6f);
                    }
                }
                else
                    hs.drinkTime = 0.0f;
            }
        }
        hs.bWas = hi.buttonB;
        hs.aWas = hi.buttonA;
        memcpy(hs.prevVel, hi.vel, sizeof(hs.prevVel));
        hs.prevGrip = hi.grip;
        memcpy(hs.velHist[hs.velAt], hi.vel, sizeof(hs.velHist[0]));
        hs.velAt = (hs.velAt + 1) % 6;

        // a swing of an empty hand: melee (not working anything, not at a holster; a swing holding something is a toss);
        // with the knife in hand, a quicker slash or stab
        const bool knife = hs.item >= 0 && items[hs.item].kind == ItemKind::Knife;
        if ((knife || (hs.item < 0 && hs.onSlide == -1 && !hs.onPin && at < 0 && was == hs.squeezing)) &&
            hs.meleeCooldown <= 0.0f && Len(hi.vel) > (knife ? cfg.knifeSpeed : cfg.meleeSpeed))
        {
            hs.meleeCooldown = 0.6f;
            Push(out, BodyEventType::Melee, h, 0, hi.vel);
            Haptic(out, h, 1.0f);
        }
    }

    // the game's weapon in use: the right hand's gun (or the only one held); a dual-wield left gun's weapon is its right
    m_selectCooldown = std::fmax(0.0f, m_selectCooldown - in.dt);
    {
        int want = -1;
        for (int h = 1; h >= 0 && want < 0; --h)
            if (m_hand[h].item >= 0 && items[m_hand[h].item].kind == ItemKind::Gun)
                want = items[m_hand[h].item].data;
        if (want >= 0 && want != in.activeSlot && m_selectCooldown <= 0.0f)
        {
            Push(out, BodyEventType::SelectSlot, 1, want);
            m_selectCooldown = 1.0f; // the game's switch takes a moment
        }
    }

    // things flying to a hand
    for (int i = 0; i < (int)items.size(); ++i)
    {
        Item &it = items[i];
        if (it.where != 4)
            continue;
        const int h = it.hand;
        const HandInput &hi = in.hand[h];
        it.t = std::fmin(1.0f, it.t + in.dt / cfg.pullTime);
        if (it.t >= 1.0f && m_hand[h].item < 0)
        {
            it.where = 1;
            m_hand[h].item = i;
            Push(out, BodyEventType::ItemGrabbed, h, i);
            Haptic(out, h, 0.6f);
            continue;
        }
        PulledItem p = { i, it.kind, it.data, it.from };
        const float d = Dist(it.from.pos, hi.grip.pos);
        for (int k = 0; k < 3; ++k)
            p.pose.pos[k] = it.from.pos[k] + (hi.grip.pos[k] - it.from.pos[k]) * it.t;
        p.pose.pos[1] += sinf(it.t * kPi) * 0.15f * d; // an arc
        out.pulling.push_back(p);
    }

    // the other hand easing onto a held gun's foregrip (no button: a soft hold; squeezing there: a firm one)
    for (int h = 0; h < 2; ++h)
    {
        const int o = 1 - h;
        HandState &os = m_hand[o];
        float target = 0.0f;
        bool firm = false;
        const HandState &hs = m_hand[h];
        if (hs.item >= 0 && items[hs.item].kind == ItemKind::Gun && !items[hs.item].foreHeld && in.hand[h].tracked &&
            in.hand[o].tracked && os.item < 0 && !os.onPin && (os.onSlide == -1 || os.onSlide == -2))
        {
            const Item &it = items[hs.item];
            const GunProfile &gp = ProfileFor(in, it.data >= 0 && it.data < 3 ? it.data : 0);
            float fg[3];
            if (-gp.foregrip[2] > 0.10f)
            {
                // (a long gun: held anywhere along its handguard)
                HandguardPoint(in.hand[h].grip, h == 0, gp, in.hand[o].grip.pos, os.guardAt);
                GunPoint(in.hand[h].grip, h == 0, os.guardAt, fg);
            }
            else
            {
                memcpy(os.guardAt, gp.foregrip, sizeof(os.guardAt));
                GunPoint(in.hand[h].grip, h == 0, gp.foregrip, fg);
            }
            const float d = Dist(in.hand[o].grip.pos, fg);
            target = SmoothStep(cfg.holdReach, cfg.holdSnap, d);
            firm = os.onSlide == -2;
            if (firm)
                target = 1.0f;
            // once on it the hand stays on through the gun's swings (the two real hands drift apart as it moves,
            // nothing joining them): let go only once well away from it, further still while squeezing it
            if (target > 0.95f)
                os.onGun = true;
            else if (os.onGun && d < cfg.holdReach * (firm ? 2.5f : 1.75f))
                target = 1.0f;
            else
                os.onGun = false;
        }
        if (os.item >= 0 || !in.hand[o].tracked)
            target = 0.0f;
        if (target == 0.0f)
            os.onGun = false; // (nothing to hold: no gun in the other hand, this one full or lost)
        os.hold += (target - os.hold) * std::fmin(1.0f, cfg.holdRate * in.dt);
        if (os.hold < 0.005f && target == 0.0f)
            os.hold = 0.0f;
        os.firm = firm && os.hold > 0.0f;
    }
    Shots(in, out);
    // a held gun's handedness (one held by its forend keeps that of the hand that had its grip)
    auto GMir = [&](int hh) {
        const int gi = m_hand[hh].item;
        return gi >= 0 && items[gi].foreHeld ? items[gi].foreMirror : hh == 0;
    };

    // what the holsters hold
    out.holstered.clear();
    for (const Item &it : items)
        if (it.kind == ItemKind::Gun && it.where == 2 && it.zone >= 0)
            out.holstered.push_back({ it.data, it.zone, it.dwLeft });
    // what the hands show
    out.gunHandForActive = -1;
    for (int h = 0; h < 2; ++h)
    {
        HandView &v = out.hands[h];
        const HandState &hs = m_hand[h];
        v = HandView{};
        v.hover = hs.hover;
        v.item = hs.item;
        v.pose = in.hand[h].grip;
        if (hs.item < 0)
            continue;
        const Item &it = items[hs.item];
        v.kind = it.kind;
        v.data = it.kind == ItemKind::Soda && it.empty ? 0 : it.data;
        v.pinPulled = it.pinPulled;
        v.drink = m_hand[h].drinkTime;
        v.cooking = it.cooking;
        v.dwLeft = it.dwLeft;
        v.open = it.open;
        v.casesOut = it.casesOut;
        if (it.kind == ItemKind::Gun)
        {
            const ReloadType vrt = in.reload[it.data >= 0 && it.data < 3 ? it.data : 0];
            if (vrt == ReloadType::BreakAction || vrt == ReloadType::Revolver)
                v.hinge = std::max(0.0f, std::min(1.0f, it.hinge / HingeMax(vrt)));
        }
        v.chambered = it.chambered;
        v.magIn = it.magIn;
        v.slideLocked = it.slideLocked;
        if (it.kind != ItemKind::Gun)
            continue;
        if (it.data == in.activeSlot && !it.dwLeft)
            out.gunHandForActive = h;
        if (it.foreHeld)
        {
            // held by its forend: the gun where its grip is, the hand where it is (on the forend)
            v.handPose = in.hand[h].grip;
            v.pose = GunGrip(in, hs.item);
            v.foreHeld = true;
            const HandState &fo = m_hand[1 - h];
            if (fo.onSlide == hs.item && in.hand[1 - h].tracked)
            {
                v.slideBack = fo.slideBack;
                v.boltLift = fo.boltLift;
            }
            continue;
        }
        const int o = 1 - h;
        const HandState &os = m_hand[o];
        if (os.onSlide != -1 && in.hand[o].tracked)
        {
            if (os.onSlide == hs.item)
            {
                v.slideBack = os.slideBack;
                v.boltLift = os.boltLift;
            }
            const GunProfile &gp = ProfileFor(in, it.data >= 0 && it.data < 3 ? it.data : 0);
            // (a long gun: its foregrip well ahead of the grip; a pistol's other hand only cups the grip, steadying
            // it without turning it)
            if ((os.onSlide == -2 || gp.pumpIsForegrip) && -gp.foregrip[2] > 0.10f)
            {
                // two-handed: pointed from the gun hand to the other
                const Pose &g = in.hand[h].grip, &f = in.hand[o].grip;
                float z[3] = { g.pos[0] - f.pos[0], g.pos[1] - f.pos[1], g.pos[2] - f.pos[2] };
                Normalize(z);
                float up[3], x[3], y[3];
                RotateByQuat(g.rot, kUp, up);
                Cross(up, z, x);
                Normalize(x);
                Cross(z, x, y);
                QuatFromAxes(x, y, z, v.pose.rot);
                v.twoHanded = true;
            }
        }
        if (!v.twoHanded && os.hold > 0.0f && os.item < 0 && in.hand[o].tracked &&
            -ProfileFor(in, it.data).foregrip[2] > 0.10f)
        {
            // a soft hold: the gun half turned towards the line from its grip to the other hand
            const Pose &g = in.hand[h].grip, &f = in.hand[o].grip;
            float z[3] = { g.pos[0] - f.pos[0], g.pos[1] - f.pos[1], g.pos[2] - f.pos[2] };
            if (Len(z) > 0.05f)
            {
                Normalize(z);
                float up[3], x[3], y[3], two[4];
                RotateByQuat(g.rot, kUp, up);
                Cross(up, z, x);
                Normalize(x);
                Cross(z, x, y);
                QuatFromAxes(x, y, z, two);
                float blended[4];
                QNlerp(g.rot, two, 0.5f * os.hold, blended);
                memcpy(v.pose.rot, blended, sizeof(blended));
            }
        }
        // its weight: held in one hand, a heavy gun's muzzle lags the wrist's quick turns (an MG most, a pistol
        // not at all); the other hand on it steadies it (fully, two-handed)
        {
            static const float kLag[(int)GunType::Count] = {
                0.0f,   // pistol
                0.025f, // smg
                0.04f,  // rifle
                0.08f,  // mg
                0.04f,  // pump shotgun
                0.045f, // auto shotgun
                0.04f,  // bolt sniper
                0.07f,  // launcher
                0.03f,  // wonder
                0.0f,   // revolver
                0.035f, // break shotgun
            };
            HandState &ms = m_hand[h];
            const int gt = (int)in.gunType[it.data >= 0 && it.data < 3 ? it.data : 0];
            float tau = (gt >= 0 && gt < (int)GunType::Count ? kLag[gt] : 0.0f) * cfg.gunWeight;
            tau *= 1.0f - std::min(1.0f, os.item < 0 ? os.hold : 0.0f);
            if (v.twoHanded || tau <= 0.0f || !ms.lagSet)
            {
                memcpy(ms.lag, v.pose.rot, sizeof(ms.lag));
                ms.lagSet = true;
            }
            else
            {
                const float a = 1.0f - expf(-std::max(0.0f, in.dt) / tau);
                float q[4];
                QNlerp(ms.lag, v.pose.rot, a, q);
                memcpy(ms.lag, q, sizeof(q));
                memcpy(v.pose.rot, q, sizeof(q));
            }
        }
        v.hold = os.item < 0 ? os.hold : 0.0f;
        v.firmHold = os.firm;
        // the kick: the muzzle up about the gun's own right, the gun back along its barrel
        if (hs.climb != 0.0f || hs.back != 0.0f)
        {
            const float qx[4] = { sinf(hs.climb * 0.5f), 0.0f, 0.0f, cosf(hs.climb * 0.5f) };
            float r[4], back[3];
            QMul(v.pose.rot, qx, r);
            memcpy(v.pose.rot, r, sizeof(r));
            RotateByQuat(v.pose.rot, kBack, back);
            for (int k = 0; k < 3; ++k)
                v.pose.pos[k] += back[k] * hs.back;
        }
        v.cycle = hs.cycleT < kCycleTime ? sinf(kPi * hs.cycleT / kCycleTime) : 0.0f;
    }
    // the empty hand working a slide or bolt: drawn on it, where it is (back as far as it's pulled), the hand turned as
    // the gun is, gripping it (a fist: it's squeezing)
    for (int h = 0; h < 2; ++h)
    {
        const int o = 1 - h;
        HandView &gv = out.hands[h], &ov = out.hands[o];
        if (gv.item < 0 || gv.kind != ItemKind::Gun || ov.item >= 0 || m_hand[o].onSlide != m_hand[h].item ||
            m_hand[o].onSlide < 0 || !in.hand[o].tracked)
            continue;
        const GunProfile &gp = ProfileFor(in, gv.data >= 0 && gv.data < 3 ? gv.data : 0);
        float sp[3], back[3];
        GunPoint(gv.pose, GMir(h), gp.slide, sp);
        RotateByQuat(gv.pose.rot, kBack, back);
        const float travel = m_hand[o].slideBack * gp.slideTravel;
        float at[3];
        for (int k = 0; k < 3; ++k)
            at[k] = sp[k] + back[k] * travel;
        if (m_hand[o].slidePinch)
        {
            // pinched at its rear: the hand behind the slide, pointing along the gun at the muzzle, its palm to the
            // gun's side (thumb on one side of the slide, the bent index finger on the other)
            float U[3], R[3], X[3], Y[3], Z[3];
            RotateByQuat(gv.pose.rot, kUp, U);
            Cross(U, back, R);
            const float s = o == 0 ? 1.0f : -1.0f; // (the left hand's palm faces right: +x is its palm)
            for (int k = 0; k < 3; ++k)
            {
                Z[k] = back[k];
                X[k] = R[k] * s * (o == 0 ? 1.0f : -1.0f);
            }
            Cross(Z, X, Y);
            Normalize(Y);
            Cross(X, Y, Z);
            QuatFromAxes(X, Y, Z, ov.pose.rot);
            for (int k = 0; k < 3; ++k)
                ov.pose.pos[k] = at[k] + back[k] * 0.065f - U[k] * 0.015f;
            ov.slidePinch = true;
        }
        else
            PartGrip(gv.pose, GMir(h), o == 0, gp.slide[0], at, ov.pose);
        ov.onSlide = true;
    }
    // the empty hand swinging the other hand's gun's barrels / cylinder: on them, where they are on the hinge
    for (int h = 0; h < 2; ++h)
    {
        const int o = 1 - h;
        HandView &gv = out.hands[h], &ov = out.hands[o];
        if (gv.item < 0 || gv.kind != ItemKind::Gun || ov.item >= 0 || m_hand[o].onBarrel != m_hand[h].item ||
            !in.hand[o].tracked)
            continue;
        const int gs = gv.data >= 0 && gv.data < 3 ? gv.data : 0;
        const ReloadType rt = in.reload[gs];
        const GunProfile &gp = ProfileFor(in, gs);
        float at[3];
        HingeGrabPoint(gv.pose, GMir(h), gp, rt, items[m_hand[h].item].hinge, at);
        // (a break-action's barrels held from below, a cylinder from its side)
        PartGrip(gv.pose, GMir(h), o == 0, rt == ReloadType::Revolver ? -0.05f : 0.0f, at, ov.pose,
                 rt == ReloadType::BreakAction);
        ov.onBarrel = true;
        ov.onSlide = true; // (drawn on the gun, not pushed off it)
    }
    // the empty hand against the other hand's gun: it can't pass through it (drawn pushed out to its surface), but
    // where it holds it (on the foregrip, on the slide)
    for (int h = 0; h < 2; ++h)
    {
        const int o = 1 - h;
        HandView &gv = out.hands[h], &ov = out.hands[o];
        // (a hand bringing a magazine or a round to it too: kept outside it, but where it goes in, at the magazine well
        // or the loading port)
        const bool loading = ov.item >= 0 && (ov.kind == ItemKind::Magazine || ov.kind == ItemKind::Shell);
        if (gv.item < 0 || gv.kind != ItemKind::Gun || (ov.item >= 0 && !loading) || ov.onSlide ||
            m_hand[o].hold > 0.05f || !in.hand[o].tracked)
            continue;
        const GunProfile &gp = ProfileFor(in, gv.data >= 0 && gv.data < 3 ? gv.data : 0);
        if (loading)
        {
            const ReloadType grt = in.reload[gv.data >= 0 && gv.data < 3 ? gv.data : 0];
            float to[3];
            GunPoint(gv.pose, GMir(h), TopLoaded(grt) ? gp.slide : gp.magwell, to);
            if (Dist(ov.pose.pos, to) < cfg.partReach + 0.05f || grt == ReloadType::BreakAction ||
                grt == ReloadType::Revolver)
                continue; // (going in; an open breech or cylinder is loaded from right against it)
        }
        // the gun as a capsule: from behind its grip to its muzzle (its foregrip's reach and more), 4 cm thick
        const float len = std::max(0.18f, -gp.foregrip[2] + 0.20f);
        float fwd[3], up[3], a[3], b[3];
        RotateByQuat(gv.pose.rot, kBack, fwd);
        RotateByQuat(gv.pose.rot, kUp, up);
        for (int k = 0; k < 3; ++k)
        {
            fwd[k] = -fwd[k];
            a[k] = gv.pose.pos[k] - fwd[k] * 0.06f + up[k] * 0.05f;
            b[k] = gv.pose.pos[k] + fwd[k] * len + up[k] * 0.05f;
        }
        float ab[3], ap[3];
        for (int k = 0; k < 3; ++k)
        {
            ab[k] = b[k] - a[k];
            ap[k] = ov.pose.pos[k] - a[k];
        }
        const float t = std::fmax(0.0f, std::fmin(1.0f, Dot(ap, ab) / std::fmax(1e-6f, Dot(ab, ab))));
        float n[3];
        for (int k = 0; k < 3; ++k)
            n[k] = ov.pose.pos[k] - (a[k] + ab[k] * t);
        const float d = Len(n), r = 0.045f;
        if (d < r && d > 1e-4f)
            for (int k = 0; k < 3; ++k)
                ov.pose.pos[k] += n[k] / d * (r - d);
    }
    // the empty hand on a gun: drawn eased onto its foregrip (as the gun is drawn, kick and all), the back of the hand
    // turned out and down under the handguard
    for (int h = 0; h < 2; ++h)
    {
        const int o = 1 - h;
        HandView &gv = out.hands[h], &ov = out.hands[o];
        if (gv.item < 0 || gv.kind != ItemKind::Gun || ov.item >= 0 || m_hand[o].hold <= 0.0f)
            continue;
        const GunProfile &gp = ProfileFor(in, gv.data >= 0 && gv.data < 3 ? gv.data : 0);
        float fg[3];
        // (where along a long gun's handguard it holds it; a pistol's grip, cupped)
        GunPoint(gv.pose, GMir(h), -gp.foregrip[2] > 0.10f ? m_hand[o].guardAt : gp.foregrip, fg);
        float roll = (o == 0 ? 1.0f : -1.0f) * 110.0f * kPi / 180.0f;
        const bool longGun = -gp.foregrip[2] > 0.10f;
        if (longGun)
        {
            // a long gun's handguard: the hand turned about it as the controller is (wrapped round its side, palm in,
            // or cupped under it, palm up), within what a wrist does there; the hand round the handguard to match
            float gi[4] = { -gv.pose.rot[0], -gv.pose.rot[1], -gv.pose.rot[2], gv.pose.rot[3] }, rel[4];
            QMul(gi, in.hand[o].grip.rot, rel);
            float y[3];
            RotateByQuat(rel, kUp, y);
            const float actual = atan2f(-y[0], y[1]);
            const float lo = 55.0f * kPi / 180.0f, hi = 175.0f * kPi / 180.0f;
            roll = o == 0 ? std::max(lo, std::min(hi, actual)) : std::min(-lo, std::max(-hi, actual));
            // (the foregrip point is under the handguard: the hand there swung about its middle, 2.5 cm above it)
            float U[3], Bk[3];
            RotateByQuat(gv.pose.rot, kUp, U);
            RotateByQuat(gv.pose.rot, kBack, Bk);
            const float turn = roll - (o == 0 ? 1.0f : -1.0f) * 110.0f * kPi / 180.0f;
            float off[3], c[3];
            for (int k = 0; k < 3; ++k)
                off[k] = -U[k] * 0.025f;
            Cross(Bk, off, c);
            const float cs = cosf(turn), sn = sinf(turn);
            for (int k = 0; k < 3; ++k)
                fg[k] += -off[k] + off[k] * cs + c[k] * sn;
        }
        const float qz[4] = { 0.0f, 0.0f, sinf(roll * 0.5f), cosf(roll * 0.5f) };
        float target[4], rot[4];
        QMul(gv.pose.rot, qz, target);
        const float w = m_hand[o].hold;
        QNlerp(ov.pose.rot, target, w, rot);
        for (int k = 0; k < 3; ++k)
            ov.pose.pos[k] += (fg[k] - ov.pose.pos[k]) * w;
        memcpy(ov.pose.rot, rot, sizeof(rot));
        ov.hold = w;
        ov.firmHold = m_hand[o].firm;
    }
}
float HingeMax(ReloadType rt)
{
    return rt == ReloadType::BreakAction ? 0.62f : 1.45f;
}

// a break-action's barrels or a revolver's cylinder on its hinge, worked by the hand holding the gun (and the latch)
// (SwingHinge's end, for the gun after new items were made)
void SwingHingeRest(Body::Item &it, float maxA, int rounds, ReloadType rt)
{
    it.hinge = maxA;
    it.hingeVel = it.hingeVel > 0.0f ? -0.15f * it.hingeVel : it.hingeVel;
    if (rt == ReloadType::BreakAction)
        it.magIn = true;
    it.chambered = !it.open && it.magIn && rounds > 0;
}

void Body::SwingHinge(const BodyInput &in, int h, Item &it, int slot, ReloadType rt, World &world, BodyOutput &out)
{
    HandState &hs = m_hand[h];
    const HandInput &hi = in.hand[h];
    const float maxA = HingeMax(rt);
    const int rounds = Clip(in, it) + it.pending;
    const float dt = std::max(0.004f, std::min(0.05f, in.dt));
    hs.stopQuiet = std::max(0.0f, hs.stopQuiet - dt);
    if (hi.buttonA && !hs.aWas)
    {
        if (!it.open)
        {
            // the latch let go: they drop a little way on their own
            it.open = true;
            it.closing = false;
            // (its cases out once per load: opened again before it's reloaded, nothing more falls)
            if (it.magIn)
                it.casesOut = false;
            it.openFor = 0.0f;
            it.hingeVel = rt == ReloadType::BreakAction ? 1.5f : 2.5f;
            const float k[3] = { 0.5f, 0.0f, 0.0f };
            Push(out, BodyEventType::Opened, h, slot, k);
            Haptic(out, h, 0.35f);
        }
        else
            it.closing = true; // pushed shut (by the thumb)
    }
    if (!it.open)
    {
        it.hinge = 0.0f;
        it.hingeVel = 0.0f;
    }
    else
    {
        // the gun's axes, and the hand's acceleration (felt by the barrels as gravity is)
        float U[3], B[3], R[3];
        RotateByQuat(hi.grip.rot, kUp, U);
        RotateByQuat(hi.grip.rot, kBack, B);
        Cross(U, B, R);
        // (the hand's acceleration, less a dead zone: tracking's jitter differenced reads as 5-15 m/s/s, and would keep
        // the barrels rattling against their stop; a real flick is well over a hundred)
        float g[3], a[3];
        for (int k = 0; k < 3; ++k)
            a[k] = std::max(-250.0f, std::min(250.0f, (hi.vel[k] - hs.prevVel[k]) / dt));
        const float al = Len(a), keep = al > 15.0f ? (al - 15.0f) / al : 0.0f;
        for (int k = 0; k < 3; ++k)
            g[k] = (k == 1 ? -9.8f : 0.0f) - a[k] * keep;
        const float th = it.hinge;
        float acc;
        if (rt == ReloadType::BreakAction)
        {
            // the barrels: out ahead of the hinge (0.25 m), dropping toward the gun's underside
            float d[3];
            for (int k = 0; k < 3; ++k)
                d[k] = B[k] * sinf(th) - U[k] * cosf(th);
            acc = Dot(g, d) / 0.25f;
        }
        else
        {
            // the cylinder: on its crane beside the barrel's axis (0.03 m), swinging out to the gun's left; the gun
            // rolled quickly to the left leaves it behind (swung shut), to the right throws it out
            float d[3];
            for (int k = 0; k < 3; ++k)
                d[k] = -U[k] * sinf(th) - R[k] * cosf(th);
            acc = Dot(g, d) / 0.03f;
            float up0[3];
            RotateByQuat(hs.prevGrip.rot, kUp, up0);
            float c[3];
            Cross(up0, U, c);
            const float roll = atan2f(Dot(c, B), Dot(up0, U)) / dt; // (to the left: positive)
            acc -= (roll - hs.prevRoll) / dt;
            hs.prevRoll = roll;
        }
        // a break-action flicked shut: a sharp snap of the gun nose up, or a hard jerk up, once it has been open a
        // moment, commits it to closing (as the barrels' own swing would; that alone depended on the flick's exact
        // shape)
        if (rt == ReloadType::BreakAction)
        {
            it.openFor += dt;
            float B0[3];
            RotateByQuat(hs.prevGrip.rot, kBack, B0);
            const float pitchUp = -(B[1] - B0[1]) / dt; // (the back end dropping: the muzzle coming up)
            const float jerkUp = Dot(a, U);
            if (!it.closing && it.openFor > 0.3f && (pitchUp > 6.0f || jerkUp > 35.0f))
                it.closing = true;
        }
        // a revolver's cylinder pushed out by the thumb as the latch lets go: driven all the way out for a moment
        // (on its short crane gravity and the hand's tremble would otherwise decide whether it got there)
        if (rt == ReloadType::Revolver)
        {
            it.openFor += dt;
            if (!it.closing && it.openFor < 0.18f)
                acc = std::max(acc, 0.0f) + 90.0f;
        }
        const float prevHinge = it.hinge;
        if (hs.onBarrel < 0 && m_hand[1 - h].onBarrel != m_hand[h].item)
        {
            if (it.closing)
                acc = std::min(acc, 0.0f) - 120.0f;
            it.hingeVel += (acc - 1.5f * it.hingeVel) * dt;
            it.hingeVel = std::max(-14.0f, std::min(14.0f, it.hingeVel));
            it.hinge += it.hingeVel * dt;
        }
        // everything in it out (the spent cases and any live rounds, which go back to the pouch): a break-action's
        // spring ejectors throw them out as it opens fully; a revolver's ejector dumps them tipped muzzle up, open
        auto dumpCases = [&]() {
            // everything in it out (the spent cases and any live rounds, which go back to the pouch): they
            // fall from the breech / the cylinder
            it.casesOut = true;
            const int self = (int)(&it - items.data()); // (new items may move the list: it again after)
            // only the spent ones fall as cases (the live rounds go back to the pouch); none fired, none
            const int cap = std::max(0, std::min(rt == ReloadType::BreakAction ? 2 : 6, in.clipSize[slot]));
            const int n = std::max(0, std::min(cap, cap - rounds));
            if (n == 0 && rt == ReloadType::Revolver && rounds > 0)
                return; // (a loaded cylinder tipped up: its rounds stay in)
            const GunProfile &gp = ProfileFor(in, slot);
            for (int c = 0; c < n; ++c)
            {
                const int sh = NewItem(ItemKind::Shell, slot);
                items[sh].where = 3;
                items[sh].empty = true;
                Pose sp = hi.grip;
                GunPoint(hi.grip, h == 0, gp.magwell, sp.pos);
                sp.pos[0] += (c - 0.5f * (n - 1)) * 0.012f;
                // a break-action's ejectors kick them out back over the shoulder (spring-loaded); a revolver's
                // cases drop out of the cylinder
                float U[3], B[3];
                RotateByQuat(hi.grip.rot, kUp, U);
                RotateByQuat(hi.grip.rot, kBack, B);
                const float kick = rt == ReloadType::BreakAction ? 2.6f : 0.0f, lift = rt == ReloadType::BreakAction ? 1.6f : 0.0f;
                float fall[3];
                for (int k = 0; k < 3; ++k)
                    fall[k] = hi.vel[k] + B[k] * kick + U[k] * lift + (k == 1 ? -0.4f : 0.0f);
                fall[0] += 0.15f * (c - 0.5f * (n - 1));
                world.Spawn(sh, ItemKind::Shell, slot, sp, fall);
            }
            Item &g = items[self];
            g.pending = 0;
            if (rt == ReloadType::Revolver)
                g.magIn = false; // an empty cylinder takes a speedloader (or rounds one at a time)
            Push(out, BodyEventType::CasesOut, h, slot);
            Haptic(out, h, 0.4f);
            SwingHingeRest(items[self], maxA, rounds, rt);
        };
        {
            float B0[3];
            RotateByQuat(hi.grip.rot, kBack, B0);
            if (!it.casesOut && rt == ReloadType::Revolver && it.hinge > 0.7f * maxA && -B0[1] > 0.6f)
            {
                dumpCases();
                return;
            }
        }
        if (it.hinge >= maxA)
        {
            // fully open: the stop (its thunk as hard as it hit); the spent cases thrown out the first time
            // (a real swing onto the stop: not the barrels settling against it, nor another within a moment)
            // (arriving at it: not resting against it, pressed there by gravity)
            if (it.hingeVel > 2.0f && hs.stopQuiet <= 0.0f && prevHinge < maxA - 0.03f)
            {
                const float k[3] = { std::min(1.0f, it.hingeVel / 6.0f), 0.0f, 0.0f };
                Push(out, BodyEventType::HingeStop, h, slot, k);
                Haptic(out, h, 0.2f + 0.6f * k[0]);
                hs.stopQuiet = 0.3f;
            }
            if (!it.casesOut && rt == ReloadType::BreakAction)
            {
                dumpCases();
                return;
            }
            it.hinge = maxA;
            // a hard arrival bounces a little; anything pressing it there afterwards just holds it against the stop
            it.hingeVel = prevHinge < maxA - 0.03f && it.hingeVel > 4.0f ? -0.12f * it.hingeVel
                                                                         : std::min(it.hingeVel, 0.0f);
        }
        else if (it.hinge <= 0.0f)
        {
            // shut: it latches (as hard as it shut)
            const float k[3] = { std::min(1.0f, -it.hingeVel / 6.0f + 0.25f), 0.0f, 0.0f };
            it.hinge = 0.0f;
            it.hingeVel = 0.0f;
            it.open = false;
            it.closing = false;
            it.chambered = it.magIn && rounds > 0;
            Push(out, BodyEventType::Closed, h, slot, k);
            Haptic(out, h, 0.3f + 0.6f * k[0]);
        }
    }
    if (rt == ReloadType::BreakAction)
        it.magIn = true;
    it.chambered = !it.open && it.magIn && rounds > 0;
}


// the hinge in the gun's own frame (as GunPoint takes: x right, y up, z back, metres): a break-action's below its
// breech, across the gun; a revolver's crane along the barrel, below and left of the cylinder
namespace
{
void HingeFrame(ReloadType rt, float pivot[3], float &reach)
{
    if (rt == ReloadType::BreakAction)
    {
        pivot[0] = 0.0f;
        pivot[1] = -0.01f;
        pivot[2] = -0.10f;
        reach = 0.22f; // (to where the barrels are held)
    }
    else
    {
        pivot[0] = 0.0f;
        pivot[1] = 0.01f;
        pivot[2] = -0.05f;
        reach = 0.03f;
    }
}
} // namespace

void HingeGrabPoint(const Pose &grip, bool leftHand, const GunProfile &, ReloadType rt, float angle, float out[3])
{
    float pv[3], reach;
    HingeFrame(rt, pv, reach);
    float local[3];
    if (rt == ReloadType::BreakAction)
    {
        // along the barrels, dropped by the angle
        local[0] = pv[0];
        local[1] = pv[1] - sinf(angle) * reach;
        local[2] = pv[2] - cosf(angle) * reach;
    }
    else
    {
        // the cylinder, over the crane, swung out to the left
        local[0] = pv[0] - sinf(angle) * reach;
        local[1] = pv[1] + cosf(angle) * reach;
        local[2] = pv[2];
    }
    GunPoint(grip, leftHand, local, out);
}

float HingeAngleAt(const Pose &grip, bool leftHand, const GunProfile &gp, ReloadType rt, const float hand[3])
{
    float pv[3], reach;
    HingeFrame(rt, pv, reach);
    float pw[3], U[3], B[3], R[3];
    GunPoint(grip, leftHand, pv, pw);
    RotateByQuat(grip.rot, kUp, U);
    RotateByQuat(grip.rot, kBack, B);
    Cross(U, B, R);
    if (leftHand)
        for (float &r : R)
            r = -r;
    const float d[3] = { hand[0] - pw[0], hand[1] - pw[1], hand[2] - pw[2] };
    float a;
    if (rt == ReloadType::BreakAction)
        a = atan2f(-Dot(d, U), -Dot(d, B)); // (below the line ahead of the hinge)
    else
        a = atan2f(-Dot(d, R), Dot(d, U)); // (out to the left of over it)
    (void)gp;
    return std::max(0.0f, std::min(HingeMax(rt), a));
}


// an empty hand on a part of a gun (a slide, a side lever or bolt handle, the barrels), turned as a hand takes it: on
// top, palm down over it, the pinky side toward the muzzle; on a side, palm onto it: the hand on that side thumb-up,
// the other hand reached over and around, its pinky side leading (as the M14's handle is taken with the left hand);
// from below (the barrels), palm up under them
void PartGrip(const Pose &gun, bool gunLeft, bool workerLeft, float partSide, const float at[3], Pose &hand,
              bool fromBelow)
{
    float U[3], B[3], R[3];
    RotateByQuat(gun.rot, kUp, U);
    RotateByQuat(gun.rot, kBack, B);
    Cross(U, B, R);
    // which side of the gun (in the world, the left hand's gun drawn mirrored)
    const float sideLocal = partSide > 0.02f ? 1.0f : partSide < -0.02f ? -1.0f : 0.0f;
    const float side = gunLeft ? -sideLocal : sideLocal;
    float N[3], Z[3];
    if (fromBelow || side == 0.0f)
    {
        const float s = fromBelow ? 1.0f : -1.0f; // (palm up under it / palm down over it)
        for (int k = 0; k < 3; ++k)
        {
            N[k] = U[k] * s;
            Z[k] = -B[k];
        }
    }
    else
    {
        const bool around = (side > 0.0f) == workerLeft; // (reached over from the other side)
        for (int k = 0; k < 3; ++k)
        {
            N[k] = -R[k] * side;
            Z[k] = around ? -B[k] : B[k];
        }
    }
    // the palm's normal: -x for a right hand, +x for a left
    float X[3], Y[3];
    for (int k = 0; k < 3; ++k)
        X[k] = workerLeft ? N[k] : -N[k];
    Cross(Z, X, Y);
    Normalize(Y);
    Cross(X, Y, Z);
    QuatFromAxes(X, Y, Z, hand.rot);
    // the palm against it, not in it
    for (int k = 0; k < 3; ++k)
        hand.pos[k] = at[k] - N[k] * 0.03f;
}

} // namespace bo1vr
