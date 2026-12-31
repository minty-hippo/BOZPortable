# waw - World at War's zombie weapons (NOT part of the original game)

A mod folder that adds World at War's zombie weapons to Black Ops zombies. None of World at War's files are in this
repository: the weapons are converted from the player's own World at War install into `mods/waw/zone`,
`mods/waw/images` and `mods/waw/sound` (all three are gitignored). Only the scripts in `maps/waw` are ours.

## What it does

- `waw_box 1` (the default): World at War's weapons join the Mystery Box on every map, and Pack-a-Punch upgrades them
  to their World at War upgrades (the PTRS-41 to the Penetrator, the PPSh-41 to the Reaper, ...).
- `waw_walls 1` (off by default): the wall weapons Black Ops changed on World at War's maps go back:
  - Verrückt: the Springfield (Black Ops put a second Kar98k there). World at War had no upgrade for it.
  - Verrückt, Shi No Numa, Der Riese: World at War's MP40 instead of Black Ops' MP40.

  The chalk outline on the wall stays the map's.

## Start it

```
+set fs_mods waw +set bo1_mod_zones waw_weapons [+set waw_walls 1] [+set waw_box 0]
```

## How it works

- The weapons are in one extra zone, `zone/waw_weapons.ff`, that the engine loads after the level
  (`bo1_mod_zones`). Their names are `waw_<weapon>` and `waw_<weapon>_upgraded`, so none meets a Black Ops weapon of the
  same name.
- The sounds are not in the zone: `sound/waw_weapons.aliases` lists them, and the engine builds a sound bank from it
  and the WAV files beside it (`src/sound/snd_modbank.cpp`).
- `maps/waw/_hooks.gsc` registers `maps/waw/_waw.gsc` at the start of `maps\_zombiemode::main()`, after the map's own
  `include_weapons()`. It adds every weapon through the original `include_zombie_weapon()` and `add_zombie_weapon()`,
  as a map does. For the walls, it changes each wall buy's weapon before `_zombiemode_weapons::init()` reads it.
