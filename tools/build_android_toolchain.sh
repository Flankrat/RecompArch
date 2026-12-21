#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# The Android app's build kit's programs, built for ARM64 Android with the NDK, so the app can
# build a game's code on the phone from the player's own disc, as the desktop hub does on the PC:
#
#   llvm    clang and lld from LLVM's source (tools/build_game_dll.py --target android for
#           GameCube/Wii games; tools/build_xbox_code.py for Xbox 360 games). The same LLVM
#           version as the desktop kit (tools/fetch_toolchain.py LLVM_VERSION). One program,
#           LLVM's multicall driver ("llvm": clang and ld.lld in one, picked by the name it is
#           started as), for the AArch64 target only. Beside it, clang's own headers (stdint.h,
#           stddef.h, limits.h ...) in include/.
#   cmake   CMake and Ninja (Xbox 360 games: their library is built by the core's CMake project,
#   ninja   cores/x360, as on a PC), from their source (fetch_toolchain.py ANDROID_CMAKE_VERSION,
#           ANDROID_NINJA_VERSION) with RecompArch's patches (tools/android-toolchain/: CMake finds
#           its modules through RECOMP_CMAKE_ROOT, as it runs as libcmake.so far from them; its
#           libuv and libarchive build for Android; Ninja runs commands with /system/bin/sh).
#           cmake-root/ holds CMake's modules (its CMAKE_ROOT), licenses/ both licences and those
#           of the libraries inside CMake.
#
# The programs go into the app as jniLibs/arm64-v8a/lib<name>.so: Android runs programs only from
# the app's native library folder (an app's own files can't be executed), and only files named
# lib*.so get there (tools/package_android.sh).
#
# Usage:
#   tools/build_android_toolchain.sh [-o out dir] [-j jobs] [-p parts]
#     -o  where llvm, include/, cmake, ninja, cmake-root/ and licenses/ go (default dist/android-toolchain)
#     -j  parallel jobs (default: all cores)
#     -p  which parts, comma-separated (default llvm,cmake,ninja)
#   tools/build_android_toolchain.sh -h      this text
# Needs: ANDROID_HOME (or ~/android-sdk) with the NDK; cmake, ninja, a host clang (for LLVM's
# own build tools, tblgen), curl, xz, patch. LLVM takes about half an hour on a fast PC, CMake a
# few minutes; the sources are downloaded once into ~/.cache/recomparch.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
out=$root/dist/android-toolchain jobs=$(nproc) parts=llvm,cmake,ninja
while getopts "o:j:p:h" o; do
    case $o in
        o) out=$OPTARG ;;
        j) jobs=$OPTARG ;;
        p) parts=$OPTARG ;;
        *) sed -n '2,29p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    esac
done
pin() { python3 -c "import sys; sys.path.insert(0, '$root/tools'); import fetch_toolchain; print(fetch_toolchain.$1)"; }
want() { case ",$parts," in *",$1,"*) return 0 ;; *) return 1 ;; esac; }
sdk=${ANDROID_HOME:-$HOME/android-sdk}
ndk=$(ls -d "$sdk"/ndk/* | sort -V | tail -1)
cache=$HOME/.cache/recomparch
mkdir -p "$cache" "$out"
strip="$ndk"/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip
# (the NDK's CMake toolchain file, the app's ABI and Android version)
android=(-DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a
         -DANDROID_PLATFORM=android-33 -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release)

if want llvm; then
    version=$(pin LLVM_VERSION)
    major=${version%%.*}
    src=$cache/llvm-project-$version.src
    if [ ! -d "$src" ]; then
        curl -fL -o "$cache/llvm-src.tar.xz" \
            "https://github.com/llvm/llvm-project/releases/download/llvmorg-$version/llvm-project-$version.src.tar.xz"
        tar -xf "$cache/llvm-src.tar.xz" -C "$cache"
        rm "$cache/llvm-src.tar.xz"
    fi
    build=$cache/llvm-android-$version
    # (LLVM's build tools run on this PC: CROSS_TOOLCHAIN_FLAGS_NATIVE builds them with the host clang)
    cmake -S "$src/llvm" -B "$build" -G Ninja "${android[@]}" \
        -DLLVM_ENABLE_PROJECTS="clang;lld" -DLLVM_TARGETS_TO_BUILD=AArch64 \
        -DLLVM_TOOL_LLVM_DRIVER_BUILD=ON -DLLVM_HOST_TRIPLE=aarch64-linux-android \
        -DLLVM_DEFAULT_TARGET_TRIPLE=aarch64-linux-android33 \
        -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF -DLLVM_ENABLE_TERMINFO=OFF \
        -DLLVM_ENABLE_LIBEDIT=OFF -DLLVM_ENABLE_LIBPFM=OFF -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF \
        -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_DOCS=OFF -DLLVM_BUILD_TOOLS=OFF -DLLVM_INCLUDE_UTILS=OFF \
        -DCLANG_ENABLE_STATIC_ANALYZER=OFF -DCLANG_ENABLE_ARCMT=OFF -DCLANG_ENABLE_OBJC_REWRITER=OFF \
        -DCLANG_INCLUDE_TESTS=OFF -DCLANG_PLUGIN_SUPPORT=OFF -DCLANG_TOOL_C_INDEX_TEST_BUILD=OFF \
        -DLLVM_ENABLE_PIC=ON -DLLVM_BUILD_LLVM_DYLIB=OFF \
        -DCROSS_TOOLCHAIN_FLAGS_NATIVE="-DCMAKE_C_COMPILER=clang;-DCMAKE_CXX_COMPILER=clang++" \
        > "$build.configure.log" 2>&1 || { tail -30 "$build.configure.log"; exit 1; }
    cmake --build "$build" --target llvm-driver clang-resource-headers -j "$jobs"
    "$strip" -o "$out/llvm" "$build/bin/llvm"
    rm -rf "$out/include"
    cp -r "$build/lib/clang/$major/include" "$out/include"
    echo "$version" > "$out/VERSION"
    ls -la "$out/llvm"
fi

# a source release into the cache, unpacked once, and a patched copy of it to build
fetch_src() {   # <name-version> <url> -> $cache/<name-version>
    if [ ! -d "$cache/$1" ]; then
        curl -fL -o "$cache/$1.tar.gz" "$2"
        tar -xzf "$cache/$1.tar.gz" -C "$cache"
        rm "$cache/$1.tar.gz"
    fi
}
patched() {     # <name-version> -> $cache/<name-version>-android-build/src, with tools/android-toolchain/<name-version>-android.patch
    local w=$cache/$1-android-build
    rm -rf "$w/src"
    mkdir -p "$w"
    cp -r "$cache/$1" "$w/src"
    patch -d "$w/src" -p1 -s < "$root/tools/android-toolchain/$1-android.patch"
    echo "$w"
}
mkdir -p "$out/licenses"

if want ninja; then
    nv=$(pin ANDROID_NINJA_VERSION)
    fetch_src "ninja-$nv" "https://github.com/ninja-build/ninja/archive/refs/tags/v$nv.tar.gz"
    w=$(patched "ninja-$nv")
    cmake -S "$w/src" -B "$w/b" -G Ninja "${android[@]}" -DBUILD_TESTING=OFF > "$w/configure.log" 2>&1 ||
        { tail -30 "$w/configure.log"; exit 1; }
    cmake --build "$w/b" --target ninja -j "$jobs"
    "$strip" -o "$out/ninja" "$w/b/ninja"
    cp "$w/src/COPYING" "$out/licenses/ninja-LICENSE.txt"
    ls -la "$out/ninja"
fi

if want cmake; then
    cv=$(pin ANDROID_CMAKE_VERSION)
    fetch_src "cmake-$cv" "https://github.com/Kitware/CMake/releases/download/v$cv/cmake-$cv.tar.gz"
    w=$(patched "cmake-$cv")
    # (_GNU_SOURCE: Bionic declares cpu_set_t and the like only with it, as glibc; no OpenSSL:
    # the build never downloads anything; no curses or Qt front ends, no tests)
    cmake -S "$w/src" -B "$w/b" -G Ninja "${android[@]}" -DCMAKE_C_FLAGS=-D_GNU_SOURCE -DCMAKE_CXX_FLAGS=-D_GNU_SOURCE \
        -DBUILD_TESTING=OFF -DCMAKE_USE_OPENSSL=OFF -DBUILD_CursesDialog=OFF -DBUILD_QtDialog=OFF \
        -DCMake_ENABLE_DEBUGGER=OFF > "$w/configure.log" 2>&1 || { tail -30 "$w/configure.log"; exit 1; }
    cmake --build "$w/b" --target cmake -j "$jobs"
    "$strip" -o "$out/cmake" "$w/b/bin/cmake"
    # its modules, as an installed CMake has them in share/cmake-<version>/ (what it reads: Modules/
    # and Templates/; its own include/ for the C plugin API is never used here)
    rm -rf "$out/cmake-root"
    mkdir -p "$out/cmake-root"
    cp -r "$w/src/Modules" "$w/src/Templates" "$out/cmake-root/"
    # CMake's licence and those of the libraries built into it (Utilities/cm*: curl, libarchive,
    # zlib, zstd, liblzma, bzip2, expat, jsoncpp, libuv, librhash, nghttp2 and KWSys; not pdcurses
    # and cppdap, which this build leaves out: no curses front end, no debugger)
    rm -f "$out"/licenses/cmake-*
    cp "$w/src/Copyright.txt" "$out/licenses/cmake-Copyright.txt"
    for d in "$w/src"/Utilities/cm* "$w/src/Source/kwsys"; do
        n=$(basename "$d"); n=${n#cm}
        case $n in pdcurses|cppdap) continue ;; esac
        for f in "$d"/COPYING* "$d"/LICENSE* "$d"/Copyright.txt; do
            [ -f "$f" ] || continue
            b=$(basename "$f"); b=${b%.txt}
            cp "$f" "$out/licenses/cmake-$n-$b.txt"
            break
        done
    done
    ls -la "$out/cmake"
fi
