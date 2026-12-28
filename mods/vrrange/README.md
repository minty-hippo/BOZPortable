# vrrange - the weapon test range (NOT part of the original game)

A plain room for trying weapons, built for VR but playable flat:

- every zombies weapon of every map on racks along three walls (the plain ones first, then the Pack-a-Punched ones),
  free: use one to take it (a primary replaces the one in your hands when they're full; Mule Kick allows three);
- god mode, 500000 points, and reserve ammo topped up every two seconds (clips are left alone, so reloads still happen);
- one zombie standing 400 units in front of the start that stays where it is and comes back a moment after it dies;
- Juggernog, Speed Cola, Double Tap, Quick Revive, Pack-a-Punch and the mystery box on the far wall (Five's).

## Start it

In the launcher: **Play → Map → Weapon Test Range**. It is solo only (it isn't offered in a lobby).

By hand, the same as the launcher does:

```
+set fs_mods "mapkit vrrange" +set bo1_mod_mapkit vr_range
+set bo1_mod_zones "zombie_cosmodrome zombie_coast zombie_temple zombie_moon zombie_cod5_factory"
+map zombie_pentagon
```

The room is a mapkit layout (`layouts/vr_range.json`) on Five's assets with its world off. `bo1_mod_zones` stacks the
other maps' zones on it so their weapons are loaded; a map you don't have is skipped. Der Riese brings the classic
maps' World at War guns and the Wunderwaffe; Kino isn't stacked (the zone table holds five maps at most on top of
Five), but its guns are Five's and its Thundergun is Ascension's.

## Limits

Another map's weapon works as a gun, but its map's own scripts aren't running on Five: a wonder weapon's special
effect on zombies (the Thundergun's blast, the Wave Gun's cooking, the Gersh device's vortex) and some special
grenades don't do their trick here. Pack-a-Punch upgrades only Five's own weapons; every other upgraded weapon is on
the racks already.

## Settings

| dvar | default | |
| --- | --- | --- |
| `vrrange_points` | 500000 | points at the start |
| `vrrange_dummy` | 1 | 0: no zombie |
| `vrrange_log` | 0 | 1: the weapon list in games_mp.log |
