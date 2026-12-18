#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The Android app's build kit's compiler: clang and lld built for ARM64 Android from LLVM's
# source with the NDK, so the app can build a game's code on the phone from the player's own
# disc, as the desktop hub does on the PC (tools/build_game_dll.py --target android). The same
# LLVM version as the desktop kit (tools/fetch_toolchain.py LLVM_VERSION).
#
# One program, LLVM's multicall driver ("llvm": clang and ld.lld in one, picked by the name
# it is started as), built for the AArch64 target only. It goes into the app as
# jniLibs/arm64-v8a/libllvm.so: Android runs programs only from the app's native library
# folder (an app's own files can't be executed), and only files named lib*.so get there.
# Beside it, clang's own headers (stdint.h, stddef.h, limits.h ...), which the game's code
# uses, go into the app's assets.
#
# Usage:
#   tools/build_android_toolchain.sh [-o out dir] [-j jobs]
#     -o  where llvm and include/ go (default dist/android-toolchain)
#     -j  parallel jobs (default: all cores)
#   tools/build_android_toolchain.sh -h      this text
# Needs: ANDROID_HOME (or ~/android-sdk) with the NDK; cmake, ninja, a host clang (for LLVM's
# own build tools, tblgen), curl, xz. Takes about half an hour on a fast PC; the source is
# downloaded once into ~/.cache/recomparch.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
out=$root/dist/android-toolchain jobs=$(nproc)
while getopts "o:j:h" o; do
    case $o in
        o) out=$OPTARG ;;
        j) jobs=$OPTARG ;;
        *) sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    esac
done
version=$(python3 -c "import sys; sys.path.insert(0, '$root/tools'); import fetch_toolchain; print(fetch_toolchain.LLVM_VERSION)")
major=${version%%.*}
sdk=${ANDROID_HOME:-$HOME/android-sdk}
ndk=$(ls -d "$sdk"/ndk/* | sort -V | tail -1)
cache=$HOME/.cache/recomparch
src=$cache/llvm-project-$version.src
mkdir -p "$cache"
if [ ! -d "$src" ]; then
    curl -fL -o "$cache/llvm-src.tar.xz" \
        "https://github.com/llvm/llvm-project/releases/download/llvmorg-$version/llvm-project-$version.src.tar.xz"
    tar -xf "$cache/llvm-src.tar.xz" -C "$cache"
    rm "$cache/llvm-src.tar.xz"
fi

build=$cache/llvm-android-$version
# (LLVM's build tools run on this PC: CROSS_TOOLCHAIN_FLAGS_NATIVE builds them with the host clang)
cmake -S "$src/llvm" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a \
    -DANDROID_PLATFORM=android-33 -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release \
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

mkdir -p "$out"
"$ndk"/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip -o "$out/llvm" "$build/bin/llvm"
rm -rf "$out/include"
cp -r "$build/lib/clang/$major/include" "$out/include"
echo "$version" > "$out/VERSION"
ls -la "$out/llvm"
