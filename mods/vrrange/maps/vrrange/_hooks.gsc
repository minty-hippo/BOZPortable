// VR TEST RANGE MOD - with +set fs_mods "mapkit vrrange" (mods/_stack/maps/_modstack.gsc); the launcher's
// "Weapon Test Range" starts it (src/launcher/launcher_main.cpp kRangeArgs).

register()
{
	maps\_modstack::add( "zombie_pentagon_ffotd::main_end", maps\vrrange\_vrrange::main_end );
}
