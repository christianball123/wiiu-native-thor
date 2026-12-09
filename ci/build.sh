#!/bin/bash
# Wii U Native for Linux: the whole build, from the newest Fractal (dfdx047/Fractal) to the AppImage, on a native arm64 Ubuntu 24.04 machine
# (GitHub's ubuntu-24.04-arm runner; .github/workflows/release.yml runs it). Nothing is cross-compiled.
#
#   ci/build.sh <version> <out folder>
#     env: FRACTAL_REF   the dfdx047/Fractal commit or branch to build (default: its default branch)
#          W             the work folder (default: ./work)
# Writes <out>/WiiUNative-aarch64.AppImage, its .sha256, and <out>/notes.md.
set -euo pipefail
VER=${1:?version}; OUT=$(mkdir -p "${2:?out folder}" && cd "$2" && pwd)
HERE=$(cd "$(dirname "$0")/.." && pwd)
W=$(mkdir -p "${W:-$HERE/work}" && cd "${W:-$HERE/work}" && pwd)
J=$(nproc)
PFX=$W/prefix
DL=$W/dl; mkdir -p "$DL" "$PFX"
say() { echo; echo "=== $*"; }
fetch() { [ -s "$DL/$2" ] || curl -fL --retry 4 -o "$DL/$2" "$1"; }
[ "$(uname -m)" = aarch64 ] || { echo "ci/build.sh builds natively on arm64 (this is $(uname -m))"; exit 1; }

say "tools"
SUDO=; [ "$(id -u)" = 0 ] || SUDO=sudo
$SUDO apt-get update -q
$SUDO apt-get install -y -q --no-install-recommends clang lld llvm cmake ninja-build pkg-config patch patchelf squashfs-tools zstd git curl zip unzip tar ca-certificates \
  python3 autoconf autoconf-archive automake libtool bison flex nasm gcc g++ \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxfixes-dev libxss-dev libxtst-dev libxkbcommon-dev libxinerama-dev \
  libwayland-dev wayland-protocols libegl-dev libgles-dev libgl-dev libpipewire-0.3-dev libpulse-dev libasound2-dev libudev-dev \
  libdbus-1-dev libdrm-dev libgbm-dev libvulkan-dev zlib1g-dev
export CC=clang CXX=clang++
# a newer CMake than Ubuntu 24.04's for vcpkg's ports
python3 -m pip install -q --break-system-packages --user "cmake==3.31.6" && export PATH="$HOME/.local/bin:$PATH"
cmake --version | head -1

say "SDL 3.2.26"
fetch https://github.com/libsdl-org/SDL/releases/download/release-3.2.26/SDL3-3.2.26.tar.gz SDL3-3.2.26.tar.gz
rm -rf "$W/sdl" && mkdir -p "$W/sdl" && tar xzf "$DL/SDL3-3.2.26.tar.gz" -C "$W/sdl" --strip-components=1
cmake -S "$W/sdl" -B "$W/sdl/b" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PFX" -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_STATIC=OFF \
  -DSDL_INSTALL_DOCS=OFF -DSDL_CAMERA=OFF -DSDL_JACK=OFF -DSDL_SNDIO=OFF -DSDL_IBUS=OFF -DSDL_KMSDRM=OFF -DSDL_WAYLAND_LIBDECOR=OFF >/dev/null
cmake --build "$W/sdl/b" -j"$J" >/dev/null && cmake --install "$W/sdl/b" >/dev/null

say "Fractal (dfdx047/Fractal)"
if [ ! -d "$W/fractal/.git" ]; then git clone -q https://github.com/dfdx047/Fractal.git "$W/fractal"; fi
( cd "$W/fractal" && git fetch -q origin && git checkout -q -f "${FRACTAL_REF:-origin/HEAD}" && git clean -qfdx -e dependencies/vcpkg )
FR=$(cd "$W/fractal" && git rev-parse HEAD); FR_DATE=$(cd "$W/fractal" && git log -1 --format=%cs)
echo "Fractal $FR ($FR_DATE)"
( cd "$W/fractal"
  git submodule update --init --depth 1 dependencies/ZArchive dependencies/cubeb dependencies/Vulkan-Headers dependencies/imgui dependencies/xbyak_aarch64
  git -C dependencies/cubeb submodule update --init --depth 1
  git submodule update --init dependencies/vcpkg )
python3 "$HERE/port/patch_fractal.py" "$W/fractal"

say "the emulator and game runner (wiiu-run)"
export VCPKG_FORCE_SYSTEM_BINARIES=1
# Fractal's Android builds are optimized with its profile (src/android/pgo/fractal.profdata, PGO), made by a newer clang
# than Ubuntu's: that clang from apt.llvm.org, if it reads the profile. If anything about it fails, the build is the plain one.
PROF="$W/fractal/src/android/pgo/fractal.profdata"
FR_CC=clang; FR_CXX=clang++; FR_PGO=""
if [ -f "$PROF" ]; then
  for v in 22 21 20; do
    command -v "clang-$v" >/dev/null 2>&1 || { curl -fsSL --retry 3 https://apt.llvm.org/llvm.sh -o "$DL/llvm.sh" && $SUDO bash "$DL/llvm.sh" "$v" >/dev/null 2>&1 || true; }
    if command -v "clang-$v" >/dev/null 2>&1 && command -v "llvm-profdata-$v" >/dev/null 2>&1 && "llvm-profdata-$v" show "$PROF" >/dev/null 2>&1 \
       && [ -x "/usr/lib/llvm-$v/bin/ld.lld" ]; then
      FR_CC="clang-$v"; FR_CXX="clang++-$v"; FR_PGO="$PROF"; break
    fi
  done
fi
build_wiiu_run() { # <C compiler> <C++ compiler> <PGO profile or empty> <build folder>
  local extra=(); [ -n "$3" ] && extra=(-DFRACTAL_PGO="$3" -DCMAKE_AR="$(command -v llvm-ar-${1#clang-})" -DCMAKE_RANLIB="$(command -v llvm-ranlib-${1#clang-})")
  cmake -S "$W/fractal" -B "$4" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER="$1" -DCMAKE_CXX_COMPILER="$2" \
    -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld -DCMAKE_PREFIX_PATH="$PFX" -DSDL3_DIR="$PFX/lib/cmake/SDL3" -DVCPKG_TARGET_TRIPLET=arm64-linux "${extra[@]}" \
    -DEMULATOR_VERSION_MAJOR="$(echo "$VER" | cut -d. -f1)" -DEMULATOR_VERSION_MINOR="$(echo "$VER" | cut -d. -f2)" -DEMULATOR_VERSION_PATCH="$(echo "$VER" | cut -d. -f3)" &&
  cmake --build "$4" -j"$J" --target wiiu-run -- -k 0
}
PGO_NOTE="no (the plain build)"
if [ -n "$FR_PGO" ] && build_wiiu_run "$FR_CC" "$FR_CXX" "$FR_PGO" "$W/fb"; then
  PGO_NOTE="yes ($FR_CXX, Fractal's Android profile)"
else
  [ -n "$FR_PGO" ] && echo "the PGO build failed: the plain build instead"
  rm -rf "$W/fb"
  build_wiiu_run clang clang++ "" "$W/fb"
fi
echo "PGO: $PGO_NOTE"

say "the bottom-screen window (wiiu-bottom)"
cmake -S "$HERE/bottom" -B "$W/bb" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$PFX" >/dev/null
cmake --build "$W/bb" -j"$J"

say "the launcher (wiiu-native)"
[ -d "$W/imgui" ] || git clone -q --depth 1 --branch v1.92.5 https://github.com/ocornut/imgui.git "$W/imgui"
[ -d "$W/stb" ] || git clone -q --depth 1 https://github.com/nothings/stb.git "$W/stb"
cmake -S "$HERE/launcher" -B "$W/la" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$PFX" -DIMGUI_DIR="$W/imgui" -DSTB_DIR="$W/stb" >/dev/null
cmake --build "$W/la" -j"$J"

say "fonts, graphic packs and the AppImage runtime"
fetch https://github.com/rsms/inter/releases/download/v4.1/Inter-4.1.zip inter.zip
rm -rf "$W/inter" && mkdir -p "$W/inter" && unzip -q -j "$DL/inter.zip" extras/ttf/Inter-Regular.ttf extras/ttf/Inter-SemiBold.ttf extras/ttf/InterDisplay-Bold.ttf LICENSE.txt -d "$W/inter"
GP_JSON=$(curl -fsSL --retry 3 https://api.github.com/repos/cemu-project/cemu_graphic_packs/releases/latest)
GP_TAG=$(echo "$GP_JSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["tag_name"])')
GP_URL=$(echo "$GP_JSON" | python3 -c 'import json,sys; a=[x["browser_download_url"] for x in json.load(sys.stdin)["assets"] if x["name"].endswith(".zip")]; print(a[0])')
fetch "$GP_URL" "graphicpacks-$GP_TAG.zip"
rm -rf "$W/gp" && mkdir -p "$W/gp" && unzip -q "$DL/graphicpacks-$GP_TAG.zip" -d "$W/gp" && echo "$GP_TAG" > "$W/gp/version.txt"
echo "graphic packs $GP_TAG"
fetch https://github.com/AppImage/type2-runtime/releases/download/continuous/runtime-aarch64 runtime-aarch64

say "the AppImage"
A=$W/AppDir; S=$A/usr/share/wiiu-native
rm -rf "$A"; mkdir -p "$A/usr/bin" "$A/usr/lib" "$S/fonts" "$A/usr/share/applications" "$A/usr/share/icons/hicolor/256x256/apps"
WR=$(find "$W/fb" "$W/fractal/bin" -maxdepth 4 -name wiiu-run -type f 2>/dev/null | head -1); [ -n "$WR" ] || { echo "wiiu-run was not built"; exit 1; }
cp "$WR" "$A/usr/bin/"
cp "$W/bb/wiiu-bottom" "$W/la/wiiu-native" "$A/usr/bin/"
strip "$A/usr/bin/wiiu-run" "$A/usr/bin/wiiu-bottom" "$A/usr/bin/wiiu-native"
for p in wiiu-run wiiu-bottom wiiu-native; do patchelf --set-rpath '$ORIGIN/../lib' "$A/usr/bin/$p"; done
cp -L "$PFX/lib/libSDL3.so.0" "$A/usr/lib/"; strip "$A/usr/lib/libSDL3.so.0"
cp -a "$W/fractal/bin/gameProfiles" "$W/fractal/bin/resources" "$S/"
cp -a "$W/gp" "$S/graphicPacks"
cp "$W/inter/Inter-Regular.ttf" "$W/inter/Inter-SemiBold.ttf" "$W/inter/InterDisplay-Bold.ttf" "$S/fonts/"
cp "$W/inter/LICENSE.txt" "$S/fonts/Inter-LICENSE.txt"
cp "$HERE/appimage/install-max-clocks.sh" "$HERE/appimage/wiiu-native.png" "$S/"
cp "$W/fractal/LICENSE.txt" "$S/LICENSE-Fractal-Cemu.txt"
cp "$HERE/LICENSE" "$S/LICENSE" 2>/dev/null || true
echo "$VER" > "$S/VERSION"; echo "${FR:0:12}" > "$S/FRACTAL_COMMIT"
cp "$HERE/appimage/wiiu-native.png" "$A/usr/share/icons/hicolor/256x256/apps/"; cp "$HERE/appimage/wiiu-native.png" "$A/"; ln -sf wiiu-native.png "$A/.DirIcon"
sed "s/^X-AppImage-Version=.*/X-AppImage-Version=$VER/" "$HERE/appimage/wiiu-native.desktop" > "$A/wiiu-native.desktop"; cp "$A/wiiu-native.desktop" "$A/usr/share/applications/"
cp "$HERE/appimage/AppRun" "$A/AppRun"; chmod 755 "$A/AppRun"
echo "--- libraries the programs need:"; for p in wiiu-run wiiu-bottom wiiu-native; do echo "$p:"; readelf -d "$A/usr/bin/$p" | grep NEEDED; done
SQ=$W/AppDir.squashfs; rm -f "$SQ"
mksquashfs "$A" "$SQ" -root-owned -noappend -comp zstd -Xcompression-level 15 -b 1M -quiet
cat "$DL/runtime-aarch64" "$SQ" > "$OUT/WiiUNative-aarch64.AppImage"; chmod 755 "$OUT/WiiUNative-aarch64.AppImage"; rm -f "$SQ"
( cd "$OUT" && sha256sum WiiUNative-aarch64.AppImage > WiiUNative-aarch64.AppImage.sha256 )

say "checks"
"$A/usr/bin/wiiu-run" --help >/dev/null 2>&1 || true
LD_LIBRARY_PATH="$A/usr/lib" ldd "$A/usr/bin/wiiu-run" | grep "not found" && { echo "wiiu-run is missing libraries"; exit 1; } || true
# the launcher draws its screens off screen (no display needed): a broken launcher fails the build
for sc in setup library game settings; do
  HOME="$W/shot-home" APPDIR="$A" SDL_VIDEODRIVER=offscreen SDL_RENDER_DRIVER=software WN_DEMO_SCREEN=$sc WN_SHOT="$OUT/screen-$sc.bmp" WN_SHOT_FRAMES=20 \
    LD_LIBRARY_PATH="$A/usr/lib" timeout 60 "$A/usr/bin/wiiu-native" --windowed || { echo "the launcher failed on screen $sc"; exit 1; }
done
ls -la "$OUT"

cat > "$OUT/notes.md" <<NOTES
Wii U Native for Linux $VER — for the AYN Thor on ArmadaOS (aarch64).

Built from Fractal ${FR:0:12} ($FR_DATE, github.com/dfdx047/Fractal), port ${PORT_COMMIT:-local}, graphic packs $GP_TAG. Speed profile (PGO): $PGO_NOTE.

Download **WiiUNative-aarch64.AppImage**, make it executable and open it. An installed copy updates itself (Settings → Updates).
NOTES
