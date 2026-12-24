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
    { 0.00f, -0.30f, -0.10f }, // chest: grenades
    { -0.19f, -0.62f, 0.00f }, // left hip: magazines / shells
    { 0.19f, -0.62f, 0.00f },  // right hip: magazines / shells, and the third weapon
    { -0.17f, -0.10f, 0.14f }, // over the left shoulder: the second weapon
    { 0.17f, -0.10f, 0.14f },  // over the right shoulder: the first weapon
};

const Body::Zone kSlotZone[3] = { Body::ZoneShoulderRight, Body::ZoneShoulderLeft, Body::ZoneHipRight };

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
};

void Push(BodyOutput &out, BodyEventType t, int hand, int slot = 0, const float *vel = nullptr)
{
    BodyEvent e = { t, hand, slot, { 0, 0, 0 } };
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
} // namespace

const GunProfile &GetGunProfile(GunType t)
{
    return kProfiles[(int)t < (int)GunType::Count ? (int)t : 0];
}

void GunPoint(const Pose &grip, bool leftHand, const float local[3], float out[3])
{
    const float l[3] = { leftHand ? -local[0] : local[0], local[1], local[2] };
    PoseTransform(grip, l, out);
}

void Body::ZonePoint(const Pose &head, Zone z, float out[3]) const
{
    const float c = cosf(m_torsoYaw), s = sinf(m_torsoYaw);
    const float right[3] = { c, 0.0f, -s }, back[3] = { s, 0.0f, c };
    const float *o = kZones[z];
    for (int i = 0; i < 3; ++i)
        out[i] = head.pos[i] + right[i] * o[0] + back[i] * o[2];
    out[1] += o[1];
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
    for (int i = 0; i < (int)items.size(); ++i)
        if (items[i].kind == ItemKind::Gun && items[i].data == slot && items[i].where != 0)
            return i;
    return -1;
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

void Body::Release(int hand, const BodyInput &in, World &world, BodyOutput &out, const float (*)[3])
{
    const int item = m_hand[hand].item;
    if (item < 0)
        return;
    Item &it = items[item];
    const HandInput &hi = in.hand[hand];
    m_hand[hand].item = -1;
    m_hand[hand].meleeCooldown = 0.4f; // the hand still moving after a toss is no melee
    const int zone = m_hand[hand].inZone;
    if (it.kind == ItemKind::Gun && it.data >= 0 && it.data < 3 && zone == kSlotZone[it.data])
    {
        it.where = 2;
        it.zone = zone;
        Push(out, BodyEventType::Holstered, hand, it.data);
        Haptic(out, hand, 0.4f);
        return;
    }
    if ((it.kind == ItemKind::Grenade && !it.pinPulled && zone == ZoneChest) ||
        ((it.kind == ItemKind::Magazine || it.kind == ItemKind::Shell) && (zone == ZoneHipLeft || zone == ZoneHipRight)))
    {
        it.where = 0; // back in its pouch
        return;
    }
    if (it.kind == ItemKind::Grenade && it.pinPulled)
    {
        it.where = 0; // the lever flies: the game throws it
        Push(out, BodyEventType::GrenadeThrow, hand, item, hi.vel);
        return;
    }
    // anything else falls
    it.where = 3;
    it.hand = -1;
    world.Spawn(item, it.kind, it.kind == ItemKind::Soda && it.empty ? 0 : it.data, hi.grip, hi.vel);
    Push(out, BodyEventType::ItemDropped, hand, item, hi.vel);
}

void Body::SyncGuns(const BodyInput &in, BodyOutput &out)
{
    // the game's weapons: one gun per slot; a new one in use goes to the hand that held the old one (that one to its
    // holster)
    for (int s = 0; s < 3; ++s)
    {
        const int g = GunForSlot(s);
        if (s >= in.weaponCount)
        {
            if (g >= 0)
            {
                if (items[g].where == 1)
                    m_hand[items[g].hand].item = -1;
                items[g].where = 0;
            }
            continue;
        }
        if (g >= 0)
            continue;
        const int ng = NewItem(ItemKind::Gun, s);
        items[ng].where = 2;
        items[ng].zone = kSlotZone[s];
        if (s != in.activeSlot)
            continue;
        int hand = -1;
        for (int h = 0; h < 2; ++h)
            if (m_hand[h].item >= 0 && items[m_hand[h].item].kind == ItemKind::Gun)
                hand = h;
        if (hand < 0)
            hand = m_hand[1].item < 0 ? 1 : m_hand[0].item < 0 ? 0 : -1;
        if (hand < 0)
            continue;
        const int old = m_hand[hand].item;
        if (old >= 0)
        {
            items[old].where = 2;
            items[old].zone = kSlotZone[items[old].data >= 0 && items[old].data < 3 ? items[old].data : 0];
        }
        items[ng].where = 1;
        items[ng].hand = hand;
        items[ng].zone = -1;
        m_hand[hand].item = ng;
    }
    // the gun in use emptied its magazine: nothing chambered (the slide locks back)
    const int ag = GunForSlot(in.activeSlot);
    if (ag >= 0)
    {
        if (m_lastActive == in.activeSlot && m_lastClip > 0 && in.clipAmmo == 0)
            items[ag].chambered = false;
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

void Body::Update(const BodyInput &in, World &world, BodyOutput &out)
{
    out.events.clear();
    out.pulling.clear();
    out.haptic[0] = out.haptic[1] = 0.0f;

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

    SyncGuns(in, out);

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
        const GunProfile *op = og >= 0 ? &GetGunProfile(in.gunType[items[og].data >= 0 && items[og].data < 3 ? items[og].data : 0]) : nullptr;
        float oSlide[3] = {}, oForegrip[3] = {}, oMagwell[3] = {};
        if (op)
        {
            GunPoint(oi.grip, o == 0, op->slide, oSlide);
            GunPoint(oi.grip, o == 0, op->foregrip, oForegrip);
            GunPoint(oi.grip, o == 0, op->magwell, oMagwell);
        }

        // which holster the hand is at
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
        if (at >= 0 && at != hs.inZone && hs.item < 0)
        {
            Push(out, BodyEventType::ZoneEnter, h, at);
            Haptic(out, h, 0.3f);
        }
        hs.inZone = at;

        // an empty hand pointing at a thing in the world (telekinesis): it is highlighted
        float point[3];
        RotateByQuat(hi.grip.rot, kForward, point);
        const int oldHover = hs.hover;
        hs.hover = -1;
        if (hs.item < 0 && !hs.squeezing && at < 0)
        {
            float bestCos = cosf(cfg.pointConeDeg * kPi / 180.0f);
            for (int i = 0; i < (int)items.size(); ++i)
            {
                if (items[i].where != 3 || items[i].kind == ItemKind::Pin)
                    continue;
                Pose p;
                if (!world.GetPose(i, p))
                    continue;
                float v[3] = { p.pos[0] - hi.grip.pos[0], p.pos[1] - hi.grip.pos[1], p.pos[2] - hi.grip.pos[2] };
                const float d = Len(v);
                if (d < 1e-3f || d > cfg.pointRange)
                    continue;
                const float c = Dot(v, point) / d;
                if (c > bestCos)
                {
                    bestCos = c;
                    hs.hover = i;
                }
            }
            if (hs.hover >= 0 && hs.hover != oldHover)
                Haptic(out, h, 0.15f);
        }

        // squeeze
        const bool was = hs.squeezing;
        hs.squeezing = was ? hi.squeeze > cfg.squeezeOff : hi.squeeze > cfg.squeezeOn;
        if (hs.squeezing && !was && hs.item < 0)
        {
            // 1. a part of the gun in the other hand: its slide (or bolt, charging handle), its foregrip (or pump)
            if (op && op->hasSlide && !op->pumpIsForegrip && Dist(hi.grip.pos, oSlide) < cfg.partReach)
            {
                hs.onSlide = og;
                hs.slideBack = 0.0f;
                hs.slideWentBack = false;
                hs.slideStart = AlongBack(oi.grip, hi.grip.pos);
            }
            else if (op && Dist(hi.grip.pos, oForegrip) < cfg.foregripReach)
            {
                hs.onSlide = op->pumpIsForegrip ? og : -2; // -2: steadying only
                hs.slideBack = 0.0f;
                hs.slideWentBack = false;
                hs.slideStart = AlongBack(oi.grip, hi.grip.pos);
            }
            // 2. the pin of the grenade in the other hand
            else if (m_hand[o].item >= 0 && items[m_hand[o].item].kind == ItemKind::Grenade &&
                     !items[m_hand[o].item].pinPulled)
            {
                float pin[3];
                PoseTransform(oi.grip, kPin, pin);
                if (Dist(hi.grip.pos, pin) < cfg.partReach)
                {
                    hs.onPin = true;
                    memcpy(hs.pinStart, hi.grip.pos, sizeof(hs.pinStart));
                }
            }
            if (hs.onSlide == -1 && !hs.onPin)
            {
                // 3. a thing in reach
                int nearest = -1;
                float nd = cfg.reach;
                for (int i = 0; i < (int)items.size(); ++i)
                {
                    if (items[i].where != 3)
                        continue;
                    Pose p;
                    if (!world.GetPose(i, p))
                        continue;
                    const float d = Dist(p.pos, hi.grip.pos);
                    if (d < nd)
                    {
                        nd = d;
                        nearest = i;
                    }
                }
                if (nearest >= 0)
                    Grab(h, nearest, world, out);
                // 4. a holster: the weapon kept there, a grenade, a magazine (or shell)
                else if (at >= 0)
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
                        if (items[holstered].data != in.activeSlot)
                            Push(out, BodyEventType::SelectSlot, h, items[holstered].data);
                    }
                    else if (at == ZoneChest && in.grenades > 0)
                    {
                        hs.item = NewItem(ItemKind::Grenade, 0);
                        items[hs.item].where = 1;
                        items[hs.item].hand = h;
                        Push(out, BodyEventType::GrenadeTaken, h);
                        Haptic(out, h, 0.6f);
                    }
                    else if (at == ZoneHipLeft || at == ZoneHipRight)
                    {
                        const int s = in.activeSlot >= 0 && in.activeSlot < 3 ? in.activeSlot : 0;
                        const bool tube = GetGunProfile(in.gunType[s]).tubeFed;
                        hs.item = NewItem(tube ? ItemKind::Shell : ItemKind::Magazine, s);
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
            if (hs.onSlide >= 0 && hs.slideWentBack && og == hs.onSlide)
            {
                Item &g = items[hs.onSlide];
                if (g.chambered)
                    Push(out, BodyEventType::RoundEjected, h, g.data);
                g.chambered = g.magIn && (g.data != in.activeSlot || in.clipAmmo > 0);
                Push(out, BodyEventType::Rack, h, g.data);
                Haptic(out, h, 0.7f);
                Haptic(out, o, 0.4f);
            }
            hs.onSlide = -1;
            hs.slideBack = 0.0f;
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
            const float travel = AlongBack(oi.grip, hi.grip.pos) - hs.slideStart;
            hs.slideBack = op->slideTravel > 0.0f ? std::fmin(1.0f, std::fmax(0.0f, travel / op->slideTravel)) : 0.0f;
            if (hs.slideBack > 0.85f && !hs.slideWentBack)
            {
                hs.slideWentBack = true;
                Haptic(out, h, 0.3f);
            }
            if (hs.slideWentBack && hs.slideBack < 0.2f)
            {
                Item &g = items[hs.onSlide];
                if (g.chambered)
                    Push(out, BodyEventType::RoundEjected, h, g.data);
                g.chambered = g.magIn && (g.data != in.activeSlot || in.clipAmmo > 0);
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
            else if (Dist(hi.grip.pos, hs.pinStart) > 0.08f)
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

        // the trigger, the buttons, and what the held thing does
        const bool twas = hs.triggering;
        hs.triggering = twas ? hi.trigger > cfg.triggerOff : hi.trigger > cfg.triggerOn;
        if (hs.item >= 0)
        {
            Item &it = items[hs.item];
            if (it.kind == ItemKind::Gun)
            {
                const GunProfile &gp = GetGunProfile(in.gunType[it.data >= 0 && it.data < 3 ? it.data : 0]);
                if (hs.triggering && !twas)
                {
                    if (it.data != in.activeSlot)
                        Push(out, BodyEventType::SelectSlot, h, it.data);
                    else if (it.chambered && it.magIn)
                        Push(out, BodyEventType::Fire, h, it.data);
                    else
                    {
                        Push(out, BodyEventType::DryFire, h, it.data);
                        Haptic(out, h, 0.2f);
                    }
                }
                else if (!hs.triggering && twas && it.data == in.activeSlot)
                    Push(out, BodyEventType::FireRelease, h, it.data);
                // B / Y: the magazine drops out and falls (a tube-fed gun has none)
                if (hi.buttonB && !hs.bWas && it.magIn && !gp.tubeFed)
                {
                    it.magIn = false;
                    const int mag = NewItem(ItemKind::Magazine, it.data);
                    items[mag].where = 3;
                    Pose mp = hi.grip;
                    GunPoint(hi.grip, h == 0, gp.magwell, mp.pos);
                    const float down[3] = { hi.vel[0], hi.vel[1] - 0.8f, hi.vel[2] };
                    world.Spawn(mag, ItemKind::Magazine, it.data, mp, down);
                    Push(out, BodyEventType::MagEject, h, it.data);
                    Haptic(out, h, 0.4f);
                }
            }
            else if (it.kind == ItemKind::Grenade && hs.triggering && !twas && !it.pinPulled)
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
            else if ((it.kind == ItemKind::Magazine || it.kind == ItemKind::Shell) && op &&
                     Dist(hi.grip.pos, oMagwell) < cfg.partReach)
            {
                // into the gun in the other hand
                Item &g = items[og];
                if (it.kind == ItemKind::Magazine && !op->tubeFed && !g.magIn)
                {
                    g.magIn = true;
                    if (!op->hasSlide)
                        g.chambered = true;
                    it.where = 0;
                    hs.item = -1;
                    Push(out, BodyEventType::MagInsert, h, g.data);
                    Haptic(out, h, 0.8f);
                    Haptic(out, o, 0.5f);
                }
                else if (it.kind == ItemKind::Shell && op->tubeFed)
                {
                    it.where = 0;
                    hs.item = -1;
                    Push(out, BodyEventType::ShellInsert, h, g.data);
                    Haptic(out, h, 0.6f);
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
                    hs.drinkTime += in.dt;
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

        // a swing of an empty hand: melee (not working anything, not at a holster; a swing holding something is a toss)
        if (hs.item < 0 && hs.onSlide == -1 && !hs.onPin && at < 0 &&
            hs.meleeCooldown <= 0.0f && Len(hi.vel) > cfg.meleeSpeed && was == hs.squeezing)
        {
            hs.meleeCooldown = 0.6f;
            Push(out, BodyEventType::Melee, h, 0, hi.vel);
            Haptic(out, h, 1.0f);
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
        if (it.kind != ItemKind::Gun)
            continue;
        if (it.data == in.activeSlot)
            out.gunHandForActive = h;
        const int o = 1 - h;
        const HandState &os = m_hand[o];
        if (os.onSlide != -1 && in.hand[o].tracked)
        {
            if (os.onSlide == hs.item)
                v.slideBack = os.slideBack;
            const GunProfile &gp = GetGunProfile(in.gunType[it.data >= 0 && it.data < 3 ? it.data : 0]);
            if (os.onSlide == -2 || gp.pumpIsForegrip)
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
    }
}
} // namespace bo1vr
