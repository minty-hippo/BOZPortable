// BOZportable: a World at War weapon as a Black Ops weapon file, for the game's own weapon-file loader
// (bg_weapons_load_obj.cpp).
#pragma once
#include "t4_reader.h"
#include <functional>
#include <string>

namespace waw
{
struct WeaponFileOptions
{
    // the port's name for a weapon a key names (altWeapon and the like); unset: as it is
    std::function<std::string(const std::string &)> weaponName;
    // a last say on each value (the port's remaps: effects, sounds); unset: as it is
    std::function<std::string(const char *key, const std::string &value)> fix;
};

// "WEAPONFILE\key\value\..." with every key World at War has a value for
std::string WeaponFile(const t4::Zone &z, const t4::Node *weapon, const WeaponFileOptions &o = {});
// the weapon's internal name
std::string WeaponName(const t4::Zone &z, const t4::Node *weapon);
// a Black Ops weapon-file enum value's index for its parse type (weaponDefFields), or -1
int T5EnumIndex(int parseType, const std::string &value);
// the port's name for a World at War weapon: waw_<name without "zombie"> (keeping "_upgraded" last), so none meets a
// Black Ops weapon of the same name
std::string PortName(const std::string &t4name);
} // namespace waw
