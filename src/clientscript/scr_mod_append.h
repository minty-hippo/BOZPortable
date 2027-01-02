// BOZportable: script functions appended to retail scripts as they load (cscr_parser.cpp Scr_ModAppendSource). Our own
// code, not part of the original game. Called from the in-place rewrites in s_scrModSourcePatches.
#pragma once

// maps/_zombiemode_powerups.gsc: the host's power-up options (perk bottle in the regular drops, Pack-a-Punch power-up)
static const char *const kScrAppendPowerups = R"BOZGSC(
// ---------------------------------------------------------------------------------------------------------------------
// BOZportable (not part of the original game; appended to this script as it loads, src/clientscript/cscr_parser.cpp).
// Host options: bo1_pu_perkbottle 1 - the perk bottle (free_perk) joins the regular power-up drops and gives every
// player a random perk they do not have, also perks without a machine on the map (those whose icon the map has);
// bo1_pu_pap 1 - a Pack-a-Punch power-up (on maps with Pack-a-Punch): upgrades the grabber's gun.
// the last-stand pistol (called by maps/_zombiemode.gsc's last stand once it gave the pistol, patched in
// cscr_parser.cpp): returns its clip size. Mustang & Sally only when solo, or for a player who had it: anyone else
// gets the plain M1911 instead.
bo1lp()
{
	if ( self.laststandpistol == "m1911_upgraded_zm" && !is_true( self.hadpistol )
		&& ( !flag( "solo_game" ) || get_players().size > 1 ) )
	{
		self TakeWeapon( "m1911_upgraded_zm" );
		self.laststandpistol = "m1911_zm";
		self._special_solo_pistol_swap = 0;
		self GiveWeapon( self.laststandpistol );
	}
	return WeaponClipSize( self.laststandpistol );
}

// a player (a bot added from the menu, or a person) joining a match already under way: the game spawns a late
// joiner with maps/_zombiemode.gsc's spectator_respawn, which needs a respawn spot the round start gives only to the
// players already there. Without one the spawn failed half way (script errors), and the bot came in with no team and
// no health: downed, shot at as an enemy, and the health regen dividing by zero. Here it gets one next to a teammate
// who is playing, before the game spawns it.
bo1_latejoin_watch()
{
	for ( ;; )
	{
		// "connecting" comes before the game's own short waits in its connect code: "connected" resumes this only after
		// the spawn already ran
		level waittill( "connecting", player );
		if ( !IsDefined( player ) || IsDefined( player.spectator_respawn ) )
			continue;
		spot = undefined;
		players = get_players();
		for ( i = 0; i < players.size; i++ )
		{
			p = players[i];
			if ( !IsDefined( p ) || p == player || !IsDefined( p.sessionstate ) || p.sessionstate != "playing" )
				continue;
			if ( !IsDefined( spot ) || !p istestclient() )
				spot = p;
			if ( !p istestclient() )
				break;
		}
		if ( !IsDefined( spot ) )
			continue; // the match is starting: the round start places everyone
		s = SpawnStruct();
		s.origin = spot.origin;
		s.angles = spot.angles;
		player.spectator_respawn = s;
		logprint( "bo1_latejoin: " + player.name + " joins next to " + spot.name + "\n" );
		player thread bo1_latejoin_spawn();
	}
}

// the late joiner goes in as a spectator (until the round ends, in the original game): bring them into the match now,
// the way the round end brings spectators back (spectator_respawn, next to the team)
bo1_latejoin_spawn()
{
	self endon( "disconnect" );
	for ( i = 0; i < 80; i++ )
	{
		wait 0.25;
		if ( !IsDefined( self.sessionstate ) || self.sessionstate == "playing" )
			return;
		if ( self.sessionstate != "spectator" || !IsDefined( level.spawnPlayer ) )
			continue;
		if ( !IsDefined( level.custom_spawnPlayer ) )
			level.custom_spawnPlayer = maps\_zombiemode::spectator_respawn; // as the first round end sets it
		self [[ level.spawnPlayer ]]();
		logprint( "bo1_latejoin: " + self.name + " spawned (" + self.sessionstate + ", health " + self.health + ")\n" );
		return;
	}
}

// the round, sent to every player's game for their launcher's Discord status: when it changes, and again when someone
// joins (so a late joiner has it too)
bo1_round_report()
{
	last = -1;
	lastPlayers = -1;
	for ( ;; )
	{
		wait 2;
		if ( !IsDefined( level.round_number ) )
			continue;
		count = get_players().size;
		if ( level.round_number != last || count != lastPlayers )
		{
			bo1_round_all( level.round_number );
			last = level.round_number;
			lastPlayers = count;
		}
	}
}

bo1_pu_init()
{
	level thread bo1_latejoin_watch();
	level thread bo1_round_report();
	// the campaign's "get to cover" hint (maps/_gameskill.gsc) checks level vars zombies never sets, a script error
	// that ended the low-health overlay thread the first time a player was hurt: its own switch turns it off
	level.enable_cover_warning = false;
	if ( GetDvarInt( #"bo1_pu_perkbottle" ) == 1 )
	{
		level.bo1_pu_perks = bo1_pu_perk_pool();
		if ( level.bo1_pu_perks.size > 0 )
		{
			level.bo1_pu_perk = true;
			if ( IsDefined( level.zombie_include_powerups ) )
				level.zombie_include_powerups[ "free_perk" ] = true;
			if ( !IsDefined( level.zombie_powerups ) || !IsDefined( level.zombie_powerups[ "free_perk" ] ) )
				add_zombie_powerup( "free_perk", bo1_firstasset( "xmodel", "zombie_pickup_perk_bottle zombie_x2_icon" ), &"ZOMBIE_POWERUP_MAX_AMMO" );
			if ( IsDefined( level.zombie_powerups ) && IsDefined( level.zombie_powerups[ "free_perk" ] ) )
			{
				if ( !IsDefined( level.zombie_powerups[ "free_perk" ].only_affects_grabber ) )
					level.zombie_powerups[ "free_perk" ].only_affects_grabber = false;
				if ( !IsDefined( level.zombie_powerups[ "free_perk" ].any_team ) )
					level.zombie_powerups[ "free_perk" ].any_team = false;
				if ( !IsDefined( level.zombie_powerups[ "free_perk" ].zombie_grabbable ) )
					level.zombie_powerups[ "free_perk" ].zombie_grabbable = false;
			}
		}
	}
	if ( GetDvarInt( #"bo1_pu_pap" ) == 1 && GetEntArray( "zombie_vending_upgrade", "targetname" ).size > 0 )
	{
		level.bo1_pu_pap = true;
		if ( IsDefined( level.zombie_include_powerups ) )
			level.zombie_include_powerups[ "bo1_pap" ] = true;
		add_zombie_powerup( "bo1_pap", bo1_firstasset( "xmodel", "zombie_pickup_bonfire zombie_pickup_perk_bottle zombie_skull" ), &"ZOMBIE_POWERUP_MAX_AMMO" );
		if ( IsDefined( level.zombie_powerups ) && IsDefined( level.zombie_powerups[ "bo1_pap" ] ) )
		{
			level.zombie_powerups[ "bo1_pap" ].only_affects_grabber = true;
			level.zombie_powerups[ "bo1_pap" ].any_team = false;
			level.zombie_powerups[ "bo1_pap" ].zombie_grabbable = false;
		}
		// regular drops only: the special drop list's switch does not know it (it would be treated as "nothing")
		drops = [];
		for ( i = 0; i < level.zombie_special_drop_array.size; i++ )
			if ( level.zombie_special_drop_array[i] != "bo1_pap" )
				drops[ drops.size ] = level.zombie_special_drop_array[i];
		level.zombie_special_drop_array = drops;
	}
	println( "bo1 powerups: perk bottle " + IsDefined( level.bo1_pu_perk ) + ", pack-a-punch " + IsDefined( level.bo1_pu_pap ) );
	bo1_rp_init();
	bo1_pap_init();
	if ( GetDvarInt( #"bo1_boxtest" ) > 0 )
		level thread bo1_boxtest( GetDvarInt( #"bo1_boxtest" ) );
	if ( GetDvarInt( #"bo1_boxmodels" ) > 0 )
		level thread bo1_boxmodels();
	if ( GetDvarInt( #"bo1_perftest" ) > 0 )
		level thread bo1_perftest( GetDvarInt( #"bo1_perftest" ) );
	level thread bo1_nametest();
}

// test hook: +set bo1_perftest N: the first player stays at the spawn, facing the spawn view and then the opposite way
// in turn (N seconds each, 6 turns), for the renderer's frame statistics of each view
bo1_perftest( secs )
{
	wait 15;
	p = get_players()[0];
	p EnableInvulnerability();
	p.ignoreme = true;
	base = p GetPlayerAngles();
	for ( i = 0; i < 6; i++ )
	{
		yaw = base[1] + ( i % 2 ) * 180;
		p SetPlayerAngles( ( 0, yaw, 0 ) );
		println( "bo1_perftest: view " + ( i % 2 ) + " yaw " + yaw + " at " + p.origin );
		wait secs;
	}
	println( "bo1_perftest: done" );
}

// test hook: +set bo1_testrestart 1 logs the players' names, restarts once (as the pause menu's Restart does) and
// logs them again (names keep their punctuation across a restart)
bo1_nametest()
{
	if ( GetDvar( #"bo1_testrestart" ) == "" )
		return;
	flag_wait( "all_players_connected" );
	wait 10;
	players = get_players();
	for ( i = 0; i < players.size; i++ )
		logprint( "bo1_nametest: " + GetDvar( #"bo1_testrestart" ) + " name '" + players[i].playername + "'\n" );
	if ( GetDvar( #"bo1_testrestart" ) == "1" )
	{
		SetDvar( "bo1_testrestart", "2" );
		map_restart( false );
	}
}

// test hook: +set bo1_boxmodels 1 shows every box weapon's model (and its Pack-a-Punch model) in front of the first
// player one at a time, as the box's weapon spin does, logging each name first (a crash's last line names the model)
bo1_boxmodels()
{
	flag_wait( "all_players_connected" );
	wait 12;
	players = get_players();
	if ( players.size == 0 || !IsDefined( level.zombie_weapons ) )
		return;
	p = players[0];
	p.ignoreme = true;
	p EnableInvulnerability();
	eye = p.origin + ( 0, 0, 60 );
	fwd = AnglesToForward( p GetPlayerAngles() );
	spot = eye + vector_scale( fwd, 40 );
	names = GetArrayKeys( level.zombie_weapons );
	m = Spawn( "script_model", spot );
	n = 0;
	for ( i = 0; i < names.size; i++ )
	{
		list = [];
		list[0] = names[i];
		if ( IsDefined( level.zombie_weapons[ names[i] ].upgrade_name ) )
			list[1] = level.zombie_weapons[ names[i] ].upgrade_name;
		for ( j = 0; j < list.size; j++ )
		{
			model = GetWeaponModel( list[j] );
			if ( !IsDefined( model ) || model == "" )
				continue;
			logprint( "bo1_boxmodels: " + n + " " + list[j] + " model " + model + "\n" );
			m SetModel( model );
			ang = p GetPlayerAngles();
			m.angles = ( 0, ang[1] + 90, 0 );
			n++;
			wait 0.6;
		}
	}
	logprint( "bo1_boxmodels: done, " + n + " models\n" );
}

// test hook: +set bo1_boxtest N opens the mystery box N times with the first player standing at it (the crash hunt)
bo1_boxtest( n )
{
	flag_wait( "all_players_connected" );
	wait 12;
	players = get_players();
	if ( players.size == 0 || !IsDefined( level.chests ) )
		return;
	p = players[0];
	p.ignoreme = true;
	for ( k = 0; k < n; k++ )
	{
		chest = level.chests[ level.chest_index ];
		fwd = AnglesToRight( chest.angles );
		eye = chest.origin + vector_scale( fwd, 70 );
		p SetOrigin( eye );
		p SetPlayerAngles( VectorToAngles( chest.origin - eye ) );
		p maps\_zombiemode_score::add_to_player_score( 1000 );
		wait 1;
		logprint( "bo1_boxtest: open " + k + " chest " + level.chest_index + " at " + chest.origin + "\n" );
		chest notify( "trigger", p );
		wait 6;
		chest notify( "trigger", p );
		wait 4;
	}
	logprint( "bo1_boxtest: done\n" );
}

// ---------------------------------------------------------------------------------------------------------------------
// Random perk machine (Kino der Toten and Nacht der Untoten): 3000 points for a random perk the player does not have,
// from the perks the map can show (bo1_pu_perk_pool). It stands beside a wall buy (Nacht: the sawed-off on the top
// floor). bo1_randomperk 0 turns it off.
bo1_rp_init()
{
	map = GetDvar( #"mapname" );
	key = "";
	// where: next to a wall buy (Nacht, Kino), or against the wall a spot's direction reaches (bo1_machine_spot)
	if ( map == "zombie_cod5_prototype" )
		key = "sawed";
	else if ( map == "zombie_theater" )
		key = "m14";
	else
	{
		spot = bo1_machine_spot( "rp", map );
		if ( IsDefined( spot ) )
		{
			level.bo1_rp_spot = spot;
			key = "spot";
		}
	}
	if ( GetDvar( #"bo1_rp_weapon" ) != "" )
		key = GetDvar( #"bo1_rp_weapon" );
	if ( key == "" || GetDvar( #"bo1_randomperk" ) == "0" )
		return;
	level.bo1_rp_perks = bo1_pu_perk_pool();
	if ( level.bo1_rp_perks.size == 0 )
		return;
	// each perk's bottle (its drinking animation) where a loaded zone has it (the DLC asset zones bring the DLC ones)
	level.bo1_rp_bottles = [];
	for ( i = 0; i < level.bo1_rp_perks.size; i++ )
	{
		w = bo1_rp_bottle( level.bo1_rp_perks[i] );
		if ( w != "" && ( bo1_assetexists( "weapon", w ) || bo1_assetexists( "weaponfile", w ) ) )
		{
			PrecacheItem( w );
			level.bo1_rp_bottles[ level.bo1_rp_perks[i] ] = w;
		}
	}
	// the machine: the glass copy of Speed Cola's (made by the engine, db_registry.cpp), else the plain one
	level.bo1_rp_model = bo1_firstasset( "xmodel", "bo1_randomperk_vending zombie_vending_sleight_on zombie_vending_jugg_on zombie_vending_sleight zombie_pickup_perk_bottle" );
	if ( level.bo1_rp_model != "" )
		PrecacheModel( level.bo1_rp_model );
	level.bo1_rp_bottle_model = bo1_firstasset( "xmodel", "zombie_pickup_perk_bottle zombie_x2_icon" );
	if ( bo1_assetexists( "xmodel", level.bo1_rp_bottle_model ) )
		PrecacheModel( level.bo1_rp_bottle_model );
	PrecacheModel( "tag_origin" );
	// its effects: Five's number portal inside (the DLC asset zones bring it to every map), the numbers and coronas
	// streaming out, the perk machines' coloured lights cycling round it (its rainbow), a teleporter flash on a buy
	bo1_rp_fx( "bo1_rp_portal", "maps/zombie_moon/fx_moon_vril_glow maps/zombie/fx_zombie_teleporter_pad_glow" );
	bo1_rp_fx( "bo1_rp_numbers", "maps/zombie/fx_zombie_portal_nix_num_pp_fd maps/zombie/fx_zombie_portal_nix_num_pp maps/zombie/fx_zombie_portal_nix_num" );
	// the original main menu's red numbers, calm, filling the space round the machine (built by the game at map load
	// from the menu's digit materials: bo1_fx_builtin.cpp); maps without those materials keep Five's number bursts
	if ( GetDvar( #"bo1_rp_aura" ) != "0" && bo1_assetexists( "fx", "bo1/fx_rp_nix_aura" ) )
		level._effect[ "bo1_rp_aura" ] = loadfx( "bo1/fx_rp_nix_aura" );
	logprint( "bo1_rp: number aura " + IsDefined( level._effect[ "bo1_rp_aura" ] ) + "\n" );
	bo1_rp_fx( "bo1_rp_corona", "maps/zombie/fx_zombie_portal_corona_sm maps/zombie/fx_zombie_portal_corona_lg" );
	bo1_rp_fx( "bo1_rp_flash", "maps/zombie/fx_transporter_start maps/zombie/fx_transporter_beam" );
	level.bo1_rp_rainbow = [];
	colors = strtok( "misc/fx_zombie_cola_jugg_on maps/zombie/fx_zmb_cola_staminup_on misc/fx_zombie_cola_on misc/fx_zombie_cola_revive_on misc/fx_zombie_cola_arsenal_on misc/fx_zombie_cola_dtap_on", " " );
	for ( i = 0; i < colors.size; i++ )
		if ( bo1_assetexists( "fx", colors[i] ) )
			level.bo1_rp_rainbow[ level.bo1_rp_rainbow.size ] = loadfx( colors[i] );
	// a futuristic sound when it beams the perk in (Moon's teleporter beam, else Five's teleporter)
	level.bo1_rp_sound = bo1_firstasset( "sound", "evt_teleporter_beam_sfx evt_teleporter_go zmb_gersh_teleporter_out zmb_cha_ching" );
	level thread bo1_rp_spawn( key );
}

bo1_rp_fx( key, names )
{
	// tuning: +set <key> "<fx>" picks another effect, "none" none (bo1_rp_portal, bo1_rp_numbers, bo1_rp_corona,
	// bo1_rp_flash)
	if ( GetDvar( key ) == "none" )
		return;
	if ( GetDvar( key ) != "" )
		names = GetDvar( key );
	name = bo1_firstasset( "fx", names );
	if ( bo1_assetexists( "fx", name ) )
		level._effect[ key ] = loadfx( name );
}

bo1_rp_bottle( perk )
{
	switch ( perk )
	{
	case "specialty_armorvest":		return "zombie_perk_bottle_jugg";
	case "specialty_quickrevive":	return "zombie_perk_bottle_revive";
	case "specialty_fastreload":	return "zombie_perk_bottle_sleight";
	case "specialty_rof":			return "zombie_perk_bottle_doubletap";
	case "specialty_longersprint":	return "zombie_perk_bottle_marathon";
	case "specialty_flakjacket":	return "zombie_perk_bottle_nuke";
	case "specialty_deadshot":		return "zombie_perk_bottle_deadshot";
	case "specialty_additionalprimaryweapon":	return "zombie_perk_bottle_additionalprimaryweapon";
	}
	return "";
}

// the wall buy whose weapon name contains key, and the machine's spot beside it on the floor
bo1_rp_spawn( key )
{
	flag_wait( "all_players_connected" );
	wait 1;
	bo1_survey();
	if ( key == "spot" && IsDefined( level.bo1_rp_spot ) )
	{
		s = bo1_wall_spot( level.bo1_rp_spot, 22 + GetDvarFloat( #"bo1_rp_out" ), GetDvarFloat( #"bo1_rp_side" ) );
		if ( !IsDefined( s ) )
		{
			logprint( "bo1_rp: no wall from " + level.bo1_rp_spot.origin + " yaw " + level.bo1_rp_spot.yaw + "\n" );
			return;
		}
		bo1_rp_machine( s.origin, s.normal, "spot " + level.bo1_rp_spot.origin );
		return;
	}
	buys = GetEntArray( "weapon_upgrade", "targetname" );
	trig = undefined;
	for ( i = 0; i < buys.size; i++ )
	{
		if ( !IsDefined( buys[i].zombie_weapon_upgrade ) )
			continue;
		logprint( "bo1_rp: wall buy " + buys[i].zombie_weapon_upgrade + " at " + buys[i].origin + "\n" );
		if ( !IsDefined( trig ) && IsSubStr( buys[i].zombie_weapon_upgrade, key ) )
			trig = buys[i];
	}
	if ( !IsDefined( trig ) )
	{
		logprint( "bo1_rp: no wall buy with " + key + "\n" );
		return;
	}
	// the wall: the nearest of eight horizontal traces from the wall buy
	c = trig.origin;
	best = 99999;
	normal = ( 1, 0, 0 );
	wallPos = c;
	for ( a = 0; a < 360; a += 45 )
	{
		dir = AnglesToForward( ( 0, a, 0 ) );
		tr = BulletTrace( c, c + vector_scale( dir, 160 ), false, undefined );
		d = Distance( c, tr["position"] );
		if ( tr["fraction"] < 1 && d < best )
		{
			best = d;
			normal = tr["normal"];
			wallPos = tr["position"];
		}
	}
	normal = VectorNormalize( ( normal[0], normal[1], 0 ) );
	along = ( 0 - normal[1], normal[0], 0 );
	out = 22 + GetDvarFloat( #"bo1_rp_out" );
	// the floor in front of the wall buy: the machine should stand level with it
	refFloor = bo1_rp_floor( wallPos + vector_scale( normal, 40 ), c[2] + 20 );
	side = GetDvarFloat( #"bo1_rp_side" );
	pos = undefined;
	if ( side != 0 )
		pos = bo1_rp_level_spot( wallPos, normal, along, out, side, c[2] + 20 );
	else
	{
		// spots along the wall either side of the buy, nearest first: the first with a flat floor under the whole
		// machine, level with the buy's floor and room for it (Kino's m14: the old spot was a stair step below the
		// landing, whose edge then hid the machine's base)
		mags = [];
		mags[0] = 80;
		mags[1] = 65;
		mags[2] = 100;
		mags[3] = 120;
		mags[4] = 140;
		mags[5] = 55;
		offsets = [];
		for ( i = 0; i < mags.size; i++ )
		{
			offsets[ offsets.size ] = mags[i];
			offsets[ offsets.size ] = 0 - mags[i];
		}
		for ( i = 0; i < offsets.size && !IsDefined( pos ); i++ )
		{
			spot = bo1_rp_level_spot( wallPos, normal, along, out, offsets[i], c[2] + 20 );
			if ( IsDefined( spot ) && IsDefined( refFloor ) && ( spot[2] - refFloor > 6 || refFloor - spot[2] > 6 ) )
				spot = undefined;
			if ( IsDefined( spot ) )
			{
				side = offsets[i];
				pos = spot;
			}
		}
		if ( !IsDefined( pos ) )
		{
			// nowhere flat: the old choice (the side with more room), raised to the highest floor under it
			base = wallPos + vector_scale( normal, 30 );
			l = BulletTrace( base, base + vector_scale( along, 200 ), false, undefined );
			r = BulletTrace( base, base - vector_scale( along, 200 ), false, undefined );
			side = 80;
			if ( r["fraction"] > l["fraction"] )
				side = -80;
		}
	}
	if ( !IsDefined( pos ) )
	{
		pos = wallPos + vector_scale( normal, out ) + vector_scale( along, side );
		pos = ( pos[0], pos[1], bo1_rp_footprint_top( pos, normal, along, c[2] + 20 ) );
	}
	refText = "none";
	if ( IsDefined( refFloor ) )
		refText = "" + refFloor;
	logprint( "bo1_rp: spot " + side + " floor " + pos[2] + " (buy floor " + refText + ")\n" );
	bo1_rp_machine( pos, normal, trig.zombie_weapon_upgrade );
}

// the machine itself, standing at pos with its front along normal
bo1_rp_machine( pos, normal, what )
{
	ang = VectorToAngles( normal );
	yaw = ang[1] + 90 + GetDvarFloat( #"bo1_rp_yaw" ); // the vending models face their +y
	pool = "";
	for ( i = 0; i < level.bo1_rp_perks.size; i++ )
		pool = pool + " " + level.bo1_rp_perks[i];
	logprint( "bo1_rp: perks" + pool + "\n" );
	logprint( "bo1_rp: machine for " + what + " at " + pos + " yaw " + yaw + " model " + level.bo1_rp_model + "\n" );
	if ( level.bo1_rp_model != "" )
	{
		m = Spawn( "script_model", pos );
		m.angles = ( 0, yaw, 0 );
		m SetModel( level.bo1_rp_model );
		if ( level.bo1_rp_model == "zombie_pickup_perk_bottle" )
		{
			m.origin = pos + ( 0, 0, 48 );
			m thread bo1_rp_spin();
		}
		level.bo1_rp_machine = m;
		m thread bo1_rp_effects( pos, normal );
	}
	// power: on the maps with a power switch it sells only once the power is on (Shi No Numa has none: every map
	// has the flag, not every map sets it)
	needsPower = bo1_map_has_power();
	// the triggers stand at the machine's front at mid height: the prompt needs a clear line from the player's eye to
	// the trigger (at the machine's base, inside the model, it showed only from a few angles)
	tpos = pos + vector_scale( normal, 24 ) + ( 0, 0, 36 );
	use = Spawn( "trigger_radius_use", tpos, 0, 64, 96 );
	use SetCursorHint( "HINT_NOICON" );
	hint = "Hold ^3[{+activate}]^7 for a Random Perk [Cost: 3000]";
	// what a player who can't buy any more sees instead (each player gets the trigger that fits them)
	full = Spawn( "trigger_radius_use", tpos, 0, 64, 96 );
	full SetCursorHint( "HINT_NOICON" );
	full SetHintString( "Perk limit reached: you can't buy any more perks" );
	level.bo1_rp_full = full;
	every = Spawn( "trigger_radius_use", tpos, 0, 64, 96 );
	every SetCursorHint( "HINT_NOICON" );
	every SetHintString( "You already have every perk" );
	level thread bo1_rp_hints( use, full, every );
	if ( GetDvarInt( #"bo1_rp_test" ) == 1 )
		level thread bo1_rp_viewtest( pos, normal );
	if ( needsPower )
	{
		use SetHintString( "You must turn on the power first!" );
		flag_wait( "power_on" );
	}
	use SetHintString( hint );
	level notify( "bo1_rp_powered" );
	full thread bo1_rp_denied();
	every thread bo1_rp_denied();
	for (;;)
	{
		use waittill( "trigger", player );
		if ( !IsDefined( player ) || !IsPlayer( player ) || player.sessionstate == "spectator" )
			continue;
		if ( player maps\_laststand::player_is_in_laststand() || player is_drinking() )
			continue;
		if ( !IsDefined( player.num_perks ) )
			player.num_perks = 0;
		perks = bo1_perk_choices( player, level.bo1_rp_perks );
		if ( perks.size == 0 || player.num_perks >= bo1_perklimit() )
		{
			player thread bo1_rp_disappointed();
			wait 0.5;
			continue;
		}
		if ( player.score < 3000 || IsDefined( player.bo1_rp_busy ) )
		{
			player PlaySound( "zmb_no_cha_ching" );
			wait 0.5;
			continue;
		}
		player maps\_zombiemode_score::minus_to_player_score( 3000 );
		player PlaySound( "zmb_cha_ching" );
		perks = array_randomize( perks );
		player thread bo1_rp_buy( perks[0], pos, normal );
		wait 0.5;
	}
}

// which of the machine's triggers each player sees: the purchase while they can still get a perk from it, else why
// they can't (the perk limit, or every perk already)
bo1_rp_hints( use, full, every )
{
	for (;;)
	{
		players = get_players();
		for ( i = 0; i < players.size; i++ )
		{
			p = players[i];
			if ( !IsDefined( p.num_perks ) )
				p.num_perks = 0;
			state = 0;
			if ( p.num_perks >= bo1_perklimit() )
				state = 1;
			else if ( bo1_perk_choices( p, level.bo1_rp_perks ).size == 0 )
				state = 2;
			if ( !IsDefined( p.bo1_rp_state ) || p.bo1_rp_state != state )
			{
				p.bo1_rp_state = state;
				use SetInvisibleToPlayer( p, state != 0 );
				full SetInvisibleToPlayer( p, state != 1 );
				every SetInvisibleToPlayer( p, state != 2 );
			}
		}
		wait 0.5;
	}
}

// a "can't buy" trigger used: the refusal and the character's disappointed line
bo1_rp_denied()
{
	for (;;)
	{
		self waittill( "trigger", player );
		if ( IsDefined( player ) && IsPlayer( player ) && player.sessionstate != "spectator" )
			player thread bo1_rp_disappointed();
		wait 0.5;
	}
}

// the refusal sound and the character's disappointed line (their "this gun is junk" lines from the mystery box), at
// most every few seconds
bo1_rp_disappointed()
{
	self PlaySound( "zmb_no_cha_ching" );
	if ( IsDefined( self.bo1_rp_sighed ) && GetTime() - self.bo1_rp_sighed < 6000 )
		return;
	self.bo1_rp_sighed = GetTime();
	index = 0;
	if ( IsDefined( self.entity_num ) )
		index = self.entity_num % 4;
	alias = "vox_plr_" + index + "_wpck_crappy_" + RandomInt( 5 );
	wait 0.4;
	if ( IsDefined( self ) && bo1_assetexists( "sound", alias ) )
		self PlaySound( alias );
	logprint( "bo1_rp: " + self.playername + " can't buy more perks (" + alias + ")\n" );
}

// the perks a player can be given: those they lack. Solo Quick Revive (an extra life) on a map without its machine
// goes three times, as the machine does before it leaves (bo1_perk_give)
bo1_perk_choices( player, pool )
{
	perks = [];
	soloRevive = bo1_solo() && !IsDefined( GetEnt( "specialty_quickrevive", "script_noteworthy" ) );
	for ( i = 0; i < pool.size; i++ )
	{
		if ( player HasPerk( pool[i] ) )
			continue;
		if ( soloRevive && pool[i] == "specialty_quickrevive" && IsDefined( level.solo_lives_given ) && level.solo_lives_given >= 3 )
			continue;
		perks[ perks.size ] = pool[i];
	}
	return perks;
}

// a perk from the random perk machine or the perk bottle. Solo Quick Revive where the map has no Quick Revive machine
// (Nacht): the perk scripts' solo rules move that machine away (give_perk -> solo_revive_buy_trigger_move), so it is
// given here instead with what the machine's solo setup does: the solo game rules and one extra life.
bo1_perk_give( perk, bought )
{
	if ( perk != "specialty_quickrevive" || !bo1_solo() || IsDefined( GetEnt( "specialty_quickrevive", "script_noteworthy" ) ) )
	{
		self maps\_zombiemode_perks::give_perk( perk, bought );
		return;
	}
	if ( IsDefined( level.flag ) && IsDefined( level.flag["solo_game"] ) && !flag( "solo_game" ) )
		flag_set( "solo_game" );
	if ( !IsDefined( level.solo_lives_given ) )
		level.solo_lives_given = 0;
	self SetPerk( perk );
	if ( !IsDefined( self.num_perks ) )
		self.num_perks = 0;
	self.num_perks++;
	if ( is_true( bought ) )
		self thread maps\_zombiemode_audio::perk_vox( perk );
	self.lives = 1;
	level.solo_lives_given++;
	self maps\_zombiemode_perks::perk_hud_create( perk );
	if ( IsDefined( self.stats ) && IsDefined( self.stats["perks"] ) )
		self.stats["perks"]++;
	self thread maps\_zombiemode_perks::perk_think( perk );
	logprint( "bo1_perk: solo Quick Revive for " + self.playername + " (extra life " + level.solo_lives_given + " of 3)\n" );
}

// the glass machine's effects: the portal inside, numbers and coronas streaming out, and a slow rainbow of the perk
// machines' lights round it
bo1_rp_effects( pos, normal )
{
	self endon( "death" );
	// dark until the power is on (bo1_rp_spawn says when; Nacht at once)
	level waittill( "bo1_rp_powered" );
	centre = pos + ( 0, 0, 44 ) + vector_scale( normal, 2 );
	if ( IsDefined( level._effect["bo1_rp_portal"] ) )
	{
		portal = Spawn( "script_model", centre );
		portal.angles = VectorToAngles( normal );
		portal SetModel( "tag_origin" );
		wait 0.5;
		PlayFXOnTag( level._effect["bo1_rp_portal"], portal, "tag_origin" );
	}
	level thread bo1_rp_coronas( self, centre, normal );
	level thread bo1_rp_numbers( self, pos );
	if ( level.bo1_rp_rainbow.size == 0 )
		return;
	prev = undefined;
	for ( c = 0;; c = ( c + 1 ) % level.bo1_rp_rainbow.size )
	{
		// behind the machine at its middle (between it and the wall): it lights the machine evenly from the back
		glow = Spawn( "script_model", pos + ( 0, 0, 46 ) - vector_scale( normal, 12 ) );
		glow.angles = VectorToAngles( normal );
		glow SetModel( "tag_origin" );
		wait 0.05;
		PlayFXOnTag( level.bo1_rp_rainbow[c], glow, "tag_origin" );
		wait 0.6; // overlapping the last colour for a blend
		if ( IsDefined( prev ) )
			prev Delete();
		prev = glow;
		wait 0.9;
	}
}

// the numbers round the machine: the menu-style aura when this map can build it (above), else Five's number stream as
// brief bursts at its sides and top in turn, about three a second (the
// emitter is wall-sized: a burst emits for a fifth of a second, a few numbers that drift off the machine and fade)
bo1_rp_numbers( machine, pos )
{
	machine endon( "death" );
	if ( IsDefined( level._effect["bo1_rp_aura"] ) )
	{
		// one looping effect that keeps the area round the machine filled (the digits spawn, fade and drift on their
		// own) for as long as its tag stays
		aura = Spawn( "script_model", pos );
		aura.angles = ( 0, machine.angles[1], 0 );
		aura SetModel( "tag_origin" );
		wait 0.1;
		PlayFXOnTag( level._effect["bo1_rp_aura"], aura, "tag_origin" );
		logprint( "bo1_rp: number aura playing at " + pos + "\n" );
		return;
	}
	if ( !IsDefined( level._effect["bo1_rp_numbers"] ) )
		return;
	fwd = AnglesToForward( ( 0, machine.angles[1] - 90, 0 ) ); // the machine's front (its model faces its +y)
	side = ( 0 - fwd[1], fwd[0], 0 );
	for ( i = 0;; i++ )
	{
		k = i % 4;
		if ( k == 0 )
			spot = pos + vector_scale( side, 20 ) + ( 0, 0, RandomFloatRange( 20, 80 ) );
		else if ( k == 1 )
			spot = pos - vector_scale( side, 20 ) + ( 0, 0, RandomFloatRange( 20, 80 ) );
		else if ( k == 2 )
			spot = pos + vector_scale( side, RandomFloatRange( -16, 16 ) ) + ( 0, 0, 92 );
		else
			spot = pos + vector_scale( side, RandomFloatRange( -18, 18 ) ) + vector_scale( fwd, 12 ) + ( 0, 0, RandomFloatRange( 10, 90 ) );
		level thread bo1_rp_number_at( spot, 0.2 );
		wait 0.35;
	}
}

bo1_rp_number_at( spot, secs )
{
	puff = Spawn( "script_model", spot );
	puff SetModel( "tag_origin" );
	wait 0.05;
	PlayFXOnTag( level._effect["bo1_rp_numbers"], puff, "tag_origin" );
	wait secs;
	puff Delete();
}

bo1_rp_number_puff( pos, secs )
{
	if ( !IsDefined( level._effect["bo1_rp_numbers"] ) )
		return;
	puff = Spawn( "script_model", pos + ( 0, 0, 60 ) );
	puff SetModel( "tag_origin" );
	wait 0.05;
	PlayFXOnTag( level._effect["bo1_rp_numbers"], puff, "tag_origin" );
	wait secs;
	puff Delete();
}

bo1_rp_coronas( machine, centre, normal )
{
	machine endon( "death" );
	if ( !IsDefined( level._effect["bo1_rp_corona"] ) )
		return;
	for (;;)
	{
		PlayFX( level._effect["bo1_rp_corona"], centre + ( RandomFloatRange( -10, 10 ), RandomFloatRange( -10, 10 ), RandomFloatRange( -24, 24 ) ), normal );
		wait RandomFloatRange( 1.5, 3.0 );
	}
}

// a buy: the machine beams the bottle in (its flash and sound, the bottle rising in the glass), then the drink
bo1_rp_buy( perk, pos, normal )
{
	self endon( "disconnect" );
	self.bo1_rp_busy = true;
	centre = pos + ( 0, 0, 30 ) + vector_scale( normal, 2 );
	if ( IsDefined( level.bo1_rp_sound ) && level.bo1_rp_sound != "" )
		PlaySoundAtPosition( level.bo1_rp_sound, centre );
	if ( IsDefined( level._effect["bo1_rp_flash"] ) )
		PlayFX( level._effect["bo1_rp_flash"], pos + vector_scale( normal, 2 ) );
	level thread bo1_rp_number_puff( pos, 1.0 );
	if ( bo1_assetexists( "xmodel", level.bo1_rp_bottle_model ) )
	{
		bottle = Spawn( "script_model", centre );
		bottle SetModel( level.bo1_rp_bottle_model );
		bottle.angles = VectorToAngles( normal );
		bottle MoveTo( centre + ( 0, 0, 24 ), 1.2, 0.2, 0.4 );
		bottle RotateYaw( 540, 1.2 );
		wait 1.3;
		bottle Delete();
	}
	else
	{
		wait 1.0;
	}
	self.bo1_rp_busy = undefined;
	self bo1_rp_give( perk );
}

bo1_rp_spin()
{
	self endon( "death" );
	for (;;)
	{
		self RotateYaw( 360, 4 );
		wait 4;
	}
}

// the perk with its bottle's drinking animation where the map has the bottle (as the machines give it)
bo1_rp_give( perk )
{
	self endon( "disconnect" );
	if ( IsDefined( level.bo1_rp_bottles[ perk ] ) && !self maps\_laststand::player_is_in_laststand() )
	{
		gun = self maps\_zombiemode_perks::perk_give_bottle_begin( perk );
		self waittill_any( "fake_death", "death", "player_downed", "weapon_change_complete" );
		self maps\_zombiemode_perks::perk_give_bottle_end( gun, perk );
		if ( self maps\_laststand::player_is_in_laststand() || is_true( self.intermission ) )
			return;
	}
	if ( self HasPerk( perk ) )
		return;
	self bo1_perk_give( perk, true );
	logprint( "bo1_rp: " + self.playername + " got " + perk + "\n" );
}

// test hook: +set bo1_rp_test 1 puts the first player in front of the machine, with points, and buys twice
// the floor height under a point (a trace down from height top), or undefined
// the maps whose power switch sets power_on (the others never set the flag _zombiemode makes on every map)
bo1_map_has_power()
{
	map = GetDvar( #"mapname" );
	if ( map != "zombie_theater" && map != "zombie_cod5_asylum" && map != "zombie_cod5_factory" )
		return false;
	return IsDefined( level.flag ) && IsDefined( level.flag["power_on"] );
}

// where a machine stands on a map: a spot in the room (origin, a few feet up) and the direction of the wall it stands
// against (yaw); +set bo1_<what>_spot "x y z" and bo1_<what>_spotyaw <yaw> put it elsewhere (what: rp, pap)
bo1_machine_spot( what, map )
{
	s = undefined;
	if ( what == "rp" )
	{
		// Verrueckt: the back room's closet by Quick Revive; Shi No Numa: the second room upstairs; Der Riese: the
		// end of the tunnel by Quick Revive
		if ( map == "zombie_cod5_asylum" )
			s = bo1_spot( ( 1280, 480, 100 ), 0 ); // (the closet behind Quick Revive's wall: its east wall)
		else if ( map == "zombie_cod5_sumpf" )
			s = bo1_spot( ( 10200, 1240, -480 ), 180 ); // (the north wing upstairs: its west wall, clear of the window and bed)
		else if ( map == "zombie_cod5_factory" )
			s = bo1_spot( ( -600, -2250, 200 ), 90 ); // (the tunnel west of Quick Revive: its north end)
	}
	else if ( what == "pap" )
	{
		// Nacht: the wall across from the random perk machine; Verrueckt: the power switch's room; Shi No Numa: the
		// ground floor of the starting hut, its middle, against the wall across from the box's room
		if ( map == "zombie_cod5_prototype" )
			s = bo1_spot( ( -100, 164, 190 ), 180 ); // (straight across is a wide window: the wall south of it)
		else if ( map == "zombie_cod5_asylum" )
			s = bo1_spot( ( -410, -100, 305 ), 90 ); // (the power room's north wall, clear of its door and desks)
		else if ( map == "zombie_cod5_sumpf" )
			s = bo1_spot( ( 10500, 700, -610 ), 0 ); // (the hut's middle section: its outer east wall)
	}
	text = GetDvar( "bo1_" + what + "_spot" );
	if ( text != "" )
	{
		c = StrTok( text, ", " );
		if ( c.size >= 3 )
			s = bo1_spot( ( float( c[0] ), float( c[1] ), float( c[2] ) ), GetDvarFloat( "bo1_" + what + "_spotyaw" ) );
	}
	return s;
}

bo1_spot( origin, yaw )
{
	s = SpawnStruct();
	s.origin = origin;
	s.yaw = yaw;
	return s;
}

// where a machine stands against the wall a spot's direction reaches: its floor position and its front (the wall's
// normal); side slides it along the wall
bo1_wall_spot( spot, out, side )
{
	dir = AnglesToForward( ( 0, spot.yaw, 0 ) );
	tr = BulletTrace( spot.origin, spot.origin + vector_scale( dir, 800 ), false, undefined );
	if ( tr["fraction"] >= 1 )
		return undefined;
	normal = VectorNormalize( ( tr["normal"][0], tr["normal"][1], 0 ) );
	along = ( 0 - normal[1], normal[0], 0 );
	pos = tr["position"] + vector_scale( normal, out ) + vector_scale( along, side );
	pos = ( pos[0], pos[1], bo1_rp_footprint_top( pos, normal, along, spot.origin[2] ) );
	r = SpawnStruct();
	r.origin = pos;
	r.normal = normal;
	return r;
}

// +set bo1_survey "x,y,z|x,y,z|...": for placing machines, each spot's walls (16 directions: distance, normal), floor and
// ceiling in the log, and four screenshots from it (survey_<n>_<yaw>)
bo1_survey()
{
	text = GetDvar( #"bo1_survey" );
	if ( text == "" || text == "0" || IsDefined( level.bo1_surveyed ) )
		return;
	level.bo1_surveyed = true;
	spots = StrTok( text, "|" );
	players = get_players();
	p = players[0];
	p EnableInvulnerability();
	p.ignoreme = true;
	for ( i = 0; i < spots.size; i++ )
	{
		c = StrTok( spots[i], "," );
		if ( c.size < 3 )
			continue;
		o = ( float( c[0] ), float( c[1] ), float( c[2] ) );
		floorZ = bo1_rp_floor( o, o[2] );
		up = BulletTrace( o, o + ( 0, 0, 400 ), false, undefined );
		line = "bo1_survey " + i + " at " + o + " floor ";
		if ( IsDefined( floorZ ) )
			line = line + floorZ;
		else
			line = line + "-";
		line = line + " ceiling " + up["position"][2] + ":";
		for ( a = 0; a < 360; a += 22.5 )
		{
			tr = BulletTrace( o, o + vector_scale( AnglesToForward( ( 0, a, 0 ) ), 1500 ), false, undefined );
			n = tr["normal"];
			line = line + " " + a + "=" + int( Distance( o, tr["position"] ) ) + "(" + int( n[0] * 100 ) + "," + int( n[1] * 100 ) + ")";
		}
		logprint( line + "\n" );
		eye = o;
		if ( IsDefined( floorZ ) )
			eye = ( o[0], o[1], floorZ );
		for ( a = 0; a < 360; a += 90 )
		{
			p SetOrigin( eye );
			p SetPlayerAngles( ( 10, a, 0 ) );
			wait 0.6;
			bo1_shot( "survey_" + i + "_" + a );
			wait 0.6;
		}
	}
	logprint( "bo1_survey: done\n" );
	bo1_gridscan();
}

// +set bo1_gridscan "x0,y0,x1,y1,z,step[|...]": a floor plan around a spot, for placing machines - each cell '#' where a wall
// stands between it and the next cell east or north at height z, '.' where none does; rows from the north
// (y1) down, columns from the west (x0), in the log as bo1_grid lines
bo1_gridscan()
{
	text = GetDvar( #"bo1_gridscan" );
	if ( text == "" || text == "0" )
		return;
	areas = StrTok( text, "|" );
	for ( i = 0; i < areas.size; i++ )
		bo1_gridscan_area( areas[i] );
}

bo1_gridscan_area( text )
{
	c = StrTok( text, "," );
	if ( c.size < 6 )
		return;
	x0 = float( c[0] );
	y0 = float( c[1] );
	x1 = float( c[2] );
	y1 = float( c[3] );
	z = float( c[4] );
	st = float( c[5] );
	logprint( "bo1_grid: x " + x0 + ".." + x1 + " y " + y1 + ".." + y0 + " z " + z + " step " + st + "\n" );
	n = 0;
	for ( y = y1; y >= y0; y -= st )
	{
		row = "";
		for ( x = x0; x <= x1; x += st )
		{
			// a wall between this cell and the next one east or north (sideways traces also meet models, which a
			// probe starting inside them doesn't)
			te = BulletTrace( ( x, y, z ), ( x + st, y, z ), false, undefined );
			tn = BulletTrace( ( x, y, z ), ( x, y + st, z ), false, undefined );
			if ( te["fraction"] < 1 || tn["fraction"] < 1 )
				row = row + "#";
			else
				row = row + ".";
			n++;
			if ( n % 80 == 0 )
				wait 0.05;
		}
		logprint( "bo1_grid " + int( y ) + " " + row + "\n" );
	}
	logprint( "bo1_grid: done\n" );
}

// bo1_pap_machine 1: a Pack-a-Punch machine on the World at War maps Black Ops left without one (Nacht, Verrueckt, Shi No
// Numa), run by the original scripts' own Pack-a-Punch (_zombiemode_perks::vending_weapon_upgrade). The machine's model
// and the knuckle crack are in Black Ops' common zone. Precached here, while the level loads; placed once the players
// are in.
bo1_pap_init()
{
	if ( GetDvarInt( #"bo1_pap_machine" ) != 1 || GetEntArray( "zombie_vending_upgrade", "targetname" ).size > 0 )
		return;
	spot = bo1_machine_spot( "pap", GetDvar( #"mapname" ) );
	if ( !IsDefined( spot ) )
		return;
	if ( !bo1_assetexists( "xmodel", "zombie_vending_packapunch_on" ) || !bo1_assetexists( "weaponfile", "zombie_knuckle_crack" ) )
	{
		logprint( "bo1_pap: the machine's model or the knuckle crack isn't loaded\n" );
		return;
	}
	PrecacheModel( "zombie_vending_packapunch_on" );
	PrecacheItem( "zombie_knuckle_crack" );
	PrecacheString( &"ZOMBIE_PERK_PACKAPUNCH" );
	PrecacheString( &"ZOMBIE_GET_UPGRADED" );
	PrecacheString( &"ZOMBIE_NEED_POWER" );
	// the upgrade's burst (the Pack-a-Punch maps' own effect, else the Ray Gun's)
	if ( !IsDefined( level._effect ) )
		level._effect = [];
	if ( !IsDefined( level._effect[ "packapunch_fx" ] ) )
		level._effect[ "packapunch_fx" ] = loadfx( bo1_firstasset( "fx", "maps/zombie/fx_zombie_packapunch weapon/muzzleflashes/fx_raygun_world" ) );
	if ( !IsDefined( level.packapunch_timeout ) )
		level.packapunch_timeout = 15;
	level thread bo1_pap_spawn( spot );
}

bo1_pap_spawn( spot )
{
	flag_wait( "all_players_connected" );
	wait 1;
	bo1_survey();
	s = bo1_wall_spot( spot, 24 + GetDvarFloat( #"bo1_pap_out" ), GetDvarFloat( #"bo1_pap_side" ) );
	if ( !IsDefined( s ) )
	{
		logprint( "bo1_pap: no wall from " + spot.origin + " yaw " + spot.yaw + "\n" );
		return;
	}
	pos = s.origin;
	normal = s.normal;
	ang = VectorToAngles( normal );
	// the machine's front is its -y (as the Pack-a-Punch maps place theirs)
	m = Spawn( "script_model", pos );
	m.angles = ( 0, ang[1] + 90 + GetDvarFloat( #"bo1_pap_yaw" ), 0 );
	m SetModel( "zombie_vending_packapunch_on" );
	m.targetname = "bo1_pap_machine";
	trig = Spawn( "trigger_radius_use", pos + vector_scale( normal, 20 ) + ( 0, 0, 40 ), 0, 48, 80 );
	trig.targetname = "zombie_vending_upgrade";
	trig.target = "bo1_pap_machine";
	trig thread maps\_zombiemode_perks::vending_weapon_upgrade();
	logprint( "bo1_pap: machine at " + pos + " yaw " + m.angles[1] + " (spot " + spot.origin + " yaw " + spot.yaw + ")\n" );
	if ( GetDvarInt( #"bo1_pap_test" ) == 1 )
		level thread bo1_pap_viewtest( pos, normal );
	// on Verrueckt it needs the power; Nacht and Shi No Numa have none to turn on
	if ( bo1_map_has_power() && GetDvarInt( #"bo1_pap_testpower" ) != 1 )
		flag_wait( "power_on" );
	else
		wait 0.5;
	m PlaySound( "zmb_perks_power_on" );
	level notify( "Pack_A_Punch_on" );
	logprint( "bo1_pap: on\n" );
}

// bo1_pap_test 1: the player in front of the machine, screenshots, then an upgrade of the gun in hand
bo1_pap_viewtest( pos, normal )
{
	wait 6;
	players = get_players();
	p = players[0];
	p EnableInvulnerability();
	p.ignoreme = true;
	for ( i = 0; i < 3; i++ )
	{
		front = VectorToAngles( normal );
		dir = AnglesToForward( ( 0, front[1] + ( i - 1 ) * 35, 0 ) );
		eye = pos + vector_scale( dir, 110 );
		p SetOrigin( ( eye[0], eye[1], pos[2] ) );
		p SetPlayerAngles( VectorToAngles( ( pos + ( 0, 0, 40 ) ) - ( eye + ( 0, 0, 60 ) ) ) );
		wait 1;
		bo1_shot( "pap_view_" + i );
		wait 0.5;
	}
	// stand at the trigger and use it: the gun goes in, and comes out upgraded
	p SetOrigin( pos + vector_scale( normal, 45 ) );
	p SetPlayerAngles( VectorToAngles( ( pos + ( 0, 0, 40 ) ) - ( pos + vector_scale( normal, 45 ) + ( 0, 0, 60 ) ) ) );
	p maps\_zombiemode_score::add_to_player_score( 10000 );
	wait 1;
	before = p GetCurrentWeapon();
	trig = GetEnt( "zombie_vending_upgrade", "targetname" );
	trig notify( "trigger", p );
	wait 1.5;
	bo1_shot( "pap_in" );
	wait 4;
	bo1_shot( "pap_ready" );
	trig notify( "trigger", p );
	wait 2;
	bo1_shot( "pap_out" );
	logprint( "bo1_pap_test: " + before + " -> " + p GetCurrentWeapon() + ", score " + p.score + "\n" );
}

bo1_rp_floor( p, top )
{
	tr = BulletTrace( ( p[0], p[1], top ), ( p[0], p[1], top - 300 ), false, undefined );
	if ( tr["fraction"] >= 1 )
		return undefined;
	return tr["position"][2];
}

// the highest floor under the machine's footprint (its centre and four corners, ~30 units square)
bo1_rp_footprint_top( pos, normal, along, top )
{
	best = undefined;
	for ( i = 0; i < 5; i++ )
	{
		p = pos;
		if ( i > 0 )
		{
			sx = 1;
			sy = 1;
			if ( i == 2 || i == 3 )
				sx = -1;
			if ( i == 3 || i == 4 )
				sy = -1;
			p = pos + vector_scale( along, 15 * sx ) + vector_scale( normal, 15 * sy );
		}
		z = bo1_rp_floor( p, top );
		if ( IsDefined( z ) && ( !IsDefined( best ) || z > best ) )
			best = z;
	}
	if ( !IsDefined( best ) )
		return pos[2];
	return best;
}

// a spot along the wall for the machine: its floor height when the floor under its whole footprint is flat (within
// 3 units) and nothing stands in the way between it and the buy, else undefined
bo1_rp_level_spot( wallPos, normal, along, out, side, top )
{
	pos = wallPos + vector_scale( normal, out ) + vector_scale( along, side );
	lo = undefined;
	hi = undefined;
	for ( i = 0; i < 5; i++ )
	{
		p = pos;
		if ( i > 0 )
		{
			sx = 1;
			sy = 1;
			if ( i == 2 || i == 3 )
				sx = -1;
			if ( i == 3 || i == 4 )
				sy = -1;
			p = pos + vector_scale( along, 15 * sx ) + vector_scale( normal, 15 * sy );
		}
		z = bo1_rp_floor( p, top );
		if ( !IsDefined( z ) )
			return undefined;
		if ( !IsDefined( lo ) || z < lo )
			lo = z;
		if ( !IsDefined( hi ) || z > hi )
			hi = z;
	}
	if ( hi - lo > 3 )
		return undefined;
	// room: clear from the buy's front to the spot at waist and head height, and nothing overhead
	from = wallPos + vector_scale( normal, out );
	for ( h = 30; h <= 70; h += 40 )
	{
		tr = BulletTrace( ( from[0], from[1], hi + h ), ( pos[0], pos[1], hi + h ) + vector_scale( along, 18 * sign_of( side ) ), false, undefined );
		if ( tr["fraction"] < 1 )
			return undefined;
	}
	tr = BulletTrace( ( pos[0], pos[1], hi + 4 ), ( pos[0], pos[1], hi + 100 ), false, undefined );
	if ( tr["fraction"] < 1 )
		return undefined;
	return ( pos[0], pos[1], hi );
}

sign_of( v )
{
	if ( v < 0 )
		return -1;
	return 1;
}

bo1_rp_viewtest( pos, normal )
{
	// +set bo1_rp_testpower 1: the power on at once (to see the powered machine)
	if ( GetDvarInt( #"bo1_rp_testpower" ) == 1 && IsDefined( level.flag ) && IsDefined( level.flag["power_on"] ) )
		flag_set( "power_on" );
	wait 8;
	players = get_players();
	if ( players.size == 0 )
		return;
	p = players[0];
	p.ignoreme = true;
	p EnableInvulnerability();
	eye = pos + vector_scale( normal, 120 ) + vector_scale( ( 0 - normal[1], normal[0], 0 ), GetDvarFloat( #"bo1_rp_viewside" ) );
	p SetOrigin( eye );
	p SetPlayerAngles( VectorToAngles( ( pos + ( 0, 0, 40 ) ) - ( eye + ( 0, 0, 60 ) ) ) );
	// the floor's profile out from the machine's front, and either side of it (placement evidence)
	along = ( 0 - normal[1], normal[0], 0 );
	for ( o = -60; o <= 60; o += 30 )
	{
		line = "bo1_rp_test: floor along " + o + ":";
		for ( d = 0; d <= 160; d += 10 )
		{
			q = pos + vector_scale( normal, d ) + vector_scale( along, o );
			z = bo1_rp_floor( q, pos[2] + 120 );
			if ( IsDefined( z ) )
				line = line + " " + int( z * 10 ) / 10;
			else
				line = line + " -";
		}
		logprint( line + "\n" );
	}
	wait 2;
	bo1_shot( "rp_view" );
	logprint( "bo1_rp_test: player at " + p.origin + " machine at " + pos + "\n" );
	p maps\_zombiemode_score::add_to_player_score( 10000 );
	wait 20;
	buys = GetDvarInt( #"bo1_rp_testbuys" );
	if ( buys <= 0 )
		buys = 2;
	for ( k = 0; k < buys; k++ )
	{
		perks = bo1_perk_choices( p, level.bo1_rp_perks );
		if ( GetDvar( #"bo1_rp_testperk" ) != "" )
			perks = strtok( GetDvar( #"bo1_rp_testperk" ), " " );
		if ( perks.size == 0 )
			break;
		p maps\_zombiemode_score::minus_to_player_score( 3000 );
		pick = perks[ RandomInt( perks.size ) ];
		if ( GetDvar( #"bo1_rp_testperk" ) != "" && k < perks.size )
			pick = perks[k];
		p bo1_rp_buy( pick, pos, normal );
		wait 3;
	}
	logprint( "bo1_rp_test: score " + p.score + " perks " + p.num_perks + "\n" );
	// +set bo1_rp_testfull 1: in front of the machine at the perk limit (the "can't buy" prompt), then a use of it
	if ( GetDvarInt( #"bo1_rp_testfull" ) == 1 )
	{
		p SetOrigin( pos + vector_scale( normal, 48 ) );
		p SetPlayerAngles( VectorToAngles( ( pos + ( 0, 0, 30 ) ) - ( pos + vector_scale( normal, 48 ) + ( 0, 0, 60 ) ) ) );
		wait 3;
		logprint( "bo1_rp_test: at the machine, state " + p.bo1_rp_state + " limit " + bo1_perklimit() + "\n" );
		if ( IsDefined( level.bo1_rp_full ) )
			level.bo1_rp_full notify( "trigger", p );
		wait 12;
	}
	// +set bo1_rp_testdown 1: down the player afterwards (solo Quick Revive's extra life should revive them)
	if ( GetDvarInt( #"bo1_rp_testdown" ) == 1 )
	{
		p DisableInvulnerability();
		p DoDamage( p.health + 1000, p.origin );
		wait 2;
		logprint( "bo1_rp_test: downed " + p maps\_laststand::player_is_in_laststand() + " lives " + p.lives + "\n" );
		wait 14;
		logprint( "bo1_rp_test: after 16 s downed " + p maps\_laststand::player_is_in_laststand() + " lives " + p.lives + " quick revive " + p HasPerk( "specialty_quickrevive" ) + "\n" );
		p EnableInvulnerability();
	}
}

// perks the bottle and the random perk machine can give: the eight perk scripts know (the DLC ones too: the DLC asset
// zones bring their icons and bottles to every map; db_registry.cpp), wherever a loaded zone has the icon, and any
// other machine on the map. Quick Revive's solo rules are kept by bo1_perk_choices.
bo1_pu_perk_pool()
{
	names = [];
	icons = [];
	names[0] = "specialty_armorvest";		icons[0] = "specialty_juggernaut_zombies";
	names[1] = "specialty_quickrevive";		icons[1] = "specialty_quickrevive_zombies";
	names[2] = "specialty_fastreload";		icons[2] = "specialty_fastreload_zombies";
	names[3] = "specialty_rof";				icons[3] = "specialty_doubletap_zombies";
	names[4] = "specialty_longersprint";	icons[4] = "specialty_marathon_zombies";
	names[5] = "specialty_flakjacket";		icons[5] = "specialty_divetonuke_zombies";
	names[6] = "specialty_deadshot";		icons[6] = "specialty_ads_zombies";
	names[7] = "specialty_additionalprimaryweapon";	icons[7] = "specialty_extraprimaryweapon_zombies";
	machines = GetEntArray( "zombie_vending", "targetname" );
	pool = [];
	for ( i = 0; i < names.size; i++ )
	{
		onMap = false;
		for ( j = 0; j < machines.size; j++ )
			if ( IsDefined( machines[j].script_noteworthy ) && machines[j].script_noteworthy == names[i] )
				onMap = true;
		if ( !onMap && !bo1_assetexists( "material", icons[i] ) )
			continue;
		PrecacheShader( icons[i] );
		pool[ pool.size ] = names[i];
	}
	for ( j = 0; j < machines.size; j++ )
	{
		perk = machines[j].script_noteworthy;
		if ( !IsDefined( perk ) )
			continue;
		known = false;
		for ( i = 0; i < pool.size; i++ )
			if ( pool[i] == perk )
				known = true;
		if ( !known && perk != "specialty_quickrevive_upgrade" )
			pool[ pool.size ] = perk;
	}
	bo1_perk_abilities( pool );
	return pool;
}

// what a perk needs from the level where the map has no machine for it: PHD Flopper's dive explosion (its function,
// effect and damage; _zombiemode.gsc calls it on a dive) - the map's own setup when it has the perk
bo1_perk_abilities( pool )
{
	if ( IsDefined( level.bo1_perk_abilities ) )
		return;
	level.bo1_perk_abilities = true;
	for ( i = 0; i < pool.size; i++ )
	{
		if ( pool[i] != "specialty_flakjacket" || IsDefined( level.zombiemode_divetonuke_perk_func ) )
			continue;
		level.zombiemode_divetonuke_perk_func = maps\_zombiemode_perks::divetonuke_explode;
		if ( bo1_assetexists( "fx", "maps/zombie/fx_zmb_phdflopper_exp" ) )
			level._effect["divetonuke_groundhit"] = loadfx( "maps/zombie/fx_zmb_phdflopper_exp" );
		if ( IsDefined( level.zombie_vars ) )
		{
			level.zombie_vars["zombie_perk_divetonuke_radius"] = 300;
			level.zombie_vars["zombie_perk_divetonuke_min_damage"] = 1000;
			level.zombie_vars["zombie_perk_divetonuke_max_damage"] = 5000;
		}
	}
}

bo1_pu( item, player )
{
	item thread bo1_pu_grab( item, player );
}

bo1_pu_grab( item, player )
{
	if ( IsDefined( level.devil_vox ) && IsDefined( level.devil_vox["powerup"] ) && !IsDefined( level.devil_vox["powerup"]["bo1_pap"] ) )
		level.devil_vox["powerup"]["bo1_pap"] = level.devil_vox["powerup"]["insta_kill"];
	if ( item.powerup_name == "bo1_pap" )
		bo1_pu_pap_give( player );
	else if ( IsDefined( level.bo1_pu_perk ) )
		bo1_pu_free_perk();
	else
		free_perk_powerup( item );
	player thread powerup_vo( "insta_kill" );
}

bo1_pu_free_perk()
{
	players = getplayers();
	for ( i = 0; i < players.size; i++ )
	{
		if ( players[i] maps\_laststand::player_is_in_laststand() || players[i].sessionstate == "spectator" )
			continue;
		perks = bo1_perk_choices( players[i], level.bo1_pu_perks );
		if ( perks.size > 0 )
		{
			perks = array_randomize( perks );
			players[i] bo1_perk_give( perks[0], false );
		}
	}
}

bo1_pu_pap_give( player )
{
	if ( !IsDefined( player ) || !IsPlayer( player ) || player.sessionstate == "spectator" )
		return;
	inLastStand = player maps\_laststand::player_is_in_laststand();
	weapons = player GetWeaponsListPrimaries();
	cur = player GetCurrentWeapon();
	order = [];
	if ( IsDefined( cur ) && cur != "" && cur != "none" )
		order[0] = cur;
	for ( i = 0; i < weapons.size; i++ )
		if ( weapons[i] != cur )
			order[ order.size ] = weapons[i];
	for ( i = 0; i < order.size; i++ )
	{
		w = order[i];
		if ( !IsDefined( level.zombie_weapons ) || !IsDefined( level.zombie_weapons[w] ) || !IsDefined( level.zombie_weapons[w].upgrade_name ) )
			continue;
		up = level.zombie_weapons[w].upgrade_name;
		if ( up == "" || up == w || !bo1_assetexists( "weapon", up ) || player HasWeapon( up ) )
			continue;
		player TakeWeapon( w );
		opts = player maps\_zombiemode_weapons::get_pack_a_punch_weapon_options( up );
		player GiveWeapon( up, 0, opts );
		player GiveMaxAmmo( up );
		if ( !inLastStand )
			player SwitchToWeapon( up );
		player PlaySound( "zmb_perks_packa_ready" );
		return;
	}
	// nothing to upgrade: a full ammo refill of what they hold
	for ( i = 0; i < weapons.size; i++ )
		player GiveMaxAmmo( weapons[i] );
}
)BOZGSC";

// maps/zombie_theater_movie_screen.gsc: 5000-point YouTube theater screen playback (projection booth + queue + vote skip)
static const char *const kScrAppendTheaterYT = R"BOZGSC(
bo1_yt_init()
{
	if ( GetDvarInt( #"bo1_theater_youtube" ) != 1 )
		return;
	// test hook: +set bo1_yt_autoplay <link> plays it on the screen shortly after the match starts (no power needed)
	autoplay = GetDvar( #"bo1_yt_autoplay" );
	// a bare video id works too (a command line can't carry "//": it starts a comment)
	if ( autoplay != "" && !IsSubStr( autoplay, "youtu" ) )
		autoplay = "https://www.youtube.com/watch?v=" + autoplay;
	if ( autoplay == "" && GetDvarInt( #"bo1_yt_boothtest" ) != 1 && GetDvarInt( #"bo1_yt_prompttest" ) != 1
		&& GetDvarInt( #"bo1_yt_doorscan" ) <= 0 && GetDvarInt( #"bo1_yt_exittest" ) <= 0
		&& GetDvarInt( #"bo1_yt_buytest" ) != 1 && GetDvarInt( #"bo1_yt_countdowntest" ) != 1 )
	{
		flag_wait( "power_on" );
		flag_wait( "curtains_done" );
	}
	wait 7;
	screen = getstruct( "struct_theater_screen", "targetname" );
	if ( !IsDefined( screen ) )
		screen = GetEnt( "movie_screen", "targetname" );
	if ( !IsDefined( screen ) )
		return;
	level.bo1_yt_screen = screen;
	level.bo1_yt_queue = [];
	level.bo1_yt_playing = false;
	level.bo1_yt_votes = [];
	if ( autoplay != "" )
		level thread bo1_yt_autoplay( autoplay );
	// test hook: +set bo1_yt_viewscreen <distance> stands the first player in front of the screen, facing it
	if ( GetDvarInt( #"bo1_yt_viewscreen" ) != 0 )
		level thread bo1_yt_viewscreen( screen, GetDvarFloat( #"bo1_yt_viewscreen" ) );
	if ( GetDvarInt( #"bo1_yt_boothtest" ) == 1 )
		level thread bo1_yt_boothtest();
	// test hook: +set bo1_yt_countdowntest 1 runs the booth countdown for the first player (its HUD)
	if ( GetDvarInt( #"bo1_yt_countdowntest" ) == 1 )
		level thread bo1_yt_countdowntest();
	// test hook: +set bo1_yt_doorscan <spot> looks around the projection rooms from a teleport spot (finding the doors)
	if ( GetDvarInt( #"bo1_yt_doorscan" ) > 0 )
		level thread bo1_yt_doorscan( GetDvarInt( #"bo1_yt_doorscan" ) - 1 );
	if ( GetDvarInt( #"bo1_yt_exittest" ) > 0 )
		level thread maps\zombie_theater_teleporter::bo1_yt_exittest( GetDvarInt( #"bo1_yt_exittest" ) );
	// test hook: +set bo1_yt_prompttest 1 opens the purchase prompt for the first player (as buying it does)
	if ( GetDvarInt( #"bo1_yt_prompttest" ) == 1 )
		level thread bo1_yt_prompttest();
	// in front of the projector, where a player in the booth faces it: a trace at chest height from the middle of the
	// booth (its four teleport spots) toward the projector's lens finds the projector (or the booth's front wall); the
	// trigger stands on the booth floor just before that, so the prompt shows when facing the projector
	pos = bo1_yt_buy_pos();
	println( "bo1_yt_init: spawning projection booth trigger_radius_use at " + pos );
	trig = Spawn( "trigger_radius_use", pos, 0, 72, 96 );
	level.bo1_yt_trig = trig;
	if ( GetDvarInt( #"bo1_yt_buytest" ) == 1 )
		level thread bo1_yt_buytest( trig );
	trig SetCursorHint( "HINT_NOICON" );
	trig SetHintString( "Hold ^3[{+activate}]^7 to Play/Queue YouTube Video [Cost: 5000]" );
	for (;;)
	{
		trig waittill( "trigger", player );
		if ( !IsDefined( player ) || !IsPlayer( player ) )
			continue;
		if ( player maps\_laststand::player_is_in_laststand() || player.sessionstate == "spectator" )
			continue;
		if ( IsDefined( level.bo1_yt_busy ) && level.bo1_yt_busy )
			continue;
		if ( player.score < 5000 )
		{
			player PlaySound( "zmb_no_cha_ching" );
			wait 0.5;
			continue;
		}
		level.bo1_yt_busy = true;
		player maps\_zombiemode_score::minus_to_player_score( 5000 );
		player PlaySound( "zmb_cha_ching" );
		trig SetHintString( "Player entering YouTube link..." );
		bo1_yt_player_session( player );
		trig SetHintString( "Hold ^3[{+activate}]^7 to Play/Queue YouTube Video [Cost: 5000]" );
		level.bo1_yt_busy = false;
	}
}

bo1_yt_buy_pos()
{
	beam = getstruct( "struct_theater_projector_beam", "targetname" );
	spots = [];
	spots = maps\zombie_theater_teleporter::get_array_spots( "projroom_teleport_player", spots );
	if ( !IsDefined( beam ) || spots.size == 0 )
	{
		proj = GetEnt( "trigger_change_projector_reels", "targetname" );
		return proj.origin;
	}
	c = ( 0, 0, 0 );
	for ( i = 0; i < spots.size; i++ )
		c = c + spots[i].origin;
	c = vector_scale( c, 1.0 / spots.size );
	start = ( c[0], c[1], c[2] + 50 );
	target = ( beam.origin[0], beam.origin[1], c[2] + 50 );
	tr = BulletTrace( start, target, false, undefined );
	hit = tr["position"];
	dir = VectorNormalize( target - start );
	stand = hit - vector_scale( dir, 24 );
	// the prompt shows when a player inside looks toward the trigger's origin: just under eye level in front of the
	// projector (a standing or crouching player's body still reaches into the cylinder above it)
	logprint( "bo1_yt_buy_pos: booth " + c + " lens " + beam.origin + " hit " + hit + "\n" );
	return ( stand[0], stand[1], c[2] + 30 );
}

// test hook: +set bo1_yt_buytest 1 puts the first player in the booth facing the projector and reports whether the
// purchase prompt's trigger reaches them
bo1_yt_buytest( trig )
{
	wait 12;
	p = get_players()[0];
	p EnableInvulnerability();
	p.ignoreme = true;
	beam = getstruct( "struct_theater_projector_beam", "targetname" );
	flat = ( beam.origin[0] - trig.origin[0], beam.origin[1] - trig.origin[1], 0 );
	dir = VectorNormalize( flat );
	p SetOrigin( trig.origin - vector_scale( dir, 50 ) + ( 0, 0, 4 ) );
	p SetPlayerAngles( VectorToAngles( dir ) );
	reels = GetEntArray( "trigger_change_projector_reels", "targetname" );
	for ( i = 0; i < 20; i++ )
	{
		wait 2;
		r = "";
		for ( k = 0; k < reels.size; k++ )
			r = r + " reel" + k + " " + reels[k].origin + " touching " + p IsTouching( reels[k] );
		logprint( "bo1_yt_buytest: player " + p.origin + " trigger " + trig.origin + " touching " + p IsTouching( trig ) + r + "\n" );
	}
}

// test hook: +set bo1_yt_boothtest 1 sends every player through the booth return, then reports where they are
bo1_yt_countdowntest()
{
	wait 3;
	players = get_players();
	if ( players.size > 0 )
		maps\zombie_theater_teleporter::bo1_yt_booth_player_loop( players[0] );
}

bo1_yt_viewscreen( screen, dist )
{
	// the power on, so the stage curtains open in front of the screen
	if ( IsDefined( level.flag ) && IsDefined( level.flag["power_on"] ) && !flag( "power_on" ) )
		flag_set( "power_on" );
	wait 6;
	p = get_players()[0];
	p EnableInvulnerability();
	p.ignoreme = true;
	fwd = AnglesToForward( ( 0, screen.angles[1], 0 ) );
	spot = screen.origin + vector_scale( fwd, dist );
	ground = BulletTrace( spot + ( 0, 0, 100 ), spot - ( 0, 0, 1000 ), false, undefined );
	p SetOrigin( ground["position"] );
	p SetPlayerAngles( VectorToAngles( screen.origin - ( ground["position"] + ( 0, 0, 60 ) ) ) );
	logprint( "bo1_yt_viewscreen: screen " + screen.origin + " angles " + screen.angles + " player " + p.origin + "\n" );
}

bo1_yt_boothtest()
{
	wait 35;
	players = get_players();
	for ( i = 0; i < players.size; i++ )
	{
		players[i].ignoreme = true; // zombies leave them be: a player downed now was put out of the playable area
		maps\zombie_theater_teleporter::bo1_yt_booth_return( players[i] );
	}
	for ( t = 0; t < 4; t++ )
	{
		wait 5;
		players = get_players();
		for ( i = 0; i < players.size; i++ )
			logprint( "bo1_yt_boothtest: " + players[i].playername + " at " + players[i].origin + " state " + players[i].sessionstate + " laststand " + players[i] maps\_laststand::player_is_in_laststand() + "\n" );
	}
}

bo1_yt_autoplay( url )
{
	if ( GetDvarInt( #"bo1_yt_viewtest" ) != 0 )
	{
		// the power on, as the switch does, so the curtains open in front of the screen
		trig = GetEnt( "use_elec_switch", "targetname" );
		players = get_players();
		if ( IsDefined( trig ) && players.size > 0 )
			trig notify( "trigger", players[0] );
		flag_wait( "power_on" );
		flag_wait( "curtains_done" );
	}
	wait 20; // the other players' games are in by then
	println( "bo1_yt_autoplay: " + url );
	bo1_yt_enqueue( url, "Autoplay test", 60, undefined );
	// +set bo1_yt_viewtest 1: the first player in front of the screen, looking at it (screenshots of the video)
	d = GetDvarInt( #"bo1_yt_viewtest" );
	if ( d != 0 )
	{
		players = get_players();
		s = level.bo1_yt_screen;
		if ( players.size > 0 && IsDefined( s.angles ) )
		{
			fwd = AnglesToForward( s.angles );
			pos = s.origin + vector_scale( fwd, 450 * d ) + vector_scale( AnglesToRight( s.angles ), GetDvarInt( #"bo1_yt_viewside" ) );
			pos = ( pos[0], pos[1], s.origin[2] - 120 );
			players[0] EnableInvulnerability();
			players[0].ignoreme = true;
			players[0] SetOrigin( pos );
			players[0] SetPlayerAngles( VectorToAngles( s.origin - pos ) );
			players[0] FreezeControls( true );
			ms = GetEnt( "movie_screen", "targetname" );
			logprint( "bo1_yt_viewtest: at " + pos + " struct " + s.origin + " angles " + s.angles + "\n" );
			// +set bo1_yt_viewdepth 1: steps the video's distance in front of the screen struct (bo1_yt_boxf) while
			// it plays, the value on screen
			if ( GetDvarInt( #"bo1_yt_viewdepth" ) == 1 )
				players[0] thread bo1_yt_depthsteps();
			// +set bo1_yt_screenscan 1: the screen's edges, from traces that hit the movie_screen entity
			if ( GetDvarInt( #"bo1_yt_screenscan" ) == 1 )
				level thread bo1_yt_screenscan( s, pos + ( 0, 0, 60 ), ms );
			if ( IsDefined( ms ) )
				logprint( "bo1_yt_viewtest: movie_screen " + ms.origin + " angles " + ms.angles + "\n" );
		}
	}
}

bo1_yt_doorscan( spot )
{
	wait 12;
	p = get_players()[0];
	p EnableInvulnerability();
	p.ignoreme = true;
	spots = [];
	spots = maps\zombie_theater_teleporter::get_array_spots( "projroom_teleport_player", spots );
	proj = getstruct( "struct_theater_projector_beam", "targetname" );
	logprint( "doorscan: " + spots.size + " spots; projector " + proj.origin + " " + proj.angles + "\n" );
	for ( i = 0; i < spots.size; i++ )
		logprint( "doorscan: spot " + i + " " + spots[i].origin + " " + spots[i].angles + "\n" );
	hud = NewClientHudElem( p );
	hud.x = 320;
	hud.y = 200;
	hud.fontScale = 3;
	hud.alpha = 1;
	p SetOrigin( spots[ spot ].origin );
	p FreezeControls( true );
	for ( yaw = 0; yaw < 360; yaw += 45 )
	{
		p SetPlayerAngles( ( 0, yaw, 0 ) );
		eye = p.origin + ( 0, 0, 60 );
		tr = BulletTrace( eye, eye + vector_scale( AnglesToForward( ( 0, yaw, 0 ) ), 2000 ), false, p );
		hud SetValue( yaw );
		logprint( "doorscan: spot " + spot + " yaw " + yaw + " from " + eye + " hit " + tr["position"] + "\n" );
		wait 5;
	}
}

bo1_yt_screenscan( s, eye, ms )
{
	wait 3;
	fwd = AnglesToForward( s.angles );
	right = AnglesToRight( s.angles );
	minR = 99999;
	maxR = -99999;
	minU = 99999;
	maxU = -99999;
	hits = 0;
	depth = 0;
	for ( u = -250; u <= 350; u += 6 )
	{
		for ( r = -400; r <= 400; r += 6 )
		{
			target = s.origin + vector_scale( right, r ) + ( 0, 0, u ) - vector_scale( fwd, 60 );
			tr = BulletTrace( eye, target, false, undefined );
			if ( IsDefined( tr["entity"] ) && IsDefined( ms ) && tr["entity"] == ms )
			{
				d = tr["position"] - s.origin;
				hr = VectorDot( d, right );
				hu = d[2];
				if ( hr < minR ) minR = hr;
				if ( hr > maxR ) maxR = hr;
				if ( hu < minU ) minU = hu;
				if ( hu > maxU ) maxU = hu;
				depth += VectorDot( d, fwd );
				hits++;
			}
		}
		wait 0.05;
	}
	if ( hits > 0 )
		depth = depth / hits;
	logprint( "bo1_yt_screenscan: " + hits + " hits; right " + minR + " .. " + maxR + ", up " + minU + " .. " + maxU + ", forward " + depth + "\n" );
}

bo1_yt_depthsteps()
{
	hud = NewClientHudElem( self );
	hud.x = 320;
	hud.y = 120;
	hud.fontScale = 3;
	hud.alpha = 1;
	wait 6;
	for ( f = 4; f >= -60; f -= 8 )
	{
		SetDvar( "bo1_yt_boxf", f );
		hud SetValue( f );
		wait 4;
	}
}

bo1_yt_prompttest()
{
	wait 3;
	players = get_players();
	if ( players.size > 0 )
		level thread bo1_yt_player_session( players[0] );
}

bo1_yt_player_session( player )
{
	player endon( "disconnect" );
	player.bo1_yt_selecting = true;
	player.ignoreme = true;
	player EnableInvulnerability();
	player FreezeControls( true );
	bo1_yt_prompt( player );
	res = player bo1_yt_wait_input();
	if ( IsDefined( player ) )
	{
		player.bo1_yt_selecting = false;
		player.ignoreme = false;
		player DisableInvulnerability();
		player FreezeControls( false );
	}
	if ( IsDefined( res ) && IsDefined( res.url ) && res.url != "" )
	{
		if ( IsDefined( player ) && !level.bo1_yt_playing )
			player.bo1_yt_loading = true;
		bo1_yt_enqueue( res.url, res.title, res.dur, player );
	}
	else if ( IsDefined( player ) )
	{
		player maps\_zombiemode_score::add_to_player_score( 5000 );
	}
}

bo1_yt_wait_input()
{
	self endon( "disconnect" );
	self thread bo1_yt_timeout();
	self thread bo1_yt_cancel_watch();
	for (;;)
	{
		self waittill( "bo1_yt_url", dur, title, url );
		out = SpawnStruct();
		out.dur = dur;
		out.title = title;
		out.url = url;
		return out;
	}
}

bo1_yt_timeout()
{
	self endon( "disconnect" );
	self endon( "bo1_yt_url" );
	wait 180; // cg_ytbrowser.cpp kChooseSeconds: the browser shows this time and closes itself with it
	self notify( "bo1_yt_url", 0, "", "" );
}

bo1_yt_cancel_watch()
{
	self endon( "disconnect" );
	self endon( "bo1_yt_url" );
	self waittill( "bo1_yt_cancel" );
	self notify( "bo1_yt_url", 0, "", "" );
}

bo1_yt_enqueue( url, title, dur, owner )
{
	item = SpawnStruct();
	item.url = url;
	item.title = title;
	item.dur = dur;
	item.owner = owner;
	level.bo1_yt_queue[ level.bo1_yt_queue.size ] = item;
	if ( !level.bo1_yt_playing )
		level thread bo1_yt_queue_runner();
	else
		bo1_yt_queued_all( title );
}

bo1_yt_needed_votes()
{
	players = getplayers();
	humans = 0;
	for ( i = 0; i < players.size; i++ )
		if ( IsDefined( players[i] ) && !players[i] istestclient() )
			humans++;
	if ( humans <= 1 )
		return 1;
	return int( humans / 2 ) + 1;
}

bo1_yt_queue_runner()
{
	level.bo1_yt_playing = true;
	while ( level.bo1_yt_queue.size > 0 )
	{
		item = level.bo1_yt_queue[0];
		nextQ = [];
		for ( i = 1; i < level.bo1_yt_queue.size; i++ )
			nextQ[ nextQ.size ] = level.bo1_yt_queue[i];
		level.bo1_yt_queue = nextQ;
		level.bo1_yt_votes = [];
		bo1_yt_state( 1, 0, bo1_yt_needed_votes() );
		bo1_yt_broadcast( level.bo1_yt_screen.origin, level.bo1_yt_screen.angles, item.url, item.title );
		level thread bo1_yt_start_and_wait( item.dur, item.owner );
		level thread bo1_yt_skip_watch();
		level waittill( "bo1_yt_next" );
	}
	level.bo1_yt_playing = false;
	level.bo1_yt_votes = [];
	bo1_yt_state( 0, 0, 0 );
	bo1_yt_stop_all();
}

bo1_yt_start_and_wait( dur, owner )
{
	level endon( "bo1_yt_next" );
	// everyone downloads first: the video starts when every player in the match says it is ready (or has given up on
	// it), counted again each time so a player who leaves isn't waited for. Everyone sees the count. After 150 s the
	// rest start anyway and a slow player joins at the same point when theirs is ready (theater_yt.cpp).
	players = getplayers();
	for ( i = 0; i < players.size; i++ )
	{
		if ( IsDefined( players[i] ) && !players[i] istestclient() )
		{
			players[i].bo1_yt_isready = false;
			players[i] thread bo1_yt_player_ready();
		}
	}
	waited = 0.0;
	lastReady = -1;
	lastHumans = -1;
	for ( ;; )
	{
		humans = 0;
		ready = 0;
		players = getplayers();
		for ( i = 0; i < players.size; i++ )
		{
			if ( !IsDefined( players[i] ) || players[i] istestclient() )
				continue;
			humans++;
			if ( IsDefined( players[i].bo1_yt_isready ) && players[i].bo1_yt_isready )
				ready++;
		}
		if ( ready != lastReady || humans != lastHumans )
		{
			bo1_yt_wait_all( ready, humans );
			lastReady = ready;
			lastHumans = humans;
		}
		if ( ready >= humans || waited >= 150.0 )
			break;
		wait 0.2;
		waited += 0.2;
	}
	// a start time a moment ahead, so every player begins at the same moment of the match's clock
	bo1_yt_go_all();
	if ( IsDefined( owner ) )
	{
		owner.bo1_yt_loading = false;
		if ( !IsDefined( owner.bo1_booth_timer ) )
			owner.bo1_booth_timer = 30.0;
		owner.bo1_booth_timer += dur;
	}
	if ( dur < 5 )
		dur = 180;
	wait( dur + 3.5 );
	level notify( "bo1_yt_next" );
}

bo1_yt_player_ready()
{
	level endon( "bo1_yt_next" );
	self endon( "disconnect" );
	self waittill( "bo1_yt_ready" );
	self.bo1_yt_isready = true;
}

bo1_yt_skip_watch()
{
	level endon( "bo1_yt_next" );
	players = getplayers();
	for ( i = 0; i < players.size; i++ )
		if ( IsDefined( players[i] ) && !players[i] istestclient() )
			players[i] thread bo1_yt_player_skip_listen();
}

bo1_yt_player_skip_listen()
{
	level endon( "bo1_yt_next" );
	self endon( "disconnect" );
	for (;;)
	{
		self waittill( "bo1_yt_skip" );
		if ( !IsDefined( level.bo1_yt_votes ) )
			level.bo1_yt_votes = [];
		already = false;
		for ( i = 0; i < level.bo1_yt_votes.size; i++ )
			if ( level.bo1_yt_votes[i] == self )
				already = true;
		if ( !already )
		{
			level.bo1_yt_votes[ level.bo1_yt_votes.size ] = self;
			needed = bo1_yt_needed_votes();
			votes = level.bo1_yt_votes.size;
			bo1_yt_state( 1, votes, needed );
			iprintln( "Vote to skip video: " + votes + "/" + needed );
			if ( votes >= needed )
			{
				iprintln( "Video skipped by majority vote." );
				level notify( "bo1_yt_next" );
				return;
			}
		}
	}
}
)BOZGSC";

// maps/zombie_theater_teleporter.gsc: per-player projection booth countdown timer, freeze during selection, +video len, early exit
static const char *const kScrAppendTeleporterYT = R"BOZGSC(
bo1_yt_projroom_wait( players_in_proj_room )
{
	if ( GetDvarInt( #"bo1_theater_youtube" ) != 1 )
	{
		wait( 30 );
		return players_in_proj_room;
	}
	// the projection rooms' two doors (Pack-a-Punch side and the blackboard side, measured with bo1_yt_doorscan):
	// hold the use key at either to leave early
	// (small, in the doorways: the arrival spots at x -139 and 136 stay outside them)
	exitLeft = bo1_yt_exit_trigger( -176 );
	exitLeft thread bo1_yt_early_exit_watch( players_in_proj_room );
	exitRight = bo1_yt_exit_trigger( 174 );
	exitRight thread bo1_yt_early_exit_watch( players_in_proj_room );

	level.bo1_yt_booth_active = players_in_proj_room.size;
	for ( i = 0; i < players_in_proj_room.size; i++ )
		if ( IsDefined( players_in_proj_room[i] ) )
			self thread bo1_yt_booth_player_loop( players_in_proj_room[i] );

	while ( level.bo1_yt_booth_active > 0 )
		wait 0.25;

	exitLeft notify( "bo1_yt_booth_done" );
	exitLeft Delete();
	exitRight notify( "bo1_yt_booth_done" );
	exitRight Delete();
	return [];
}

bo1_yt_exit_trigger( x )
{
	t = Spawn( "trigger_radius_use", ( x, -412, 328 ), 0, 22, 96 );
	t SetCursorHint( "HINT_NOICON" );
	t SetHintString( "Hold ^3[{+activate}]^7 to Leave the Projection Room" );
	return t;
}

// test hook (+set bo1_yt_exittest 1 or 2): the door triggers, the first player in the left (1) or right (2) doorway
bo1_yt_exittest( which )
{
	wait 10;
	l = bo1_yt_exit_trigger( -176 );
	r = bo1_yt_exit_trigger( 174 );
	players = get_players();
	p = players[0];
	p.ignoreme = true;
	p EnableInvulnerability();
	x = -150;
	yaw = 180;
	if ( which == 2 )
	{
		x = 148;
		yaw = 0;
	}
	p SetOrigin( ( x, -412, 328 ) );
	p SetPlayerAngles( ( 10, yaw, 0 ) );
	wait 4;
	spots = [];
	spots = maps\zombie_theater_teleporter::get_array_spots( "projroom_teleport_player", spots );
	for ( i = 0; i < spots.size; i++ )
		logprint( "bo1_yt_exittest: spot " + i + " " + spots[i].origin + " left " + Distance2D( spots[i].origin, l.origin ) + " right " + Distance2D( spots[i].origin, r.origin ) + "\n" );
	logprint( "bo1_yt_exittest: player " + p.origin + " left " + Distance2D( p.origin, l.origin ) + " right " + Distance2D( p.origin, r.origin ) + "\n" );
}

bo1_yt_early_exit_watch( players_in_proj_room )
{
	self endon( "bo1_yt_booth_done" );
	for (;;)
	{
		self waittill( "trigger", player );
		if ( !IsDefined( player ) || !IsPlayer( player ) )
			continue;
		if ( IsDefined( player.bo1_yt_selecting ) && player.bo1_yt_selecting )
			continue;
		player.bo1_booth_exit = true;
	}
}

bo1_yt_leave_watch()
{
	self endon( "disconnect" );
	self endon( "bo1_yt_left_booth" );
	for (;;)
	{
		self waittill( "bo1_yt_leave" );
		if ( !IsDefined( self.bo1_yt_selecting ) || !self.bo1_yt_selecting )
		{
			self.bo1_booth_exit = true;
			return;
		}
	}
}

bo1_yt_booth_player_loop( p )
{
	p.bo1_booth_timer = 30.0;
	p.bo1_booth_exit = false;
	bo1_yt_booth( p, 1 );
	p thread bo1_yt_leave_watch();
	hud = NewClientHudElem( p );
	hud.alignX = "left";
	hud.alignY = "top";
	hud.horzAlign = "left";
	hud.vertAlign = "top";
	hud.x = 20;
	hud.y = 72;
	hud.fontScale = 1.4;
	hud.color = ( 1.0, 0.85, 0.28 );
	hud.alpha = 1;
	// the countdown: "Booth:" set once as plain text (a label must be a localized string key; &"BOOTH: " was a script
	// error that ended this loop, so the booth timer never ran), the seconds beside it
	title = NewClientHudElem( p );
	title.alignX = "left";
	title.alignY = "top";
	title.horzAlign = "left";
	title.vertAlign = "top";
	title.x = 20;
	title.y = 72;
	title.fontScale = 1.4;
	title.color = ( 1.0, 0.85, 0.28 );
	title.alpha = 1;
	title SetText( "Booth:" );
	hud.x = 76;
	hud SetValue( 30 );

	while ( IsDefined( p ) && p.sessionstate != "spectator" )
	{
		if ( IsDefined( p.bo1_booth_exit ) && p.bo1_booth_exit )
			break;
		if ( p.bo1_booth_timer <= 0 )
			break;
		paused = ( IsDefined( p.bo1_yt_selecting ) && p.bo1_yt_selecting ) || ( IsDefined( p.bo1_yt_loading ) && p.bo1_yt_loading );
		if ( !paused )
			p.bo1_booth_timer -= 0.25;
		secs = int( ceil( p.bo1_booth_timer ) );
		if ( secs < 0 )
			secs = 0;
		hud SetValue( secs );
		wait 0.25;
	}
	if ( IsDefined( hud ) )
		hud Destroy();
	if ( IsDefined( title ) )
		title Destroy();
	if ( IsDefined( p ) )
	{
		p notify( "bo1_yt_left_booth" );
		bo1_yt_booth( p, 0 );
		p EnableInvulnerability();
		single = [];
		single[0] = p;
		// this player's own electric teleport effect for the teleport delay (the stock teleport_pad_player_fx loops
		// on the shared teleporter until its "fx_done": with players leaving one at a time, each one's effect ran
		// until someone else's departure or the booth closing, so its length varied from player to player)
		p thread bo1_yt_transport_fx();
		self thread teleport_2d_audio_specialroom_start( single );
		wait( level.teleport_delay );
		if ( IsDefined( p ) )
		{
			self thread teleport_2d_audio_specialroom_go( single );
			bo1_yt_booth_return( p );
			wait( 1.5 );
			if ( IsDefined( p ) )
				p DisableInvulnerability();
		}
	}
	level.bo1_yt_booth_active--;
}

// the stock teleport_pad_player_fx for one player: the transported screen effect renewed through the teleport delay
bo1_yt_transport_fx()
{
	self endon( "disconnect" );
	for ( t = 0; t < level.teleport_delay; t += 0.05 )
	{
		self SetTransported( level.teleport_delay );
		wait 0.05;
	}
}

// one player out of the booth, back to the theater the way the stock teleporter returns everyone (teleport_players has
// no "core" destination: a player sent there was left at an undefined spot, outside the playable area, and the
// out-of-playable-area monitor killed them, so they came back in the start room)
bo1_yt_booth_return( p )
{
	spots = [];
	spots = get_array_spots( "theater_teleport_player", spots );
	if ( spots.size == 0 )
		spots = getstructarray( "initial_spawn_points", "targetname" );
	exploder( 301 );
	best = undefined;
	for ( pass = 0; pass < 2 && !IsDefined( best ); pass++ )
	{
		start = RandomInt( spots.size );
		for ( k = 0; k < spots.size; k++ )
		{
			s = spots[ ( start + k ) % spots.size ];
			taken = false;
			players = get_players();
			for ( j = 0; j < players.size; j++ )
				if ( IsDefined( players[j] ) && players[j] != p && DistanceSquared( players[j].origin, s.origin ) < 32 * 32 )
					taken = true;
			if ( !taken || pass == 1 )
			{
				best = s;
				break;
			}
		}
	}
	setClientSysState( "levelNotify", "black_box_end", p );
	if ( IsDefined( p.teleport_origin ) )
	{
		p Unlink();
		p.teleport_origin Delete();
		p.teleport_origin = undefined;
	}
	if ( IsDefined( best ) )
	{
		p SetOrigin( best.origin );
		if ( IsDefined( best.angles ) )
			p SetPlayerAngles( best.angles );
	}
	p EnableWeapons();
	p EnableOffhandWeapons();
	p FreezeControls( false );
	setClientSysState( "levelNotify", "t2bfx", p );
	if ( IsDefined( level.teleport_ae_funcs ) && level.teleport_ae_funcs.size > 0 )
		p teleport_aftereffects();
	p.inteleportation = false;
}
)BOZGSC";
