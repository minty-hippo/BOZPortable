#!/bin/sh
# BO1 Zombies portable (Linux). Run this to play: opens the BOZportable launcher.
# The first run asks for your Black Ops folder and imports the Zombies files into this folder.
# ./Play.sh zombie_theater  -> straight into Kino der Toten
cd "$(dirname "$0")" || exit 1
GAME="$(pwd)"
# the libraries that travel with the game (SDL3, DXVK-Native) live in lib/
export LD_LIBRARY_PATH="$GAME/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
# the game's folder, for what it looks for there (a "vr" file: the headset; cmd.txt: console commands from outside)
export BO1_GAME_DIR="$GAME"
if [ -n "$1" ]; then
  exec ./BO1Zombies +set bo1_zombies 1 +set fs_b "$GAME" +set fs_h "$GAME" +set logfile 2 +set sv_maxclients 1 +map "$1"
fi
exec ./BO1Zombies +set bo1_zombies 1 +set fs_b "$GAME" +set fs_h "$GAME" +set logfile 2
