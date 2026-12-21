#!/bin/bash
# Build the macOS (Apple Silicon) portable game on this Mac - the same steps as .github/workflows/macos.yml.
#   tools/macos/build_local.sh [output.zip]
# Needs the Xcode command line tools and Homebrew (https://brew.sh). The first run builds DXVK-Native (a few
# minutes, cached in ~/Library/Caches/BOZportable); later runs only rebuild the game.
set -euo pipefail
SRC="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:-$SRC/BO1Zombies-Portable-macOS-arm64.zip}"
ARCH=arm64
DXVK_TAG=v2.6.1
cd "$SRC"

xcode-select -p >/dev/null 2>&1 || { echo "Install the Xcode command line tools first: xcode-select --install"; exit 2; }
BREW="$(command -v brew || true)"
[ -z "$BREW" ] && [ -x /opt/homebrew/bin/brew ] && BREW=/opt/homebrew/bin/brew
[ -z "$BREW" ] && { echo "Homebrew is needed: https://brew.sh"; exit 2; }
eval "$("$BREW" shellenv)"
brew list dylibbundler cmake ninja meson pkg-config glslang molten-vk vulkan-loader vulkan-headers sdl3 ffmpeg libvpx >/dev/null 2>&1 ||
  brew install dylibbundler cmake ninja meson pkg-config glslang molten-vk vulkan-loader vulkan-headers sdl3 ffmpeg libvpx

# sse2neon (x86 SSE intrinsics on ARM NEON) at a fixed release: master can change under every fresh build
SSE2NEON_TAG=v1.9.1
if [ ! -f third_party/sse2neon/sse2neon.h ]; then
  mkdir -p third_party/sse2neon
  curl -fsSL "https://raw.githubusercontent.com/DLTcollab/sse2neon/$SSE2NEON_TAG/sse2neon.h" -o third_party/sse2neon/sse2neon.h.part
  mv third_party/sse2neon/sse2neon.h.part third_party/sse2neon/sse2neon.h
fi

KEY=$(cat tools/macos/dxvk-patches/*.patch | shasum | cut -c1-12)
DXVK="$HOME/Library/Caches/BOZportable/dxvk-$DXVK_TAG-$ARCH-$KEY"
if [ ! -f "$DXVK/lib/libdxvk_d3d9.0.dylib" ]; then
  echo "== building DXVK-Native $DXVK_TAG (once)"
  T="$(mktemp -d)"
  git clone --depth 1 --recursive --shallow-submodules --branch "$DXVK_TAG" https://github.com/doitsujin/dxvk.git "$T/dxvk" </dev/null
  for p in tools/macos/dxvk-patches/*.patch; do git -C "$T/dxvk" apply "$SRC/$p"; done
  meson setup "$T/build" "$T/dxvk" --buildtype release --prefix "$DXVK" \
    -Denable_d3d9=true -Denable_d3d8=false -Denable_d3d10=false -Denable_d3d11=false -Denable_dxgi=false \
    -Ddxvk_native_wsi=sdl3 -Dcpp_args="-include cstddef -include cstdint -include cstring"
  meson compile -C "$T/build"
  meson install -C "$T/build"
  cp -R "$T/dxvk/include/native" "$DXVK/include/"
fi
mkdir -p deps
rm -rf "deps/macos-$ARCH"
ln -s "$DXVK" "deps/macos-$ARCH"

echo "== building the game"
# a build folder made in another place (this folder copied or moved) has a CMake cache for that place: start it again
CACHE="build/obj/macos-$ARCH/CMakeCache.txt"
if [ -f "$CACHE" ] && ! grep -q "^CMAKE_HOME_DIRECTORY:INTERNAL=$SRC\$" "$CACHE"; then
  echo "== the build folder was made elsewhere: starting it again"
  rm -rf "build/obj/macos-$ARCH"
fi
cmake --preset "macos-$ARCH" -DCMAKE_PREFIX_PATH="$(brew --prefix)"
cmake --build --preset "macos-$ARCH"

echo "== staging"
STAGE="$SRC/stage/BO1Zombies-Portable-macOS-$ARCH"
rm -rf "$SRC/stage"
mkdir -p "$STAGE/lib"
cp "build/obj/macos-$ARCH/BO1Zombies" "$STAGE/lib/BO1Zombies"
dylibbundler -of -b -cd -x "$STAGE/lib/BO1Zombies" -d "$STAGE/lib" -p @executable_path/ \
  -s "deps/macos-$ARCH/lib" -s "$(brew --prefix)/lib"
cp "$(brew --prefix molten-vk)"/lib/libMoltenVK.dylib "$STAGE/lib/"
chmod u+w "$STAGE"/lib/*.dylib
install_name_tool -id @executable_path/libMoltenVK.dylib "$STAGE/lib/libMoltenVK.dylib"
[ -f "$STAGE/lib/libSDL3.0.dylib" ] || cp "$(brew --prefix sdl3)"/lib/libSDL3.0.dylib "$STAGE/lib/"
# one rpath only (a duplicate is fatal for newer dyld)
while [ "$(otool -l "$STAGE/lib/BO1Zombies" | grep -c 'path @executable_path/')" -gt 1 ]; do
  install_name_tool -delete_rpath @executable_path/ "$STAGE/lib/BO1Zombies"
done
# Zero-dylib trampoline at $STAGE/BO1Zombies clears com.apple.quarantine on lib/ BEFORE dyld maps dylibs
clang -O2 -Wall -Wextra -arch "$ARCH" -mmacosx-version-min=12.0 "$SRC/tools/macos/bo1_trampoline.c" -o "$STAGE/BO1Zombies"
codesign --force -s - "$STAGE"/lib/*.dylib "$STAGE/lib/BO1Zombies" "$STAGE/BO1Zombies"
[ -d data/main ] && mkdir -p "$STAGE/main" && cp -r data/main/. "$STAGE/main/"
cp Play.command "$STAGE/" && chmod +x "$STAGE/Play.command" "$STAGE/lib/BO1Zombies" "$STAGE/BO1Zombies"
git rev-parse HEAD > "$STAGE/../SOURCE_COMMIT" 2>/dev/null || date > "$STAGE/../SOURCE_COMMIT"
rm -f "$OUT"
(cd "$SRC/stage" && zip -qr --symlinks "$OUT" "BO1Zombies-Portable-macOS-$ARCH" SOURCE_COMMIT)

# the portable game folder, as on Windows (build\win-x64): build/macos-arm64 holds only what the game needs to run.
# The compiler's files stay in build/obj/macos-arm64. Folders the player's game creates there (main and zone with the
# imported game files, launcher settings, players) are left alone; main receives the shipped data files.
RUN="$SRC/build/macos-$ARCH"
mkdir -p "$RUN/main" "$RUN/mods"
cp -f "$STAGE/BO1Zombies" "$STAGE/Play.command" "$RUN/"
rm -rf "$RUN/lib" && cp -R "$STAGE/lib" "$RUN/lib"
[ -f localization.txt ] && cp -f localization.txt "$RUN/"
[ -d data/main ] && cp -R data/main/. "$RUN/main/"
[ -d mods ] && cp -R mods/. "$RUN/mods/"
cp -f "$STAGE/../SOURCE_COMMIT" "$RUN/SOURCE_COMMIT"
rm -rf "$SRC/stage"
echo "== done: $OUT (game folder: $RUN)"
