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
bo1_pu_init()
{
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
}

// perks the bottle can give: the perk scripts' own six (where the map has the icon) and any machine on the map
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
	machines = GetEntArray( "zombie_vending", "targetname" );
	pool = [];
	for ( i = 0; i < names.size; i++ )
	{
		onMap = false;
		for ( j = 0; j < machines.size; j++ )
			if ( IsDefined( machines[j].script_noteworthy ) && machines[j].script_noteworthy == names[i] )
				onMap = true;
		// solo Quick Revive moves its machine: only where there is one
		if ( names[i] == "specialty_quickrevive" && !onMap )
			continue;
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
		if ( !known && perk != "specialty_quickrevive" && perk != "specialty_quickrevive_upgrade" )
			pool[ pool.size ] = perk;
	}
	return pool;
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
		perks = [];
		for ( j = 0; j < level.bo1_pu_perks.size; j++ )
			if ( !players[i] HasPerk( level.bo1_pu_perks[j] ) )
				perks[ perks.size ] = level.bo1_pu_perks[j];
		if ( perks.size > 0 )
		{
			perks = array_randomize( perks );
			players[i] maps\_zombiemode_perks::give_perk( perks[0] );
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

// maps/zombie_theater_movie_screen.gsc: 5000-point YouTube theater screen playback for the entire lobby
static const char *const kScrAppendTheaterYT = R"BOZGSC(
bo1_yt_init()
{
	if ( GetDvarInt( #"bo1_theater_youtube" ) != 1 )
		return;
	flag_wait( "power_on" );
	flag_wait( "curtains_done" );
	wait 7;
	screen = GetEnt( "movie_screen", "targetname" );
	core = GetEnt( "trigger_teleport_pad_0", "targetname" );
	if ( !IsDefined( screen ) )
		return;
	pos = screen.origin;
	if ( IsDefined( core ) )
	{
		if ( DistanceSquared( screen.origin, ( 0, 0, 0 ) ) > 100 )
			pos = ( ( screen.origin[0] + core.origin[0] ) * 0.5, ( screen.origin[1] + core.origin[1] ) * 0.5, core.origin[2] + 32 );
		else
			pos = ( core.origin[0], core.origin[1], core.origin[2] + 32 );
	}
	println( "bo1_yt_init: spawning trigger_radius_use at " + pos + " (screen=" + screen.origin + ")" );
	trig = Spawn( "trigger_radius_use", pos, 0, 80, 96 );
	trig SetCursorHint( "HINT_NOICON" );
	trig SetHintString( "Hold ^3[{+activate}]^7 to Play YouTube Video [Cost: 5000]" );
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
		trig SetHintString( "Entering YouTube link..." );
		bo1_yt_player_session( player, screen );
		trig SetHintString( "Hold ^3[{+activate}]^7 to Play YouTube Video [Cost: 5000]" );
		level.bo1_yt_busy = false;
	}
}

bo1_yt_player_session( player, screen )
{
	player endon( "disconnect" );
	player.ignoreme = true;
	player EnableInvulnerability();
	player FreezeControls( true );
	bo1_yt_prompt( player );
	result = player bo1_yt_wait_input();
	if ( IsDefined( player ) )
	{
		player.ignoreme = false;
		player DisableInvulnerability();
		player FreezeControls( false );
	}
	if ( IsDefined( result ) && result != "" )
		bo1_yt_broadcast( screen.origin, screen.angles, result );
	else if ( IsDefined( player ) )
		player maps\_zombiemode_score::add_to_player_score( 5000 );
}

bo1_yt_wait_input()
{
	self endon( "disconnect" );
	self thread bo1_yt_timeout();
	self thread bo1_yt_cancel_watch();
	for (;;)
	{
		self waittill( "bo1_yt_url", url );
		if ( IsDefined( url ) )
			return url;
	}
}

bo1_yt_timeout()
{
	self endon( "disconnect" );
	self endon( "bo1_yt_url" );
	wait 90;
	self notify( "bo1_yt_url", "" );
}

bo1_yt_cancel_watch()
{
	self endon( "disconnect" );
	self endon( "bo1_yt_url" );
	self waittill( "bo1_yt_cancel" );
	self notify( "bo1_yt_url", "" );
}
)BOZGSC";
