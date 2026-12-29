#!/bin/bash
# Build the Linux arm64 portable game (the Steam Frame; other SteamOS / Linux arm64 devices) on an x86_64 Linux: Ubuntu
# 24.04, including Ubuntu under WSL2 on Windows, with the packages tools/linux/build_local.sh uses (clang, lld, cmake,
# ninja, meson, git) plus dpkg-deb and python3. No root needed and no arm64 packages installed: a sysroot of Ubuntu's
# arm64 packages is made in ~/.cache/BOZportable (tools/linux/arm64_sysroot.py), and SDL3 and FFmpeg are built for arm64
# once and cached there. The game folder is build/linux-arm64: the program, lib/ with the libraries it ships with (SDL3,
# libvpx, shaderc and theirs; the device's own C library, C++ runtime and Vulkan loader are used), the data files and
# Play.sh. The renderer is the game's own Vulkan one (no DXVK on arm64, as on Android).
#   tools/linux/build_arm64.sh
set -euo pipefail
SRC="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$SRC"
SDL_TAG=release-3.4.20
FFMPEG_TAG=n7.1.1
DXVK_TAG=v2.6.1
CACHE="${XDG_CACHE_HOME:-$HOME/.cache}/BOZportable"
JOBS="$(nproc 2>/dev/null || echo 4)"
SYSROOT="$CACHE/sysroot-arm64-noble"
TC="$SRC/tools/linux/aarch64-linux.cmake"
missing=()
for cmd in clang clang++ ld.lld cmake ninja git python3 dpkg-deb make readelf; do
  command -v "$cmd" >/dev/null 2>&1 || missing+=("$cmd")
done
if [ ${#missing[@]} -gt 0 ]; then
  echo "Missing: ${missing[*]} (sudo apt-get install clang lld cmake ninja-build git python3 dpkg make binutils)"
  exit 2
fi
mkdir -p "$CACHE"
AR="$(command -v llvm-ar || command -v llvm-ar-18 || echo ar)"
NM="$(command -v llvm-nm || command -v llvm-nm-18 || echo nm)"
RANLIB="$(command -v llvm-ranlib || command -v llvm-ranlib-18 || echo ranlib)"

# ---- the sysroot (once)
if [ ! -f "$SYSROOT/.bo1z-sysroot" ]; then
  echo "== making the arm64 sysroot (once)"
  python3 "$SRC/tools/linux/arm64_sysroot.py" "$SYSROOT"
fi
export BO1Z_SYSROOT="$SYSROOT"
# what the builds below install goes into the sysroot's /usr/local (pkg-config finds it there)
LOCAL="$SYSROOT/usr/local"

# ---- SDL3, shared (once)
if [ ! -f "$LOCAL/lib/cmake/SDL3/SDL3Config.cmake" ]; then
  echo "== building SDL3 $SDL_TAG for arm64 (once)"
  T="$(mktemp -d)"
  git clone --depth 1 --branch "$SDL_TAG" https://github.com/libsdl-org/SDL.git "$T/sdl" </dev/null
  cmake -S "$T/sdl" -B "$T/build" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$TC" -DBO1Z_SYSROOT="$SYSROOT" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$LOCAL" -DCMAKE_INSTALL_LIBDIR=lib \
    -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_X11_XTEST=OFF
  cmake --build "$T/build" -j "$JOBS"
  cmake --install "$T/build"
  rm -rf "$T"
fi

# ---- FFmpeg, static, only its own codecs (as the Android build's): built once
if [ ! -f "$LOCAL/lib/pkgconfig/libavcodec.pc" ]; then
  echo "== building FFmpeg $FFMPEG_TAG for arm64 (once)"
  T="$(mktemp -d)"
  git clone --depth 1 --branch "$FFMPEG_TAG" https://github.com/FFmpeg/FFmpeg.git "$T/ffmpeg" </dev/null
  ( cd "$T/ffmpeg" && ./configure --prefix=/usr/local --enable-cross-compile --arch=aarch64 --target-os=linux \
      --cc=clang --cxx=clang++ --ld=clang --ar="$AR" --nm="$NM" --ranlib="$RANLIB" \
      --extra-cflags="--target=aarch64-linux-gnu --sysroot=$SYSROOT" \
      --extra-ldflags="--target=aarch64-linux-gnu --sysroot=$SYSROOT -fuse-ld=lld" \
      --enable-static --disable-shared --enable-pic --disable-programs --disable-doc --disable-autodetect \
      --disable-avdevice --disable-postproc --disable-avfilter \
    && make -j "$JOBS" && make install DESTDIR="$SYSROOT" )
  rm -rf "$T"
fi

# ---- the OpenXR loader (once): SteamOS on the Steam Frame has the runtime (SteamVR) but no system loader, so the game
# ships Khronos's (the game loads it at run time: vr/bo1_xr.cpp)
OPENXR_TAG=main
if [ ! -f "$LOCAL/lib/libopenxr_loader.so.1" ]; then
  echo "== building the OpenXR loader $OPENXR_TAG for arm64 (once)"
  T="$(mktemp -d)"
  git clone --depth 1 --branch "$OPENXR_TAG" https://github.com/KhronosGroup/OpenXR-SDK.git "$T/openxr" </dev/null
  cmake -S "$T/openxr" -B "$T/build" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$TC" -DBO1Z_SYSROOT="$SYSROOT" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$LOCAL" -DCMAKE_INSTALL_LIBDIR=lib -DDYNAMIC_LOADER=ON \
    -DBUILD_TESTS=OFF -DBUILD_API_LAYERS=OFF -DBUILD_WITH_SYSTEM_JSONCPP=OFF \
    -DBUILD_WITH_XCB_HEADERS=OFF -DBUILD_WITH_WAYLAND_HEADERS=OFF
  cmake --build "$T/build" -j "$JOBS"
  cmake --install "$T/build"
  rm -rf "$T"
fi

# ---- DXVK's Direct3D 9 headers only (no DXVK library on arm64)
DXVKH="$CACHE/dxvk-headers-$DXVK_TAG"
if [ ! -f "$DXVKH/include/native/directx/d3d9.h" ]; then
  echo "== getting DXVK's headers $DXVK_TAG (once)"
  rm -rf "$DXVKH"
  git clone --depth 1 --branch "$DXVK_TAG" https://github.com/doitsujin/dxvk.git "$DXVKH" </dev/null
  git -C "$DXVKH" submodule update --init --depth 1 include/native/directx </dev/null
fi

echo "== building the game (arm64)"
OBJ="build/obj/linux-arm64"
if [ -f "$OBJ/CMakeCache.txt" ] && ! grep -q "^CMAKE_HOME_DIRECTORY:INTERNAL=$SRC\$" "$OBJ/CMakeCache.txt"; then
  rm -rf "$OBJ"
fi
cmake --preset linux-arm64 -DBO1Z_SYSROOT="$SYSROOT" -DDXVK_ROOT="$DXVKH" -DSDL3_DIR="$LOCAL/lib/cmake/SDL3" \
  2>&1 | tee build-linux-arm64.log
cmake --build --preset linux-arm64 -- -j "$JOBS" -k 0 2>&1 | tee -a build-linux-arm64.log

echo "== staging"
RUN="$SRC/build/linux-arm64"
mkdir -p "$RUN/lib" "$RUN/main" "$RUN/mods"
install -m 755 "$OBJ/BO1Zombies" "$RUN/BO1Zombies.new" && mv -f "$RUN/BO1Zombies.new" "$RUN/BO1Zombies"
# the libraries it ships with: what the program needs, and what they need, from the sysroot, apart from the device's
# own (the C library, the C++ runtime, the Vulkan loader, the window and audio systems SDL loads itself)
SYSTEM='^(ld-linux-aarch64|libc|libm|libdl|librt|libpthread|libresolv|libutil|libstdc\+\+|libgcc_s|libatomic|libvulkan)\.so'
ship() {
  readelf -d "$1" 2>/dev/null | sed -n 's/.*Shared library: \[\(.*\)\]/\1/p' | while read -r so; do
    echo "$so" | grep -Eq "$SYSTEM" && continue
    [ -e "$RUN/lib/$so" ] && continue
    for d in "$LOCAL/lib" "$SYSROOT/usr/lib/aarch64-linux-gnu" "$SYSROOT/lib/aarch64-linux-gnu"; do
      if [ -e "$d/$so" ]; then
        cp -L "$d/$so" "$RUN/lib/$so"
        echo "  ships $so"
        ship "$RUN/lib/$so"
        break
      fi
    done
  done
}
ship "$RUN/BO1Zombies"
# the OpenXR loader, loaded at run time (not a link-time dependency)
if [ -f "$LOCAL/lib/libopenxr_loader.so.1" ]; then
  cp -L "$LOCAL/lib/libopenxr_loader.so.1" "$RUN/lib/libopenxr_loader.so.1"
  echo "  ships libopenxr_loader.so.1"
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
# the package: no debug information (the build folder keeps it, for symbolizing profiles and crashes) and no build
# machine paths (its home folder, in the bundled libraries' strings)
STRIP=$(command -v llvm-strip || command -v llvm-strip-18 || command -v aarch64-linux-gnu-strip || true)
if [ -n "$STRIP" ]; then
  "$STRIP" --strip-all "$RUN/BO1Zombies"
  for so in "$RUN"/lib/*.so*; do [ -f "$so" ] && [ ! -L "$so" ] && "$STRIP" --strip-unneeded "$so"; done
fi
python3 tools/scrub_build_paths.py "$RUN" || { echo "!! build paths left in $RUN"; exit 1; }
echo "== done: $RUN/BO1Zombies"
