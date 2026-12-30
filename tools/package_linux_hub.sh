#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# The Linux release of the hub: a portable folder RecompArch/ packed as
# dist/publish-linux/RecompArch-<version>-linux-x86_64.tar.xz, the Linux twin of the Windows
# zip (tools/package_all.ps1 -Publish -Hub), plus the updater's two files beside it:
# RecompArch-<version>-linux-x86_64-update.zip and -files.json (upload all three). No game code and no game data are in it: the
# player installs their own disc and the hub builds the game's code on their PC with the
# clang, lld and Python the folder carries (tools/stage_build_kit.py --platform linux).
# The Xbox 360 core is in it too (cores/x360 with ReXGlue's SDK, built here from source): Free
# Riders' library is built the same way, with that kit plus the player's own CMake, Ninja and C++
# library (g++). So is the original Xbox core (cores/xbox with the xboxrecomp toolkit's source).
#
# Why a folder and not an AppImage: the hub writes next to itself (games/<game>/ with each
# install, its built code and saves; generated/; game_code/), as the Windows folder does,
# and the build kit is found next to the program (runtime/cpu/game_build.cpp). An AppImage
# is read-only, so that would all have to move elsewhere first. (tools/package_linux.sh
# still makes an AppImage of a one-game program.)
#
# Usage:
#   tools/package_linux_hub.sh [-v version] [-c shader cache dir] [-p python3.14+] [-o out dir] [-s] [-u]
#     -v  version string (default: $RECOMP_VERSION, else git describe)
#     -c  a shader cache to ship (*.cso + *_keys.bin), normally the Windows package's
#         shadercache/ (DXBC from Microsoft's compiler, used by DXVK the same way); without
#         it the recorded keys in data/shadercache are compiled here with vkd3d-shader
#     -p  the Python that stages the build kit: 3.14 or newer, as it reads LLVM's .tar.zst
#         (default python3)
#     -o  where the folder and the .tar.xz go (default dist/publish-linux)
#     -s  skip the build (use build/pub-hub-linux as it is)
#     -u  upload the program's debug files to the project's Sentry (tools/sentry_symbols.py); without
#         it nothing is uploaded
#   tools/package_linux_hub.sh -h      this text
# Needs the packages of docs/linux.md (Building).
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
version="${RECOMP_VERSION:-}" cache="" python=python3 outdir=$root/dist/publish-linux skipBuild=0 upload=0
while getopts "v:c:p:o:suh" o; do
    case $o in
        v) version=$OPTARG ;; c) cache=$OPTARG ;; p) python=$OPTARG ;; o) outdir=$OPTARG ;; s) skipBuild=1 ;; u) upload=1 ;;
        h) sed -n '2,31p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) exit 2 ;;
    esac
done
[ -n "$version" ] || version=$(git -C "$root" describe --tags --always --dirty 2>/dev/null || echo dev)
export RECOMP_VERSION=$version

# the hub: every GameCube / Wii recipe in one program, no game code (as package_all.ps1 -Hub)
bin=$root/build/pub-hub-linux
mkdir -p "$root/build"   # (a fresh clone has none, and the log below is opened before CMake makes it)
if [ $skipBuild = 0 ]; then
    # (the Xbox and Xbox 360 games too: the hub plays their library, which the player's PC builds
    # from their own disc with the kit's cores/)
    games=$("$python" - "$root" <<'EOF'
import json, pathlib, sys
root = pathlib.Path(sys.argv[1])
print(';'.join(sorted(p.parent.name for p in root.glob('recipes/*/*/recipe.json')
                      if json.loads(p.read_text(encoding='utf-8')).get('core') in ('core_gc_wii', 'core_x360', 'core_xbox'))))
EOF
)
    # ReXGlue at its pinned commit with RecompArch's patches (tools/fetch_cores.py; once, then from
    # the toolchain cache)
    "$python" "$root/tools/fetch_cores.py" rexglue xboxrecomp
    # the compiler: the LLVM release pinned in tools/fetch_toolchain.py (the one players' game
    # code is built with), fetched once into the toolchain cache. Named by full path: a build
    # folder made with another compiler before is set up again by CMake on its own.
    "$python" "$root/tools/fetch_toolchain.py" --developer --platform linux
    llvm=$("$python" "$root/tools/fetch_toolchain.py" --print-developer-dir --platform linux)/bin
    echo "== hub ($games) -> $bin"
    # CMake reads a toolchain file only when it first sets a build folder up. A folder made by an
    # earlier version of this script (named compilers, no toolchain file) never ran cmake/llvm-toolchain.cmake,
    # so it lacks the "pinned LLVM" mark that RECOMP_BUILD_CORES checks: start that folder afresh.
    if [ -f "$bin/CMakeCache.txt" ] && ! grep -q '^RECOMP_PINNED_LLVM:' "$bin/CMakeCache.txt"; then
        echo "(the hub's build folder predates the pinned-LLVM toolchain file: starting it afresh)"
        rm -rf "$bin"
    fi
    # Every package has the Nintendo 3DS: the build stops when its source can't be fetched (cmake/n3ds.cmake). Who wants a
    # package for himself without it: RECOMP_WITHOUT_N3DS=1 (a release never)
    n3ds="-DRECOMP_N3DS=ON -DRECOMP_REQUIRE_N3DS=ON -DRECOMP_REQUIRE_WIIU_FONT=ON"
    if [ "${RECOMP_WITHOUT_N3DS:-}" = 1 ]; then
        echo "Warning: without the Nintendo 3DS (RECOMP_WITHOUT_N3DS)" >&2
        n3ds="-DRECOMP_N3DS=OFF -DRECOMP_REQUIRE_N3DS=OFF -DRECOMP_REQUIRE_WIIU_FONT=ON"
    fi
    # -DRECOMP_BUILD_CORES=ON: the program is built with the Xbox 360 core (ReXGlue's SDK from
    # source, which the kit carries) and the original Xbox core (its runtime builds as a check: the
    # kit carries its source); no game of either is built (cmake/cores.cmake)
    cmake -S "$root" -B "$bin" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        "-DCMAKE_TOOLCHAIN_FILE=$root/cmake/llvm-toolchain.cmake" "-DRECOMP_LLVM_DIR=${llvm%/bin}" "-DCMAKE_C_COMPILER=$llvm/clang" \
        "-DCMAKE_CXX_COMPILER=$llvm/clang++" "-DCMAKE_AR=$llvm/llvm-ar" "-DCMAKE_RANLIB=$llvm/llvm-ranlib" \
        -DRECOMP_REQUIRE_PINNED_LLVM=ON -DRECOMP_SHORT_PATHS=ON -DRECOMP_BUILD_GAME_CODE=OFF -DRECOMP_BUILD_CORES=ON "-DRECOMP_GAMES=$games" $n3ds \
        -DRECOMP_APP_NAME=RecompArch -DRECOMP_APP_TITLE= "-DRECOMP_OUT_DIR=$bin/out" > "$bin.log" 2>&1 || { grep -A4 "CMake Error" "$bin.log"; echo "configure failed (log: $bin.log)"; exit 1; }
    cmake --build "$bin" >> "$bin.log" 2>&1 || { echo "build failed (log: $bin.log)"; exit 1; }
fi
out=$bin/out
[ -x "$out/RecompArch" ] || { echo "$out/RecompArch is missing: build first"; exit 1; }

# the folder: the program with its libraries (found through $ORIGIN) and licences
dist=$outdir/RecompArch
rm -rf "$dist"
mkdir -p "$dist/licenses" "$dist/shadercache" "$dist/games"
cp "$out/RecompArch" "$out/RecompArch-Updater" "$dist/"   # (the updater: runtime/ui/updater.h)
strip --strip-debug "$dist/RecompArch" "$dist/RecompArch-Updater"
# the unstripped program's debug info to Sentry, for the crash reports players send of this
# build (tools/sentry_symbols.py; skipped without sentry-cli and a token), only when asked (-u)
if [ $upload = 1 ]; then
    "$python" "$root/tools/sentry_symbols.py" "$out/RecompArch" || echo "Warning: the debug files weren't uploaded to Sentry" >&2
fi
cp -L "$out/libSDL3.so.0" "$out/libdxvk_d3d11.so.0" "$out/libdxvk_dxgi.so.0" "$dist/"
strip --strip-debug "$dist/libSDL3.so.0"   # (built here, with the build's folders in its debug information; dxvk's come as they are)
# webcam body tracking (batch 14; cmake/pose.cmake): ONNX Runtime and the pose models in pose/,
# loaded only when a game's Kinect input is Webcam (their licences: out/licenses, below)
if [ -f "$out/pose/libonnxruntime.so.1" ]; then
    mkdir -p "$dist/pose"
    cp "$out/pose/"* "$dist/pose/"
else
    echo "Warning: no $out/pose/libonnxruntime.so.1: no webcam body tracking in this package" >&2
fi
# the Kinect driver library and its libusb (batch 13, cmake/kinect.cmake): loaded only when a player
# picks a Kinect for a game; libusb (LGPL-2.1) a library of its own, found through $ORIGIN
for lib in librecomparch_kinect.so libusb-1.0.so; do
    if [ -f "$out/$lib" ]; then cp -L "$out/$lib" "$dist/" && strip --strip-debug "$dist/$lib"
    else echo "Warning: no $out/$lib: this package has no real-Kinect support" >&2; fi
done
# the consoles whose family is a library beside the program (cmake/library_consoles.cmake): the build's list names them; each
# must be there, or the package would show a console it can't play. Files a library needs besides: console_files/<console>/
if [ -f "$out/library_consoles.txt" ]; then
    while read -r console lib; do
        [ -n "$console" ] || continue
        [ "$console" != madeup ] || { echo "built with the made-up test console (RECOMP_MADEUP_CONSOLE): not for a package"; exit 1; }
        [ -f "$out/$lib" ] || { echo "$out/$lib is missing: build it first (library_consoles.txt names it)"; exit 1; }
        cp -L "$out/$lib" "$dist/"
        strip --strip-debug "$dist/$lib"
        if [ -d "$out/console_files/$console" ]; then
            mkdir -p "$dist/console_files"
            cp -r "$out/console_files/$console" "$dist/console_files/"
        fi
    done < "$out/library_consoles.txt"
fi
cp "$root/LICENSE" "$root/CREDITS.md" "$dist/"
# README.md (it links to CREDITS.md) with the address of this build's source, and licenses/SOURCE.txt
"$python" "$root/tools/package_texts.py" --stamp "$dist"
cp "$root/data/icons/recomparch.png" "$dist/"               # the window's icon (platform/linux/app_icon.cpp)
cp "$root/data/linux/recomparch.desktop" "$dist/"           # for a menu entry, if the player wants one
cp "$out"/licenses/* "$dist/licenses/"
cp "$root/data/linux/licenses/dxvk.txt" "$dist/licenses/dxvk-LICENSE.txt"

# what builds the game's code on the player's PC
"$python" "$root/tools/stage_build_kit.py" --dest "$dist" --app RecompArch --platform linux --cores-build "$bin"
# never any game's code in a folder to publish (as package_all.ps1): no console family library of
# a game, no game's own program; those are made from the player's disc
if find "$dist" \( -name 'recomparch_x360.so' -o -name 'recomparch_xbox.so' -o -name 'RecompArch_*' \) -type f | grep -q .; then
    echo "game code in the package:"; find "$dist" \( -name 'recomparch_x360.so' -o -name 'recomparch_xbox.so' -o -name 'RecompArch_*' \) -type f; exit 1
fi

# shader cache
if [ -n "$cache" ]; then
    cp "$cache"/*.cso "$cache"/*_keys.bin "$dist/shadercache/"
else
    cp "$root"/data/shadercache/*_keys.bin "$dist/shadercache/"
    "$dist/RecompArch" --precompile-shaders "$dist/shadercache"
fi

cat > "$dist/games/ABOUT_THIS_FOLDER.txt" <<'EOF'
You don't need to put anything here. Start RecompArch and select your own disc image
(ISO, RVZ, WIA, WBFS, GCZ or CISO) in the file dialog, wherever it is on your PC. The
launcher installs the game data into games/<game>/, one folder per game (its install in
game/<game ID>/, its code, saves, settings and mods next to it); the image is not needed
afterwards.

This whole program folder is portable: the game data, saves, settings and mods all stay
inside it, so you can copy or move it (for example to another PC) and keep playing. It
contains files from your own copy of the game, so it is for your own use: don't share or
upload it.

Optional, if you have one:
  games/<game>/textures/<game ID>/...    (Dolphin-format HD texture pack; the folder is
                                         named by the game ID, e.g. RENE8P)
  games/<game>/mods/<mod name>/...       (file-replacement mods; or get them in the game:
                                         Mods > Get mods)
EOF

# xz: about a quarter smaller than gzip for this folder; every Linux desktop's archive tool
# and tar open it (-9 needs 64 MB of memory to unpack; -T0: compress on every core)
# the hub's updater: the list of files with their SHA-256 (also written into the folder as
# update_files.json, so it goes into the .tar.xz) and a zip with each file stored on its own,
# from which the updater takes only the changed files (tools/make_update_files.py)
"$python" "$root/tools/make_update_files.py" --dir "$dist" --version "$version" --lzma \
    --zip "$outdir/RecompArch-$version-linux-x86_64-update.zip" --manifest "$outdir/RecompArch-$version-linux-x86_64-files.json"
archive=$outdir/RecompArch-$version-linux-x86_64.tar.xz
command -v xz > /dev/null || { echo "needs xz (package xz-utils)"; exit 1; }
rm -f "$archive"
XZ_OPT="-9 -T0" tar -C "$outdir" -cJf "$archive" RecompArch
# the finished files, read whole: no known console key in them (README.md says so)
"$python" "$root/tools/check_packages.py" "$archive" "$outdir/RecompArch-$version-linux-x86_64-update.zip" ||
    { echo "the package check failed"; exit 1; }
echo "packaged to $archive"
