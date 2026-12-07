#!/bin/bash
# BOZportable Mac test loop. Double-click once and leave the Terminal window open; close it to stop.
#   _claude_xfer/build.zip  -> a new CI build: unpacked over the game folder (BO1Zombies, lib/, Play.command)
#   _claude_xfer/go.txt     -> line 1: seconds to run, line 2: extra arguments, line 3: map (or "frontend")
#   _claude_xfer/done.txt   <- run=N, exit code, times;  run.log <- game stdout/stderr;  shot.png <- screenshot
X="$(cd "$(dirname "$0")" && pwd)"
GAME="$(cd "$X/../bo1-zombies-decompiled-main" && pwd)"
RUN=0
[ -f "$X/done.txt" ] && RUN=$(sed -n 's/.*run=\([0-9]*\).*/\1/p' "$X/done.txt" | head -1)
echo "BOZportable Mac watcher: game folder $GAME (close this window to stop)"
while true; do
  if [ -f "$X/src.tgz" ]; then
    # source from Claude: build here (tools/macos/build_local.sh), then apply it like a downloaded build
    echo "$(date +%T) building from source"
    B="$X/../_build"; mkdir -p "$B"; rm -rf "$B/src"; mkdir "$B/src"
    tar xzf "$X/src.tgz" -C "$B/src" && mv -f "$X/src.tgz" "$X/src.built.tgz"
    ( cd "$B/src" && bash tools/macos/build_local.sh "$X/build.tmp.zip" ) > "$X/build.log" 2>&1
    EC=$?
    echo "build exit=$EC $(date +%T) $(cat "$B/src/SOURCE_COMMIT" 2>/dev/null)" > "$X/build_done.txt"
    echo "$(date +%T) build exit=$EC"
    [ $EC -eq 0 ] && mv -f "$X/build.tmp.zip" "$X/build.zip"
  fi
  if [ -f "$X/build.zip" ]; then
    echo "$(date +%T) applying new build"
    rm -rf "$X/_unz" && mkdir "$X/_unz" && unzip -q -o "$X/build.zip" -d "$X/_unz"
    SRC="$(dirname "$(find "$X/_unz" -name BO1Zombies -type f | head -1)")"
    if [ -n "$SRC" ] && [ -f "$SRC/BO1Zombies" ]; then
      rm -f "$GAME/BO1Zombies" && cp -f "$SRC/BO1Zombies" "$SRC/Play.command" "$GAME/" && rm -rf "$GAME/lib" && cp -R "$SRC/lib" "$GAME/lib"
      xattr -dr com.apple.quarantine "$GAME/BO1Zombies" "$GAME/lib" 2>/dev/null
      echo "build applied $(date +%T) $(cat "$X/_unz/SOURCE_COMMIT" 2>/dev/null)" > "$X/build_applied.txt"
    else
      echo "build.zip had no BO1Zombies $(date +%T)" > "$X/build_applied.txt"
    fi
    rm -rf "$X/_unz"; mv -f "$X/build.zip" "$X/build.applied.zip"
  fi
  if [ -f "$X/go.txt" ]; then
    SECS=$(sed -n 1p "$X/go.txt"); ARGS=$(sed -n 2p "$X/go.txt"); MAP=$(sed -n 3p "$X/go.txt")
    rm -f "$X/go.txt" "$X/shot.png" "$GAME/bo1_crash.log"
    [ -z "$SECS" ] && SECS=30
    RUN=$((RUN+1)); START=$(date +%T)
    echo "$START run $RUN: ${SECS}s $ARGS $MAP"
    MAPARG=""; [ -n "$MAP" ] && [ "$MAP" != "frontend" ] && MAPARG="+set sv_maxclients 1 +map $MAP"
    ( cd "$GAME" && export DYLD_FALLBACK_LIBRARY_PATH="$GAME/lib:/usr/local/lib:/usr/lib" SDL_VULKAN_LIBRARY="$GAME/lib/libMoltenVK.dylib" &&
      exec ./BO1Zombies +set bo1_zombies 1 +set fs_b "$GAME" +set fs_h "$GAME" +set logfile 2 $ARGS $MAPARG ) > "$X/run.log" 2>&1 &
    PID=$!; T=0; SHOT=$((SECS*2/3)); KILLED=0
    while kill -0 $PID 2>/dev/null; do
      sleep 1; T=$((T+1))
      [ $T -eq $SHOT ] && screencapture -x "$X/shot.png" 2>/dev/null
      if [ $T -ge $SECS ]; then kill $PID 2>/dev/null; sleep 2; kill -9 $PID 2>/dev/null; KILLED=1; fi
    done
    wait $PID; EC=$?
    cp -f "$GAME/bo1_crash.log" "$X/bo1_crash.log" 2>/dev/null || rm -f "$X/bo1_crash.log"
    cp -f "$GAME/main/console_mp.log" "$X/console_mp.log" 2>/dev/null
    echo "exit=$EC killed=$KILLED after ${T}s run=$RUN started=$START finished=$(date +%T)" > "$X/done.txt"
    echo "$(date +%T) run $RUN done: exit=$EC killed=$KILLED"
  fi
  sleep 2
done
