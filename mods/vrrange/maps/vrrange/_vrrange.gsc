#include maps\_utility;
#include common_scripts\utility;
#include maps\_zombiemode_utility;

// VR TEST RANGE MOD - NOT part of the original game. A plain room (mapkit layout vr_range, on Five's assets) with every
// zombies weapon of every loaded map on racks along the walls, free; god mode; points; and one zombie that stands
// where it spawns and comes back a moment after it dies. The launcher's "Weapon Test Range" starts it with every map's
// zone stacked on Five (bo1_mod_zones), so the racks hold Ascension's, Call of the Dead's, Shangri-La's, Moon's and
// Der Riese's weapons (the classic maps' guns are Der Riese's) besides Five's own (Kino's are Five's and Ascension's).
//
// Weapons from another map work as guns here; their map's own scripts (a wonder weapon's special effect on zombies,
// a special grenade's behaviour) are not running on Five, so those weapons fire but some don't do their trick.
//
// Dvars: vrrange_points (points at the start, default 500000), vrrange_dummy 0 (no zombie), vrrange_log 1 (the weapon
// list and every rack slot in games_mp.log).

main_end()
{
	if ( !IsDefined( bo1_mapkit_layout() ) || bo1_mapkit_layout() != "vr_range" )
	{
		return; // the mod is only for its own layout
	}
	// still inside maps\zombie_pentagon::main(), before its first wait: precache is allowed here
	vrrange_precache();
	level thread vrrange_main();
}


vrrange_log( msg )
{
	LogPrint( "vrrange: " + msg + "\n" );
}


// the player's weapons among every weapon in the loaded zones: the zombies (_zm) guns, their Pack-a-Punched versions,
// the wonder weapons and the special grenades; not the AI's, the perk bottles, the hands or a dual wield's left half
vrrange_wanted( name )
{
	skip = StrTok( "perk_bottle knuckle flourish syrette defaultweapon zombie_fists falling_hands death_hands _hands "
		+ "zombie_melee lh_zm lh_upgraded _dw_ gl_ ft_ mk_ dog_ _ai vending tesla_gun_powerup zombie_bowie zombie_sickle "
		+ "zombie_knife knife_ballistic_bowie knife_ballistic_sickle _quickrevive minigun_zm zombie_board zombie_tazer", " " );
	for ( i = 0; i < skip.size; i++ )
	{
		if ( IsSubStr( name, skip[i] ) )
		{
			return false;
		}
	}
	if ( GetSubStr( name, name.size - 3 ) == "_zm" )
	{
		return true;
	}
	// (Der Riese's and Kino's guns: zombie_kar98k, zombie_thompson, kar98k_scoped_zombie ...)
	if ( ( name.size > 7 && GetSubStr( name, 0, 7 ) == "zombie_" ) || ( name.size > 7 && GetSubStr( name, name.size - 7 ) == "_zombie" ) )
	{
		return true;
	}
	special = StrTok( "zombie_cymbal_monkey zombie_black_hole_bomb zombie_nesting_dolls zombie_quantum_bomb zombie_tesla_gun "
		+ "zombie_thundergun zombie_ray_gun zombie_m1911 zombie_colt", " " );
	for ( i = 0; i < special.size; i++ )
	{
		if ( name == special[i] )
		{
			return true;
		}
	}
	return false;
}


vrrange_precache()
{
	all = bo1_zmweaponlist();
	base = [];
	upgraded = [];
	for ( i = 0; i < all.size; i++ )
	{
		name = all[i];
		if ( !vrrange_wanted( name ) )
		{
			continue;
		}
		if ( IsSubStr( name, "upgraded" ) )
		{
			upgraded[upgraded.size] = name;
		}
		else
		{
			base[base.size] = name;
		}
	}
	// the plain guns first, then the Pack-a-Punched ones (each half in name order, as the engine sorted them)
	level.vrrange_weapons = [];
	for ( pass = 0; pass < 2; pass++ )
	{
		list = base;
		if ( pass == 1 )
		{
			list = upgraded;
		}
		for ( i = 0; i < list.size; i++ )
		{
			PrecacheItem( list[i] );
			model = GetWeaponModel( list[i] );
			if ( !IsDefined( model ) || model == "" )
			{
				continue; // nothing to put on a rack
			}
			PrecacheModel( model );
			w = SpawnStruct();
			w.name = list[i];
			w.model = model;
			level.vrrange_weapons[level.vrrange_weapons.size] = w;
		}
	}
	vrrange_log( "weapons " + level.vrrange_weapons.size + " (" + base.size + " plain, " + upgraded.size + " upgraded) of "
		+ all.size + " in the loaded zones" );
	if ( GetDvarInt( #"vrrange_log" ) > 0 )
	{
		for ( i = 0; i < level.vrrange_weapons.size; i++ )
		{
			vrrange_log( "weapon " + level.vrrange_weapons[i].name + " model " + level.vrrange_weapons[i].model );
		}
	}
}


vrrange_main()
{
	flag_wait( "all_players_connected" );
	flag_wait( "all_players_spawned" );

	// no rounds of zombies: the round's spawning waits for this flag; the first round never fills, so it never ends
	flag_clear( "spawn_zombies" );
	level.next_thief_round = 99999; // (Five's thief rounds)
	zombies = GetAiSpeciesArray( "axis", "all" );
	for ( i = 0; i < zombies.size; i++ )
	{
		zombies[i] DoDamage( zombies[i].health + 666, zombies[i].origin );
	}

	points = GetDvarInt( #"vrrange_points" );
	if ( points <= 0 )
	{
		points = 500000;
	}
	players = get_players();
	for ( i = 0; i < players.size; i++ )
	{
		players[i] thread vrrange_player( points );
	}
	level thread vrrange_late_players( points );

	vrrange_build_racks();
	if ( GetDvar( #"vrrange_dummy" ) != "0" )
	{
		level thread vrrange_dummy();
	}
	vrrange_log( "ready" );
}


vrrange_late_players( points )
{
	for ( ;; )
	{
		level waittill( "connected", player );
		player thread vrrange_player( points );
	}
}


// god mode (again after every spawn), the points, and full reserves every two seconds (the clips stay as they are:
// reloading is what gets tested)
vrrange_player( points )
{
	self endon( "disconnect" );
	if ( !IsDefined( self.sessionstate ) || self.sessionstate != "playing" )
	{
		self waittill( "spawned_player" );
	}
	self maps\_zombiemode_score::add_to_player_score( points );
	self thread vrrange_god();
	for ( ;; )
	{
		weapons = self GetWeaponsList();
		for ( i = 0; i < weapons.size; i++ )
		{
			self GiveMaxAmmo( weapons[i] );
		}
		wait( 2 );
	}
}


vrrange_god()
{
	self endon( "disconnect" );
	for ( ;; )
	{
		self EnableInvulnerability();
		self waittill_any( "spawned_player", "player_revived" );
	}
}


//-------------------------------------------------------------------------------
// racks: every weapon on the walls, side on, in rows a hand can reach (standing: 0.6 m to 1.8 m)
//-------------------------------------------------------------------------------

vrrange_slots()
{
	slots = [];
	floor = 16;
	heights = [];
	heights[0] = 26; // above the floor (inches)
	heights[1] = 44;
	heights[2] = 62;
	heights[3] = 80;
	step = 46; // along the wall: a rifle's length apart
	for ( h = 0; h < heights.size; h++ )
	{
		z = floor + heights[h];
		// the long walls (-y and +y), the near three-quarters (the far end has the machines and the zombie's backdrop)
		for ( x = -1660; x <= -760; x += step )
		{
			slots[slots.size] = vrrange_slot( ( x, 1903, z ), ( 0, 0, 0 ), ( 0, 1, 0 ) );
			slots[slots.size] = vrrange_slot( ( x, 3097, z ), ( 0, 180, 0 ), ( 0, -1, 0 ) );
		}
		// the near wall (-x), behind the start
		for ( y = 1950; y <= 3050; y += step )
		{
			slots[slots.size] = vrrange_slot( ( -1697, y, z ), ( 0, 270, 0 ), ( 1, 0, 0 ) );
		}
	}
	return slots;
}


vrrange_slot( origin, angles, inward )
{
	s = SpawnStruct();
	s.origin = origin;
	s.angles = angles;
	s.inward = inward;
	return s;
}


vrrange_build_racks()
{
	slots = vrrange_slots();
	count = level.vrrange_weapons.size;
	if ( count > slots.size )
	{
		vrrange_log( "racks: " + slots.size + " slots for " + count + " weapons; the last " + ( count - slots.size )
			+ " are left off" );
		count = slots.size;
	}
	for ( i = 0; i < count; i++ )
	{
		vrrange_rack_weapon( level.vrrange_weapons[i], slots[i] );
		if ( i % 20 == 19 )
		{
			wait( .05 ); // (spawning a few hundred entities over a few frames)
		}
	}
	vrrange_log( "racks: " + count + " weapons on " + slots.size + " slots" );
}


vrrange_rack_weapon( w, slot )
{
	model = Spawn( "script_model", slot.origin + vector_scale( slot.inward, 3 ) );
	model.angles = slot.angles;
	model SetModel( w.model );
	// the use area: from the floor up past the top row, a step out from the wall; the game's use picks the gun the
	// player looks at among the ones they stand at
	trig = Spawn( "trigger_radius_use", ( slot.origin[0], slot.origin[1], 16 ) + vector_scale( slot.inward, 20 ), 0, 26, 96 );
	trig SetCursorHint( "HINT_NOICON" );
	trig SetHintString( "Press ^3[{+activate}]^7 to take this weapon" );
	trig.weapon = w.name;
	trig.rack_model = model; // (not .model: a read-only entity field)
	trig thread vrrange_rack_think();
}


vrrange_rack_think()
{
	for ( ;; )
	{
		self waittill( "trigger", player );
		if ( !IsDefined( player ) || !IsPlayer( player ) || !IsAlive( player ) )
		{
			continue;
		}
		player vrrange_give( self.weapon );
		wait( .3 );
	}
}


// the weapon, free: a primary replaces the one in hand when the hands are full (two, three with Mule Kick); an offhand
// (grenade, monkey, mine) just goes in; then full ammo, and the player switches to it
vrrange_give( weapon )
{
	if ( self HasWeapon( weapon ) )
	{
		self GiveMaxAmmo( weapon );
		self SwitchToWeapon( weapon );
		return;
	}
	type = WeaponInventoryType( weapon );
	if ( type == "primary" )
	{
		primaries = self GetWeaponsListPrimaries();
		limit = 2;
		if ( self HasPerk( "specialty_additionalprimaryweapon" ) )
		{
			limit = 3;
		}
		if ( primaries.size >= limit )
		{
			current = self GetCurrentWeapon();
			taken = false;
			for ( i = 0; i < primaries.size; i++ )
			{
				if ( primaries[i] == current )
				{
					self TakeWeapon( current );
					taken = true;
					break;
				}
			}
			if ( !taken )
			{
				self TakeWeapon( primaries[0] );
			}
		}
	}
	self GiveWeapon( weapon, 0 );
	self GiveMaxAmmo( weapon );
	if ( type == "primary" )
	{
		self SwitchToWeapon( weapon );
	}
	vrrange_log( "gave " + weapon + " (" + type + ")" );
}


//-------------------------------------------------------------------------------
// the dummy: one zombie from the layout's spawner, held where it stands (linked to a point), back after it dies
//-------------------------------------------------------------------------------

vrrange_dummy()
{
	spawner = GetEnt( "range_zone_spawners", "targetname" );
	if ( !IsDefined( spawner ) )
	{
		vrrange_log( "dummy: no spawner" );
		return;
	}
	spot = spawner.origin;
	angles = spawner.angles;
	for ( ;; )
	{
		ai = spawn_zombie( spawner );
		if ( !IsDefined( ai ) )
		{
			wait( 1 );
			continue;
		}
		ai.ignore_enemy_count = true;
		ai.vrrange_dummy = true;
		while ( IsDefined( ai ) && !is_true( ai.zombie_init_done ) )
		{
			wait( .05 );
		}
		if ( !IsDefined( ai ) )
		{
			continue;
		}
		anchor = Spawn( "script_origin", spot );
		anchor.angles = angles;
		ai ForceTeleport( spot, angles );
		ai LinkTo( anchor );
		vrrange_log( "dummy up at " + spot + ", health " + ai.health );
		ai waittill( "death" );
		anchor Delete();
		vrrange_log( "dummy down" );
		wait( 1.5 );
	}
}
