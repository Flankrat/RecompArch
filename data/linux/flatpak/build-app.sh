#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and installs RecompArch inside flatpak-builder's sandbox (the recomparch module of
# io.github.flankrat.RecompArch.yml; not for use outside it). Further arguments go to CMake.
#
# /app/recomparch is laid out like the portable Linux folder (tools/package_linux_hub.sh), so the
# program finds its build kit the same way: the hub, its libraries, tools/ runtime/ recipes/, clang
# and lld in tools/llvm (copied from the SDK's LLVM extension: the pinned release) and python/ (the
# runtime's Python). Players' games are compiled there on their PC and kept in the app's data folder.
set -eu
src=$PWD
llvm=/usr/lib/sdk/llvm23
b=$src/flatpak-build
app=/app/recomparch
id=io.github.flankrat.RecompArch
lic=/app/share/licenses/$id

RECOMP_VERSION=${RECOMP_VERSION:-$(git describe --tags --always 2>/dev/null || echo dev)}
export RECOMP_VERSION
export PERL5LIB="$src/deps/perl-json/lib"
# every GameCube / Wii recipe in one program (the Xbox cores aren't in the Flatpak yet: docs/flatpak.md)
games=$(python3 - <<'EOF'
import json, pathlib
print(';'.join(sorted(p.parent.name for p in pathlib.Path('recipes').glob('*/*/recipe.json')
                      if json.loads(p.read_text(encoding='utf-8')).get('core') == 'core_gc_wii')))
EOF
)

deps=$src/deps
cmake -S "$src" -B "$b" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_C_COMPILER=$llvm/bin/clang -DCMAKE_CXX_COMPILER=$llvm/bin/clang++ \
    -DCMAKE_AR=$llvm/bin/llvm-ar -DCMAKE_RANLIB=$llvm/bin/llvm-ranlib \
    -DRECOMP_FLATPAK=ON -DRECOMP_BUILD_GAME_CODE=OFF -DRECOMP_BUILD_CORES=OFF "-DRECOMP_GAMES=$games" \
    -DRECOMP_APP_NAME=RecompArch -DRECOMP_APP_TITLE= "-DRECOMP_OUT_DIR=$b/out" \
    -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
    -DFETCHCONTENT_SOURCE_DIR_NOD_PREBUILT=/app/build-deps/nod \
    -DFETCHCONTENT_SOURCE_DIR_DXVK_NATIVE=/app/build-deps/dxvk \
    -DFETCHCONTENT_SOURCE_DIR_SDL3="$deps/sdl3" \
    -DFETCHCONTENT_SOURCE_DIR_VULKAN_HEADERS="$deps/vulkan_headers" \
    -DFETCHCONTENT_SOURCE_DIR_SPIRV_HEADERS="$deps/spirv_headers" \
    -DFETCHCONTENT_SOURCE_DIR_IMGUI="$deps/imgui" \
    -DFETCHCONTENT_SOURCE_DIR_SENTRY="$deps/sentry" \
    -DFETCHCONTENT_SOURCE_DIR_RCHEEVOS="$deps/rcheevos" \
    -DFETCHCONTENT_SOURCE_DIR_LIBFREENECT="$deps/libfreenect" \
    -DFETCHCONTENT_SOURCE_DIR_LIBFREENECT2="$deps/libfreenect2" \
    -DFETCHCONTENT_SOURCE_DIR_STB="$deps/stb" \
    -DFETCHCONTENT_SOURCE_DIR_LIBUSB="$deps/libusb" \
    -DFETCHCONTENT_SOURCE_DIR_MGBA="$deps/mgba" \
    -DFETCHCONTENT_SOURCE_DIR_GLSLANG="$deps/glslang" \
    -DFETCHCONTENT_SOURCE_DIR_SPIRV_CROSS="$deps/spirv_cross" \
    -DFETCHCONTENT_SOURCE_DIR_XDELTA="$deps/xdelta" \
    -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON="$deps/nlohmann_json" \
    "$@"
cmake --build "$b" ${FLATPAK_BUILDER_N_JOBS:+--parallel "$FLATPAK_BUILDER_N_JOBS"}

out=$b/out
mkdir -p "$app/shadercache" "$app/python/bin" "$app/tools/llvm/bin" "$app/tools/llvm/lib/clang/23" /app/bin "$lic"
cp "$out/RecompArch" "$app/"
cp -L "$out/libSDL3.so.0" "$out/libdxvk_d3d11.so.0" "$out/libdxvk_dxgi.so.0" "$app/"
# the real-Kinect driver and its libusb, loaded only when a player picks a Kinect
for lib in librecomparch_kinect.so libusb-1.0.so; do cp -L "$out/$lib" "$app/"; done
cp data/icons/recomparch.png "$app/"                       # the window's icon (platform/linux/app_icon.cpp)

# the licences: the program's, and everything inside it or shipped with it
cp LICENSE CREDITS.md "$lic/"
cp "$out"/licenses/* "$lic/"
cp "$b/vkd3d-2.1/src/vkd3d_build/LICENSE" "$lic/vkd3d-shader-LICENSE.txt"
cp "$deps/sdl3/LICENSE.txt" "$lic/SDL3-LICENSE.txt"
cp data/linux/licenses/dxvk.txt "$lic/dxvk-LICENSE.txt"
cp $llvm/share/licenses/*/llvm/LICENSE.TXT "$lic/llvm-LICENSE.txt"   # clang, lld, libLLVM

# what builds a game's code on the player's PC: the project's files, then clang, lld and Python
python3 tools/stage_build_kit.py --dest "$app" --app RecompArch --platform linux --no-toolchain
cp $llvm/bin/clang-23 "$app/tools/llvm/bin/clang"
cp $llvm/bin/lld "$app/tools/llvm/bin/ld.lld"              # (lld links what the name it has says: ELF)
cp -r $llvm/lib/clang/23/include "$app/tools/llvm/lib/clang/23/"
cp -L $llvm/lib/libclang-cpp.so.23.1 $llvm/lib/libLLVM.so.23.1 "$app/tools/llvm/lib/"
ln -s /usr/bin/python3 "$app/python/bin/python3"
ln -s ../recomparch/RecompArch /app/bin/RecompArch

# the shader cache, compiled from the recorded keys with vkd3d-shader (no display needed)
cp data/shadercache/*_keys.bin "$app/shadercache/"
"$app/RecompArch" --precompile-shaders "$app/shadercache"
# (a run from a writable folder keeps its files beside the program: none of them belongs in the package)
rm -rf "$app"/*.log "$app"/config.ini "$app"/crash_reports

# never any game's code or keys in the package
if find "$app" \( -name 'recomparch_x360.so' -o -name 'recomparch_xbox.so' -o -name 'RecompArch_*' -o -name '*.key' \) | grep -q .; then
    echo "game code or a key in the package"; exit 1
fi

install -Dm0644 data/linux/flatpak/$id.desktop /app/share/applications/$id.desktop
install -Dm0644 data/linux/flatpak/$id.metainfo.xml /app/share/metainfo/$id.metainfo.xml
install -Dm0644 data/icons/recomparch.png /app/share/icons/hicolor/512x512/apps/$id.png
