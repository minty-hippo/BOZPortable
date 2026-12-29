#!/bin/bash
# Build the Linux (x86_64) portable game on this machine: Ubuntu / Debian, including Ubuntu under WSL2 on Windows.
#   tools/linux/build_local.sh [--install-deps] [--portable]
# --install-deps installs the distribution's build packages with apt (asks for your password through sudo).
# --portable makes a folder that runs on other distributions too (SteamOS, Arch, Fedora...): FFmpeg is built into the
# program (built once, static, only its own codecs, as the arm64 build's) and libvpx and shaderc travel in lib/ with
# what they need; only the C library, the C++ runtime, the Vulkan loader and the window and audio systems are the
# system's. Release packages are made this way.
# SDL3 and DXVK-Native are built from source once (a few minutes) and cached in ~/.cache/BOZportable; later runs only
# rebuild the game. The game folder is build/linux-x64 (like build\win-x64 on Windows): the program, lib/ with the
# libraries it ships with, the data files and Play.sh. Imported game files (main, zone) put there are left alone.
#
# Renderer: the game's own Vulkan renderer (r_backend native, as on Windows) when libvulkan-dev and libshaderc-dev
# are installed; DXVK-Native (Direct3D 9 on Vulkan) is always built in as the fallback.
set -euo pipefail
SRC="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$SRC"
ARCH=x64
SDL_TAG=release-3.4.20
DXVK_TAG=v2.6.1
CACHE="${XDG_CACHE_HOME:-$HOME/.cache}/BOZportable"
JOBS="$(nproc 2>/dev/null || echo 4)"

APT_PACKAGES=(
  build-essential clang lld cmake ninja-build meson pkg-config git zip patchelf glslang-tools python3
  libvulkan-dev libshaderc-dev
  libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libswresample-dev libvpx-dev
  # SDL3's video, audio and input backends
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxfixes-dev libxtst-dev libxkbcommon-dev
  libwayland-dev wayland-protocols libdecor-0-dev libegl-dev libgl-dev libdrm-dev libgbm-dev
  libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev libibus-1.0-dev
)
INSTALL_DEPS=0
PORTABLE=0
for a in "$@"; do
  case "$a" in
    --install-deps) INSTALL_DEPS=1 ;;
    --portable) PORTABLE=1 ;;
  esac
done
if [ "$INSTALL_DEPS" = 1 ]; then
  echo "== installing build packages (apt)"
  sudo apt-get update
  sudo apt-get install -y "${APT_PACKAGES[@]}"
fi
missing=()
for cmd in clang clang++ cmake ninja meson pkg-config git; do
  command -v "$cmd" >/dev/null 2>&1 || missing+=("$cmd")
done
pcs=(vpx)
[ "$PORTABLE" = 1 ] || pcs+=(libavcodec libavformat libswscale libswresample)
for pc in "${pcs[@]}"; do
  pkg-config --exists "$pc" 2>/dev/null || missing+=("$pc (dev package)")
done
if [ ${#missing[@]} -gt 0 ]; then
  echo "Missing: ${missing[*]}"
  echo "Run: tools/linux/build_local.sh --install-deps   (or: sudo apt-get install ${APT_PACKAGES[*]})"
  exit 2
fi
mkdir -p "$CACHE"

# ---- SDL3 (Ubuntu 24.04 has no libsdl3-dev): built once, shared library
SDL="$CACHE/sdl3-$SDL_TAG"
if [ ! -f "$SDL/lib/cmake/SDL3/SDL3Config.cmake" ]; then
  echo "== building SDL3 $SDL_TAG (once)"
  T="$(mktemp -d)"
  git clone --depth 1 --branch "$SDL_TAG" https://github.com/libsdl-org/SDL.git "$T/sdl" </dev/null
  cmake -S "$T/sdl" -B "$T/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$SDL" \
    -DCMAKE_INSTALL_LIBDIR=lib -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_X11_XTEST=OFF
  cmake --build "$T/build" -j "$JOBS"
  cmake --install "$T/build"
  rm -rf "$T"
fi
export PKG_CONFIG_PATH="$SDL/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
# (DXVK's build asks for "SDL3", which pkg-config spells "sdl3": it finds this one through CMake)
export CMAKE_PREFIX_PATH="$SDL${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"

# ---- DXVK-Native (Direct3D 9 on Vulkan, SDL3 window system): the fallback renderer, built once
DXVK="$CACHE/dxvk-$DXVK_TAG-linux-$ARCH"
if [ ! -f "$DXVK/lib/libdxvk_d3d9.so" ] && [ ! -f "$DXVK/lib/libdxvk_d3d9.so.0" ]; then
  echo "== building DXVK-Native $DXVK_TAG (once)"
  T="$(mktemp -d)"
  git clone --depth 1 --recursive --shallow-submodules --branch "$DXVK_TAG" https://github.com/doitsujin/dxvk.git "$T/dxvk" </dev/null
  meson setup "$T/build" "$T/dxvk" --buildtype release --prefix "$DXVK" --libdir lib \
    -Denable_d3d9=true -Denable_d3d8=false -Denable_d3d10=false -Denable_d3d11=false -Denable_dxgi=false \
    -Ddxvk_native_wsi=sdl3
  meson compile -C "$T/build"
  meson install -C "$T/build"
  cp -R "$T/dxvk/include/native" "$DXVK/include/"
  rm -rf "$T"
fi

# ---- --portable: FFmpeg, static, only its own codecs: built once
FFMPEG_TAG=n7.1.1
if [ "$PORTABLE" = 1 ]; then
  FF="$CACHE/ffmpeg-$FFMPEG_TAG-linux-$ARCH"
  if [ ! -f "$FF/lib/pkgconfig/libavcodec.pc" ]; then
    echo "== building FFmpeg $FFMPEG_TAG, static (once)"
    T="$(mktemp -d)"
    git clone --depth 1 --branch "$FFMPEG_TAG" https://github.com/FFmpeg/FFmpeg.git "$T/ffmpeg" </dev/null
    ( cd "$T/ffmpeg" && ./configure --prefix="$FF" --cc=clang --cxx=clang++ \
        --enable-static --disable-shared --enable-pic --disable-programs --disable-doc --disable-autodetect \
        --disable-avdevice --disable-postproc --disable-avfilter --disable-x86asm \
      && make -j "$JOBS" && make install )
    rm -rf "$T"
  fi
  export PKG_CONFIG_PATH="$FF/lib/pkgconfig:$PKG_CONFIG_PATH"
fi

echo "== building the game"
OBJ="build/obj/linux-$ARCH"
# (the system's FFmpeg or the static one: a build folder made with the other starts again)
MODE=$([ "$PORTABLE" = 1 ] && echo portable || echo system)
if [ -f "$OBJ/CMakeCache.txt" ] && [ "$(cat "$OBJ/.bo1z-ffmpeg" 2>/dev/null || echo system)" != "$MODE" ]; then
  rm -rf "$OBJ"
fi
mkdir -p "$OBJ" && echo "$MODE" > "$OBJ/.bo1z-ffmpeg"
# a build folder made in another place (this folder copied or moved) has a CMake cache for that place: start it again
if [ -f "$OBJ/CMakeCache.txt" ] && ! grep -q "^CMAKE_HOME_DIRECTORY:INTERNAL=$SRC\$" "$OBJ/CMakeCache.txt"; then
  echo "== the build folder was made elsewhere: starting it again"
  rm -rf "$OBJ"
fi
cmake --preset "linux-$ARCH" -DDXVK_ROOT="$DXVK" -DSDL3_DIR="$SDL/lib/cmake/SDL3" 2>&1 | tee build-linux.log
cmake --build --preset "linux-$ARCH" -- -j "$JOBS" -k 0 2>&1 | tee -a build-linux.log

echo "== staging"
# the portable game folder: the program, lib/ (SDL3 and DXVK-Native travel with it; the rest are the distribution's
# libraries: FFmpeg, libvpx, Vulkan, shaderc), the data files and Play.sh
RUN="$SRC/build/linux-$ARCH"
mkdir -p "$RUN/lib" "$RUN/main" "$RUN/mods"
install -m 755 "$OBJ/BO1Zombies" "$RUN/BO1Zombies.new" && mv -f "$RUN/BO1Zombies.new" "$RUN/BO1Zombies"
for lib in "$SDL"/lib/libSDL3.so* "$DXVK"/lib/libdxvk_d3d9.so*; do
  [ -e "$lib" ] && cp -Pf "$lib" "$RUN/lib/"
done
patchelf --set-rpath '$ORIGIN/lib' "$RUN/BO1Zombies" 2>/dev/null || true
if [ "$PORTABLE" = 1 ]; then
  # the libraries it ships with: what the program needs, and what they need, apart from the system's own (the C
  # library, the C++ runtime, the Vulkan loader; the window and audio systems SDL loads itself)
  SYSTEM='^(ld-linux-x86-64|libc|libm|libdl|librt|libpthread|libresolv|libutil|libstdc\+\+|libgcc_s|libatomic|libvulkan|libSDL3|libdxvk_d3d9)\.so'
  ship() {
    readelf -d "$1" 2>/dev/null | sed -n 's/.*Shared library: \[\(.*\)\]/\1/p' | while read -r so; do
      echo "$so" | grep -Eq "$SYSTEM" && continue
      [ -e "$RUN/lib/$so" ] && continue
      p="$(ldconfig -p 2>/dev/null | awk -v n="$so" '$1 == n && /x86-64/ { print $NF; exit }')"
      [ -n "$p" ] || for d in ${LIBRARY_PATH//:/ } /usr/lib/x86_64-linux-gnu /lib/x86_64-linux-gnu; do
        [ -e "$d/$so" ] && { p="$d/$so"; break; }
      done
      if [ -n "$p" ] && [ -e "$p" ]; then
        cp -L "$p" "$RUN/lib/$so"
        echo "  ships $so"
        ship "$RUN/lib/$so"
      else
        echo "  !! $so not found"
      fi
    done
  }
  ship "$RUN/BO1Zombies"
  for lib in "$RUN"/lib/libSDL3.so.0 "$RUN"/lib/libdxvk_d3d9.so.0; do [ -e "$lib" ] && ship "$lib"; done
  if readelf -d "$RUN/BO1Zombies" | grep -q "libav"; then echo "!! the program still needs a shared FFmpeg"; exit 1; fi
fi
[ -f localization.txt ] && cp -f localization.txt "$RUN/"
[ -d data/main ] && cp -R data/main/. "$RUN/main/"
[ -d mods ] && cp -R mods/. "$RUN/mods/"
cp -f Play.sh "$RUN/Play.sh" 2>/dev/null && chmod +x "$RUN/Play.sh" || true
# the launcher's fonts (DejaVu: free to pass on, its licence with it), for systems without them (SteamOS)
mkdir -p "$RUN/launcher/fonts"
for f in DejaVuSans.ttf DejaVuSans-Bold.ttf DejaVuSansCondensed-Bold.ttf; do
  for d in /usr/share/fonts/truetype/dejavu /usr/share/fonts/TTF /usr/share/fonts/dejavu; do
    [ -f "$d/$f" ] && { cp -f "$d/$f" "$RUN/launcher/fonts/"; break; }
  done
done
for l in /usr/share/doc/fonts-dejavu-core/copyright /usr/share/licenses/ttf-dejavu/LICENSE; do
  [ -f "$l" ] && { cp -f "$l" "$RUN/launcher/fonts/DejaVu-LICENSE.txt"; break; }
done
git rev-parse HEAD > "$RUN/SOURCE_COMMIT" 2>/dev/null || date > "$RUN/SOURCE_COMMIT"
echo "== done: $RUN/BO1Zombies"
