// WAW WEAPONS MOD - not part of the original game (mods/waw/README.md). World at War's zombie weapons, converted from
// the player's own install into mods/waw (zone, images, sound), added to Black Ops zombies on every map:
//
//   waw_box 1 (default)  World at War's Mystery Box weapons join every map's box; Pack-a-Punch upgrades them to their
//                        World at War upgrades.
//   waw_walls 1          the wall weapons Black Ops changed on its World at War maps go back to World at War's: the
//                        Springfield on Verrueckt (Black Ops: a second Kar98k), World at War's MP40 on Verrueckt, Shi No
//                        Numa and Der Riese (Black Ops: its own MP40). Off by default.
//   waw_box_only 1       (with waw_box) the box holds World at War's weapons only: Black Ops' own leave it, except the
//                        ones World at War's box had too (the Ray Gun, the Wunderwaffe DG-2, the Monkey Bomb). Off by
//                        default. Wall buys keep their weapons.
//
// Every weapon goes through the original scripts' own include_zombie_weapon() / add_zombie_weapon(), as a map's own
// include_weapons() does, so the box, the wall buys and Pack-a-Punch treat them like the map's weapons. The weapon names
// are the converter's (waw_<weapon>, waw_<weapon>_upgraded), so none meets a Black Ops weapon of the same name.

#include maps\_utility;
#include common_scripts\utility;

main_start()
{
	box = GetDvar( #"waw_box" ) != "0";
	walls = GetDvarInt( #"waw_walls" ) == 1;
	if ( !box && !walls )
	{
		return;
	}
	if ( GetDvar( #"waw_loaded" ) != "1" )
	{
		// the weapons' zone isn't loaded (a network game, or World at War's weapons aren't converted)
		LogPrint( "waw: the weapons are not loaded, the mod is off\n" );
		return;
	}
	map = ToLower( GetDvar( #"mapname" ) );

	if ( box )
	{
		// World at War's box weapons (Der Riese's prices; the box ignores them, a wall would use them)
		add( "waw_ptrs41", &"WAWPORT_HINT_PTRS41", 750, "sniper" );
		add( "waw_panzerschrek", &"WAWPORT_HINT_PANZERSCHREK", 2000, "launcher" );
		add( "waw_m2_flamethrower", &"WAWPORT_HINT_M2_FLAMETHROWER", 3000, "mg" );
		add( "waw_m1garand_gl", &"WAWPORT_HINT_M1GARAND_GL", 1500, "rifle" );
		add( "waw_30cal", &"WAWPORT_HINT_30CAL", 3000, "mg" );
		add( "waw_mg42", &"WAWPORT_HINT_MG42", 3000, "mg" );
		add( "waw_ppsh", &"WAWPORT_HINT_PPSH", 2000, "smg" );
		add( "waw_bar", &"WAWPORT_HINT_BAR", 1800, "mg" );
		add( "waw_fg42", &"WAWPORT_HINT_FG42", 1500, "mg" );
		add( "waw_sw_357", &"WAWPORT_HINT_SW_357", 100, "pistol" );
		add( "waw_shotgun", &"WAWPORT_HINT_SHOTGUN", 1500, "shotgun" );
		add( "waw_stg44", &"WAWPORT_HINT_STG44", 1200, "assault" );
		add( "waw_thompson", &"WAWPORT_HINT_THOMPSON", 1200, "smg" );
		add( "waw_type100_smg", &"WAWPORT_HINT_TYPE100_SMG", 1000, "smg" );
		add( "waw_gewehr43", &"WAWPORT_HINT_GEWEHR43", 600, "rifle" );
		add( "waw_m1carbine", &"WAWPORT_HINT_M1CARBINE", 600, "rifle" );
		add( "waw_m1garand", &"WAWPORT_HINT_M1GARAND", 600, "rifle" );
		add( "waw_doublebarrel", &"WAWPORT_HINT_DOUBLEBARREL", 1200, "shotgun" );
		add( "waw_kar98k", &"WAWPORT_HINT_KAR98K", 200, "rifle" );
		add( "waw_mp40", &"WAWPORT_HINT_MP40", 1000, "smg" );
		// the M1 Garand's rifle grenade is its alternate weapon
		maps\_zombiemode_weapons::include_zombie_weapon( "waw_m7_launcher", false );
		maps\_zombiemode_weapons::include_zombie_weapon( "waw_m7_launcher_upgraded", false );
		if ( GetDvarInt( #"waw_box_only" ) == 1 )
		{
			box_only();
		}
	}

	if ( walls )
	{
		restore_walls( map );
	}
	LogPrint( "waw: box " + box + ", walls " + walls + ", " + level.zombie_weapons.size + " weapons\n" );
	if ( GetDvarInt( #"waw_debug" ) == 1 )
	{
		level thread debug_report();
	}
}

// waw_box_only: Black Ops' weapons out of the box. The map's include_weapons() has run (it comes before
// _zombiemode::main()), and the weapons are added with their box flag from it later (_zombiemode_weapons::init()), so
// clearing the flag here keeps them out; wall buys don't look at it.
box_only()
{
	// World at War's wonder weapons and the Monkey Bomb: in its box too (Black Ops' copies of them)
	keep = [];
	keep["ray_gun_zm"] = true;
	keep["tesla_gun_zm"] = true;
	keep["zombie_cymbal_monkey"] = true;
	keys = GetArrayKeys( level.zombie_include_weapons );
	removed = 0;
	for ( i = 0; i < keys.size; i++ )
	{
		if ( IsSubStr( keys[i], "waw_" ) || IsDefined( keep[keys[i]] ) || !level.zombie_include_weapons[keys[i]] )
		{
			continue;
		}
		level.zombie_include_weapons[keys[i]] = false;
		if ( IsDefined( level.zombie_weapons ) && IsDefined( level.zombie_weapons[keys[i]] ) )
		{
			level.zombie_weapons[keys[i]].is_in_box = false;
		}
		removed++;
	}
	LogPrint( "waw: World at War's weapons only in the box (" + removed + " of Black Ops' taken out)\n" );
}

// waw_debug 1: once the players are in, what the box and Pack-a-Punch would do with the weapons (games_mp.log)
debug_report()
{
	wait 30; // (the flags may not exist yet this early in _zombiemode::main())
	players = get_players();
	keys = GetArrayKeys( level.zombie_weapons );
	ours = 0;
	in_box = 0;
	for ( i = 0; i < keys.size; i++ )
	{
		if ( IsSubStr( keys[i], "waw_" ) )
		{
			ours++;
			if ( maps\_zombiemode_weapons::get_is_in_box( keys[i] ) )
			{
				in_box++;
			}
			up = level.zombie_weapons[keys[i]].upgrade_name;
			if ( !IsDefined( up ) )
			{
				up = "none";
			}
			LogPrint( "waw debug: " + keys[i] + " box " + maps\_zombiemode_weapons::get_is_in_box( keys[i] ) + " upgrade " + up + " cost " + level.zombie_weapons[keys[i]].cost + "\n" );
		}
	}
	picks = 0;
	for ( i = 0; i < 300; i++ )
	{
		w = maps\_zombiemode_weapons::treasure_chest_ChooseWeightedRandomWeapon( players[0] );
		if ( IsSubStr( w, "waw_" ) )
		{
			picks++;
		}
	}
	LogPrint( "waw debug: " + ours + " of " + keys.size + " weapons are World at War's, " + in_box + " in the box; " + picks + " of 300 box picks\n" );
}

// one World at War weapon and its upgrade; in_box false for a wall-only one
add( name, hint, cost, vox, in_box, upgrade )
{
	if ( !IsDefined( in_box ) )
	{
		in_box = true;
	}
	if ( !IsDefined( upgrade ) )
	{
		upgrade = name + "_upgraded";
	}
	if ( upgrade == "" )
	{
		upgrade = undefined;
	}
	if ( IsDefined( level.zombie_weapons ) && IsDefined( level.zombie_weapons[name] ) )
	{
		return; // already added (box and walls both on)
	}
	maps\_zombiemode_weapons::include_zombie_weapon( name, in_box );
	if ( IsDefined( upgrade ) )
	{
		maps\_zombiemode_weapons::include_zombie_weapon( upgrade, false );
	}
	maps\_zombiemode_weapons::add_zombie_weapon( name, upgrade, hint, cost, vox, "", undefined );
}

// a wall buy's trigger (targetname weapon_upgrade) gets another weapon before _zombiemode_weapons::init() reads it;
// the chalk outline on the wall stays the map's
restore_walls( map )
{
	mp40_maps = map == "zombie_cod5_asylum" || map == "zombie_cod5_sumpf" || map == "zombie_cod5_factory";
	if ( mp40_maps )
	{
		add( "waw_mp40", &"WAWPORT_HINT_MP40", 1000, "smg", false );
	}
	if ( map == "zombie_cod5_asylum" )
	{
		add( "waw_springfield", &"WAWPORT_HINT_SPRINGFIELD", 200, "rifle", false, "" ); // World at War had no upgrade for it
	}
	trigs = GetEntArray( "weapon_upgrade", "targetname" );
	for ( i = 0; i < trigs.size; i++ )
	{
		t = trigs[i];
		if ( mp40_maps && t.zombie_weapon_upgrade == "mp40_zm" )
		{
			set_wall_weapon( t, "waw_mp40" );
		}
		// Verrueckt's Kar98k by the stairs to the balcony was World at War's Springfield (World at War: 1238 63 130)
		else if ( map == "zombie_cod5_asylum" && t.zombie_weapon_upgrade == "zombie_kar98k" && DistanceSquared( t.origin, ( 1231, 58, 133 ) ) < 64 * 64 )
		{
			set_wall_weapon( t, "waw_springfield" );
		}
	}
}

set_wall_weapon( trig, weapon )
{
	LogPrint( "waw: wall " + trig.zombie_weapon_upgrade + " at " + trig.origin + " -> " + weapon + "\n" );
	trig.zombie_weapon_upgrade = weapon;
	if ( IsDefined( trig.target ) )
	{
		model = GetEnt( trig.target, "targetname" );
		if ( IsDefined( model ) )
		{
			model SetModel( GetWeaponModel( weapon ) );
		}
	}
}
