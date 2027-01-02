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

Turn on **World at War Weapons** (and, if you like, **World at War Wall Weapons**) in the launcher, or enable `waw` on
the in-game Mods page. You need World at War installed: the game finds it in Steam's libraries (or set `waw_path` to its
folder). The first match with the mod on converts the weapons into this folder (about 10 seconds while the level loads;
notes in `convert.log`); later matches use them as they are, until a newer version of the converter converts them again.

Lobbies (LAN or online) have their own switch, in the host's Game Modifiers. Every player needs World at War installed:
each launcher tells the host which weapons it has (a fingerprint of the converted zone, which is the same on every
machine for the same game files), the player list shows who matches, converts when the match loads, or can't play
with them, and the host can't start until everyone can. Each game checks its weapons against the host's when the
level loads and leaves the match with a reason if they differ. Nothing of World at War's is sent between players.
Without the lobby's switch the mod stays off in network games. On Android the game doesn't convert: copy a
`mods/waw` folder converted on a PC.

By hand:

```
+set fs_mods waw [+set waw_walls 1] [+set waw_box 0] [+set waw_box_only 1] [+set waw_path "<World at War's folder>"]
```

## How it works

- The converter is native C++ in the game (`src/waw`): it reads World at War's zombie zones and `.iwd` images, and writes
  Black Ops assets. Materials take their state from the game's own materials on the same techsets; anything the game
  already has (effects, Black Ops' own animations) is named, not copied. `tools/waw/wawbuild.cpp` runs it outside the
  game.
- The weapons are in one extra zone, `zone/waw_weapons.ff`, that the engine loads after the level whenever the mod is on
  (as a `bo1_mod_zones` zone). Their names are `waw_<weapon>` and `waw_<weapon>_upgraded`, so none meets a Black Ops weapon of the
  same name.
- The sounds are not in the zone: `sound/waw_weapons.aliases` lists them, and the engine builds a sound bank from it
  and the WAV files beside it (`src/sound/snd_modbank.cpp`).
- `maps/waw/_hooks.gsc` registers `maps/waw/_waw.gsc` at the start of `maps\_zombiemode::main()`, after the map's own
  `include_weapons()`. It adds every weapon through the original `include_zombie_weapon()` and `add_zombie_weapon()`,
  as a map does. For the walls, it changes each wall buy's weapon before `_zombiemode_weapons::init()` reads it.
