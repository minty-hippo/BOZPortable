// BOZportable: a World at War weapon as a Black Ops weapon file (waw_weapon.h).
#include "waw_weapon.h"
#include <cstdio>
#include <cstring>

namespace waw
{
namespace
{
struct WawWeaponKey
{
    const char *key;
    int type;          // the key's parse type in weaponDefFields
    const char *t4;    // World at War's WeaponDef member
    int index;         // its element
};
#include "waw_weapon_keys.inc"

// Black Ops' names for its enum keys (bg_weapons_load_obj.cpp), by parse type
const char *const kWeapType[] = {"bullet", "grenade", "projectile", "binoculars", "gas", "bomb", "mine", "melee"};
const char *const kWeapClass[] = {"rifle", "mg", "smg", "spread", "pistol", "grenade", "rocketlauncher", "turret", "non-player", "gas",
                                  "item", "melee", "Killstreak Alt Stored Weapon"};
const char *const kOverlayReticle[] = {"none", "crosshair"};
const char *const kPenetrate[] = {"none", "small", "medium", "large"};
const char *const kStance[] = {"stand", "duck", "prone"};
const char *const kProjExplosion[] = {"grenade", "rocket", "flashbang", "none", "dud", "smoke", "heavy explosive", "fire", "napalmblob", "bolt"};
const char *const kOffhandClass[] = {"None", "Frag Grenade", "Smoke Grenade", "Flash Grenade", "Gear"};
const char *const kOffhandSlot[] = {"None", "Lethal grenade", "Tactical grenade", "Equipment", "Specific use"};
const char *const kActiveReticle[] = {"None", "Pip-On-A-Stick", "Bouncing diamond"};
const char *const kGuidedMissile[] = {"None", "Sidewinder", "Hellfire", "Javelin", "Ballistic", "WireGuided", "TVGuided"};
const char *const kRotate[] = {"Rotate both axis, grenade style", "Rotate one axis, blade style", "Rotate like a cylinder"};
const char *const kOverlayInterface[] = {"None", "Javelin", "Turret Scope"};
const char *const kInventory[] = {"primary", "offhand", "item", "altmode", "melee"};
const char *const kFireType[] = {"Full Auto", "Single Shot", "2-Round Burst", "3-Round Burst", "4-Round Burst", "Stacked Fire", "Minigun"};
const char *const kClipType[] = {"bottom", "top", "left", "dp28", "ptrs", "lmg"};
const char *const kAmmoCounterClip[] = {"None", "Magazine", "ShortMagazine", "Shotgun", "Rocket", "Beltfed", "AltWeapon"};
const char *const kIconRatio[] = {"1:1", "2:1", "4:1"};
// World at War's impact types (it has no bullet_xtreme)
const char *const kT4Impact[] = {"none", "bullet_small", "bullet_large", "bullet_ap", "shotgun", "grenade_bounce", "grenade_explode",
                                 "rifle_grenade", "rocket_explode", "projectile_dud", "mortar_shell", "tank_shell"};
// World at War's player animation types, as far as its weapons use them; Black Ops has its own set (playeranimtypes),
// and a type it lacks plays as "default"
const char *T4PlayerAnim(int i)
{
    switch (i)
    {
    case 0: return "none";
    case 1: return "other";
    case 6: return "sniper";
    case 13: return "hold";
    case 18: return "radio";
    }
    return "default";   // pistol, smg, autorifle, rocketlauncher, grenade, gas...
}

#define ENUM(t) { t, (int)(sizeof(t) / sizeof(t[0])) }
struct EnumNames { const char *const *names; int count; };
EnumNames EnumFor(int type)
{
    switch (type)
    {
    case 15: return ENUM(kWeapType);
    case 16: return ENUM(kWeapClass);
    case 17: return ENUM(kOverlayReticle);
    case 18: return ENUM(kPenetrate);
    case 20: return ENUM(kStance);
    case 21: return ENUM(kProjExplosion);
    case 22: return ENUM(kOffhandClass);
    case 23: return ENUM(kOffhandSlot);
    case 25: return ENUM(kActiveReticle);
    case 26: return ENUM(kGuidedMissile);
    case 29: return ENUM(kRotate);
    case 30: return ENUM(kOverlayInterface);
    case 31: return ENUM(kInventory);
    case 32: return ENUM(kFireType);
    case 33: return ENUM(kClipType);
    case 34: return ENUM(kAmmoCounterClip);
    case 35: case 36: case 37: case 38: case 39: return ENUM(kIconRatio);
    }
    return {nullptr, 0};
}

bool IsWeaponRef(const char *key)
{
    return !strcmp(key, "altWeapon") || !strcmp(key, "DualWieldWeapon") || !strcmp(key, "grenadeWeapon");
}

std::string Num(double v)
{
    char b[64];
    snprintf(b, sizeof(b), "%.9g", v);
    return b;
}
// a float as its shortest exact text
std::string NumF(float v)
{
    char b[64];
    for (int prec = 6; prec <= 9; ++prec)
    {
        snprintf(b, sizeof(b), "%.*g", prec, (double)v);
        if (strtof(b, nullptr) == v)
            break;
    }
    return b;
}
// World at War members that hold floats though the layout types them int
bool FloatBits(const char *field)
{
    return !strcmp(field, "damageDuration") || !strcmp(field, "damageInterval");
}
// World at War's stickiness types (it has no "except ai and clients")
const char *const kT4Stickiness[] = {"Don't stick", "Stick to all", "Stick to ground", "Stick to ground, maintain yaw"};

// a member's raw number (and whether it is one)
bool Number(const t4::Node *w, const char *field, int idx, double &out, bool &isFloat)
{
    const int fi = t4::FieldIndex(w->type, field);
    if (fi < 0)
        return false;
    const t4::T4Field &f = t4::FieldAt(w->T().firstField + fi);
    const t4::T4Type &t = t4::TypeAt(f.type);
    if (f.ptr || f.ptrArray || t.kind || !t.size)
        return false;
    const uint8_t *p = w->data + f.off + idx * t.size;
    isFloat = t.prim == 'F' || (t.size == 4 && FloatBits(field));
    if (isFloat)
    {
        float v;
        memcpy(&v, p, 4);
        out = v;
    }
    else if (t.size == 1)
        out = t.prim == 'S' ? (double)(int8_t)p[0] : (double)p[0];
    else if (t.size == 2)
    {
        uint16_t v;
        memcpy(&v, p, 2);
        out = t.prim == 'S' ? (double)(int16_t)v : (double)v;
    }
    else
    {
        uint32_t v;
        memcpy(&v, p, 4);
        out = t.prim == 'U' ? (double)v : (double)(int32_t)v;
    }
    return true;
}

// what a pointer member names: a string, or an asset's name
std::string Named(const t4::Zone &z, const t4::Node *w, const char *field, int idx)
{
    const t4::Ref *k = w->kid(field, idx);
    if (!k)
        return "";
    t4::Ref r = z.Deref(*k);
    if (r.kind == t4::Ref::Str)
        return r.str[0] == ',' ? r.str + 1 : r.str;
    if (r.kind == t4::Ref::List && r.list && !r.list->empty())
        r = z.Deref((*r.list)[0]);
    if (r.kind == t4::Ref::Struct)
        return z.NameOf(r);
    return "";
}

std::string ScriptString(const t4::Zone &z, double i)
{
    const size_t n = (size_t)i;
    return n && n < z.scriptStrings.size() ? z.scriptStrings[n] : "";
}
} // namespace

int T5EnumIndex(int type, const std::string &value)
{
    static const char *const impact[] = {"none", "bullet_small", "bullet_large", "bullet_ap", "bullet_xtreme", "shotgun",
                                         "grenade_bounce", "grenade_explode", "rifle_grenade", "rocket_explode",
                                         "rocket_explode_xtreme", "projectile_dud", "mortar_shell", "tank_shell", "bolt", "blade"};
    static const char *const stick[] = {"Don't stick", "Stick to all", "Stick to all, except ai and clients", "Stick to ground",
                                        "Stick to ground, maintain yaw", "Stick to flesh"};
    EnumNames e{nullptr, 0};
    if (type == 19)
        e = ENUM(impact);
    else if (type == 28)
        e = ENUM(stick);
    else
        e = EnumFor(type);
    for (int i = 0; i < e.count; ++i)
        if (value == e.names[i])
            return i;
    return -1;
}

std::string PortName(const std::string &t4)
{
    const bool up = t4.size() > 9 && t4.compare(t4.size() - 9, 9, "_upgraded") == 0;
    std::string b = up ? t4.substr(0, t4.size() - 9) : t4;
    for (const char *z : {"zombie_", "_zombie"})
        for (size_t at; (at = b.find(z)) != std::string::npos;)
            b.erase(at, strlen(z));
    return "waw_" + b + (up ? "_upgraded" : "");
}

std::string WeaponName(const t4::Zone &z, const t4::Node *w)
{
    return Named(z, w, "szInternalName", 0);
}

std::string WeaponFile(const t4::Zone &z, const t4::Node *w, const WeaponFileOptions &o)
{
    std::string out = "WEAPONFILE";
    for (const WawWeaponKey &k : kWawWeaponKeys)
    {
        std::string v;
        double num = 0;
        bool isFloat = false;
        const bool isNum = Number(w, k.t4, k.index, num, isFloat);
        switch (k.type)
        {
        case 4: case 5: case 6:   // int, qboolean, bool
            if (!isNum)
                continue;
            v = Num((double)(long long)num);
            break;
        case 7:   // float
            if (!isNum)
                continue;
            v = isFloat ? NumF((float)num) : Num(num);
            break;
        case 28:
        {
            const int i = (int)num;
            v = kT4Stickiness[i >= 0 && i < 4 ? i : 0];
            break;
        }
        case 8:   // milliseconds, written as seconds (the loader truncates seconds * 1000: nudge it past the rounding)
            if (!isNum)
                continue;
            v = num == 0 ? "0" : Num((num + (num > 0 ? 0.4 : -0.4)) / 1000.0);
            break;
        case 19:
        {
            const int i = (int)num;
            const char *n = i >= 0 && i < (int)(sizeof(kT4Impact) / sizeof(kT4Impact[0])) ? kT4Impact[i] : "none";
            v = n;
            break;
        }
        case 24:
            v = T4PlayerAnim((int)num);
            break;
        case 27:   // the bounce sounds' base name: <base>_<surface>
        {
            v = Named(z, w, k.t4, 0);
            const size_t u = v.rfind("_default");
            if (u != std::string::npos && u + 8 == v.size())
                v.resize(u);
            break;
        }
        case 40:   // hide tags: script strings, space-separated
            for (int i = 0; i < 8; ++i)
            {
                double s;
                bool f;
                if (Number(w, "hideTags", i, s, f))
                {
                    const std::string t = ScriptString(z, s);
                    if (!t.empty())
                        v += (v.empty() ? "" : " ") + t;
                }
            }
            break;
        case 42:   // notetrack -> sound pairs
            for (int i = 0; i < 20; ++i)
            {
                double a, b;
                bool f;
                if (Number(w, "notetrackSoundMapKeys", i, a, f) && Number(w, "notetrackSoundMapValues", i, b, f))
                {
                    const std::string ka = ScriptString(z, a), vb = ScriptString(z, b);
                    if (!ka.empty() && !vb.empty())
                        v += (v.empty() ? "" : " ") + ka + " " + vb;
                }
            }
            break;
        default:
        {
            const EnumNames e = EnumFor(k.type);
            if (e.names)
            {
                if (!isNum)
                    continue;
                const int i = (int)num;
                v = e.names[i >= 0 && i < e.count ? i : 0];
            }
            else if (isNum)   // a string key over a number (none expected)
                v = Num(num);
            else
                v = Named(z, w, k.t4, k.index);   // strings, sounds, models, materials, effects
            break;
        }
        }
        if (IsWeaponRef(k.key) && !v.empty() && o.weaponName)
            v = o.weaponName(v);
        if (o.fix)
            v = o.fix(k.key, v);
        for (char &c : v)
            if (c == '\\')
                c = '/';
        out += '\\';
        out += k.key;
        out += '\\';
        out += v;
    }
    return out;
}
} // namespace waw
