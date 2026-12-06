#!/bin/sh
# BO1 Zombies portable (macOS). Double-click to play: the Black Ops front end opens on the Zombies menu.
# The first run asks for your Black Ops folder and imports the Zombies files into this folder.
# ./Play.command zombie_theater  -> straight into Kino der Toten
cd "$(dirname "$0")" || exit 1
GAME="$(pwd)"
xattr -dr com.apple.quarantine "$GAME" 2>/dev/null
# bundled libraries (SDL3, DXVK, MoltenVK, ffmpeg) live in lib/
export DYLD_FALLBACK_LIBRARY_PATH="$GAME/lib:${DYLD_FALLBACK_LIBRARY_PATH:-/usr/local/lib:/usr/lib}"
export SDL_VULKAN_LIBRARY="$GAME/lib/libMoltenVK.dylib"
if [ -n "$1" ]; then
  exec ./BO1Zombies +set bo1_zombies 1 +set fs_b "$GAME" +set fs_h "$GAME" +set logfile 2 +set sv_maxclients 1 +map "$1"
fi
exec ./BO1Zombies +set bo1_zombies 1 +set fs_b "$GAME" +set fs_h "$GAME" +set logfile 2
