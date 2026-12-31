// WAW WEAPONS MOD - not part of the original game. World at War's zombie weapons, converted from the player's own World
// at War install (mods/waw/README.md). Loaded with +set fs_mods "waw" +set bo1_mod_zones waw_weapons. Registered in the
// fs_mods base hooks (mods/_stack/maps/_modstack.gsc).

register()
{
	// start of maps\_zombiemode::main(): after the map's include_weapons(), before _zombiemode_weapons::init()
	maps\_modstack::add( "_zombiemode_ffotd::main_start", maps\waw\_waw::main_start );
}
