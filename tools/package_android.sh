#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# The Android app: builds the core library (librecomparch.so, arm64-v8a) with the NDK, puts it
# in the app (android/app/src/main/jniLibs/arm64-v8a/) and builds the APK with Gradle, into
# dist/publish-android/RecompArch-<version>-android-arm64.apk. No game code and no game data are
# in it: the player installs their own disc in the app.
#
# The app builds a game's code on the phone, as the desktop hub does on the PC, with its build
# kit: the scripts, recipes and the runtime's headers a game is built with (tools/stage_build_kit.py --platform android),
# Python from python.org's Android release (fetch_toolchain.py PYTHON_VERSION) with a small
# program to start it (android/python/python_main.c), and clang/lld built for Android
# (tools/build_android_toolchain.sh, run once: its output in dist/android-toolchain). Programs go
# into jniLibs as lib*.so (Android runs programs only from an app's native library folder); the
# rest is one zip in the assets (kit.zip), which the app unpacks into its folder when it changes.
#
# The APK is signed with the project's release key (-k; installable by hand, not on a store yet).
#
# Usage:
#   tools/package_android.sh [-v version] [-n nod dir] [-k keystore] [-t toolchain] [-o out dir] [-s] [-u] [-x]
#     -v  version string (default: $RECOMP_VERSION, else git describe)
#     -n  libnod built for Android arm64 (its install folder, with lib/cmake/nod): the disc
#         installer (default $RECOMP_NOD_ANDROID; without it the app can't install games)
#     -k  the keystore to sign with, the same on every machine so a newer APK installs over
#         the old one (default $RECOMP_KEYSTORE; without it the SDK's debug key of this
#         machine). A release key has a file next to it, <keystore>.properties, with
#         keyAlias=<alias> and storePassword=<password> (and keyPassword= if the key's own
#         differs), kept with the key and never in the repository; without that file the
#         keystore is the old test key (debug-style, password "android")
#     -t  clang/lld for Android (tools/build_android_toolchain.sh's output; default
#         dist/android-toolchain): without it the APK has no build kit
#     -o  where the APK goes (default dist/publish-android)
#     -s  skip building the core (use build/android as it is)
#     -u  upload the library's debug info to the project's Sentry (tools/sentry_symbols.py); without
#         it nothing is uploaded
#     -x  also the Xbox 360 core: builds with -DRECOMP_BUILD_CORES=ON and puts ReXGlue's libraries
#         and the NDK's libc++_shared.so in the app, and with a toolchain (-t) the Xbox 360 build
#         kit, so the app builds an Xbox 360 game's library on the phone (batch 12 stage 3:
#         librexglue_codegen.so, libcmake.so, libninja.so in the native library folder; the core's
#         project, ReXGlue's SDK, the NDK's sysroot and CMake's modules in kit.zip; the toolchain
#         needs tools/build_android_toolchain.sh's cmake and ninja parts). Work in progress
#         (batch 12 of the Xbox cores plan: not run on a phone yet; releases leave it out)
#   tools/package_android.sh -h      this text
# Needs: ANDROID_HOME (or ~/android-sdk) with the NDK, platform android-36 and build-tools; a JDK
# 17+; cmake, ninja and curl. Gradle comes from the wrapper (android/gradlew).
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
version="${RECOMP_VERSION:-}" nod="${RECOMP_NOD_ANDROID:-}" key="${RECOMP_KEYSTORE:-}" toolchain=$root/dist/android-toolchain outdir=$root/dist/publish-android skipBuild=0 upload=0 x360=0
while getopts "v:n:k:t:o:suxh" o; do
    case $o in
        v) version=$OPTARG ;;
        n) nod=$OPTARG ;;
        k) key=$OPTARG ;;
        t) toolchain=$OPTARG ;;
        o) outdir=$OPTARG ;;
        s) skipBuild=1 ;;
        u) upload=1 ;;
        x) x360=1 ;;
        *) sed -n '2,43p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    esac
done
[ -n "$version" ] || version=$(git -C "$root" describe --tags --always 2>/dev/null | sed 's/^v//' || echo dev)
sdk=${ANDROID_HOME:-$HOME/android-sdk}
ndk=$(ls -d "$sdk"/ndk/* | sort -V | tail -1)
[ -d "$ndk" ] || { echo "No NDK in $sdk/ndk" >&2; exit 1; }
[ -n "$nod" ] || echo "Warning: no -n (libnod for Android): the app won't be able to install games" >&2

# 1. the core library
build=$root/build/android
if [ $skipBuild = 0 ]; then
    cmake -S "$root" -B "$build" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-33 -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=RelWithDebInfo -DRECOMP_SHORT_PATHS=ON \
        -DRECOMP_OUT_DIR="$build/out" -DRECOMP_NOD_ANDROID="$nod" -DRECOMP_BUILD_CORES=$([ $x360 = 1 ] && echo ON || echo OFF)
    RECOMP_VERSION="$version" cmake --build "$build" --target RecompArch $([ $x360 = 1 ] && echo cores)
fi

# 2. into the app, without its debug info (stripped here, so Gradle needn't find the NDK)
libs=$root/android/app/src/main/jniLibs/arm64-v8a
mkdir -p "$libs"
strip="$ndk"/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip
"$strip" --strip-debug -o "$libs/librecomparch.so" "$build/out/librecomparch.so"
# the Xbox 360 core's runtime (-x): ReXGlue's libraries (the games' family libraries load them
# from the app's native library folder) and the shared C++ library they use. Without -x none of
# them, also none an earlier -x run left in the folder.
rm -f "$libs"/librex*.so "$libs"/libSDL3.so "$libs"/libTracyClient.so "$libs"/libc++_shared.so \
    "$libs"/libcmake.so "$libs"/libninja.so
if [ $x360 = 1 ]; then
    for f in "$build"/cores/rexglue-install/lib/*.so; do
        "$strip" --strip-debug -o "$libs/$(basename "$f")" "$f"
    done
    "$strip" --strip-debug -o "$libs/libc++_shared.so" \
        "$ndk"/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so
    # the Xbox 360 build kit's programs (with the kit, step 3): ReXGlue's codegen tool (its Android
    # build, as librexglue_codegen.so, a name next to ReXGlue's librex*.so libraries that isn't one
    # of them), CMake and Ninja (tools/build_android_toolchain.sh)
    if [ -x "$toolchain/llvm" ]; then
        [ -x "$toolchain/cmake" ] && [ -x "$toolchain/ninja" ] && [ -d "$toolchain/cmake-root" ] ||
            { echo "-x: no CMake / Ninja for Android in $toolchain (tools/build_android_toolchain.sh -p cmake,ninja)" >&2; exit 1; }
        "$strip" --strip-debug -o "$libs/librexglue_codegen.so" "$build/cores/rexglue-install/bin/rexglue"
        cp "$toolchain/cmake" "$libs/libcmake.so"
        cp "$toolchain/ninja" "$libs/libninja.so"
    fi
fi
# the unstripped library's debug info to Sentry, for the crash reports players send of this
# build (tools/sentry_symbols.py; skipped without sentry-cli and a token), only when asked (-u)
if [ $upload = 1 ]; then
    python3 "$root/tools/sentry_symbols.py" "$build/out/librecomparch.so" || echo "Warning: the debug files weren't uploaded to Sentry" >&2
fi

# 3. the build kit (when clang/lld for Android are there)
assets=$root/android/app/src/main/assets
rm -rf "$assets"
if [ -x "$toolchain/llvm" ]; then
    pyver=$(python3 -c "import sys; sys.path.insert(0, '$root/tools'); import fetch_toolchain; print(fetch_toolchain.PYTHON_VERSION)")
    pymm=${pyver%.*}
    cache=$HOME/.cache/recomparch
    pydir=$cache/python-$pyver-android
    if [ ! -d "$pydir/prefix" ]; then
        mkdir -p "$pydir"
        curl -fL -o "$pydir.tar.gz" "https://www.python.org/ftp/python/$pyver/python-$pyver-aarch64-linux-android.tar.gz"
        tar -xzf "$pydir.tar.gz" -C "$pydir"
        rm "$pydir.tar.gz"
    fi
    # programs and the libraries they load: the native library folder
    for f in libpython$pymm.so libssl_python.so libcrypto_python.so libsqlite3_python.so; do
        cp "$pydir/prefix/lib/$f" "$libs/"
    done
    "$ndk"/toolchains/llvm/prebuilt/linux-x86_64/bin/clang --target=aarch64-linux-android33 -O2 -fPIE -pie \
        -I"$pydir/prefix/include/python$pymm" "$root/android/python/python_main.c" -L"$libs" -lpython$pymm \
        -o "$libs/libpython_exe.so"
    cp "$toolchain/llvm" "$libs/libllvm.so"
    # the fast lifter (tools/build_lifter.py; without it the Python ones do its work)
    rm -f "$libs/librecomparch_lift.so"
    if [ "${RECOMP_WITHOUT_BLOOD:-}" != 1 ]; then
        python3 "$root/tools/build_lifter.py" --platform android --ndk "$ndk" --cache "$cache" --out "$build/librecomparch_lift.so"
        cp "$build/librecomparch_lift.so" "$libs/"
    fi
    # the rest: kit.zip (the scripts, Python's standard library without its tests and GUI parts,
    # clang's headers), unpacked by the app into its folder
    kit=$build/kit
    rm -rf "$kit"
    # (-x: and the Xbox 360 build kit: the core's project, ReXGlue's SDK without its programs and
    # libraries (they are in the native library folder above), the NDK's sysroot and CMake's
    # modules, their licences, cores/kit_stamp.txt; tools/android_cores.py says how they are used)
    python3 "$root/tools/stage_build_kit.py" --dest "$kit" --platform android --cache "$cache" \
        $([ $x360 = 1 ] && echo "--cores-build $build --ndk $ndk --android-toolchain $toolchain")
    mkdir -p "$kit/python/lib" "$kit/llvm"
    cp -r "$pydir/prefix/lib/python$pymm" "$kit/python/lib/"
    (cd "$kit/python/lib/python$pymm" && rm -rf test idlelib tkinter turtledemo ensurepip pydoc_data lib2to3 \
        site-packages config-$pymm-* && find . -name __pycache__ -prune -exec rm -rf {} +)
    cp -r "$toolchain/include" "$kit/llvm/include"
    # the licences of the libraries in the app's core (mGBA, nod, zlib... : the build's out/licenses,
    # as the PC programs ship them), next to the tools' own in the app's licenses folder
    mkdir -p "$kit/licenses"
    [ -d "$build/out/licenses" ] && cp "$build/out/licenses/"* "$kit/licenses/"
    # and the app's own Apache-2.0 libraries (AndroidX, Material Components, the Kotlin standard
    # library), compiled into the APK by Gradle
    cp "$root/data/android/licenses/"* "$kit/licenses/"
    # those of the kit's compiler and Python, and where the source of all this is (licenses/SOURCE.txt)
    python3 "$root/tools/fetch_toolchain.py" --android-licences "$kit/licenses" --cache "$cache"
    cp "$kit/python/lib/python$pymm/LICENSE.txt" "$kit/licenses/Python-LICENSE.txt"
    python3 "$root/tools/package_texts.py" --stamp "$kit" --licences-only
    # compiled shaders for every key in data/shadercache (the shader states seen in testing, across
    # games): the phone then skips the HLSL compile of those (renderer.cpp ShippedShaderCacheDir).
    # The code is DXBC, the same on every device; compiled here by a Linux build of the program
    # (the newest of build/pub-hub-linux, the release build, and out/, the development build; with
    # neither, the app ships without it)
    host=""
    for c in "$root/build/pub-hub-linux/out/RecompArch" "$root/out/RecompArch"; do
        [ -x "$c" ] && { [ -z "$host" ] || [ "$c" -nt "$host" ]; } && host=$c
    done
    if [ -n "$host" ]; then
        mkdir -p "$kit/shipped-shadercache"
        cp "$root"/data/shadercache/*_keys.bin "$kit/shipped-shadercache/"
        "$host" --precompile-shaders "$kit/shipped-shadercache" > "$build/precompile.log" 2>&1 ||
            echo "Warning: some shaders didn't compile ($build/precompile.log)" >&2
        rm -f "$kit/shipped-shadercache"/*_keys.bin   # (only the code is read on the phone)
        # (no pipeline lists are shipped: each game records its own on first play)
        echo "shipped shader cache: $(ls "$kit/shipped-shadercache" | wc -l) compiled shaders (with $host)"
    else
        echo "Warning: no Linux build to compile the shipped shader cache with: none in the APK" >&2
    fi
    echo "$version $(date -u +%Y%m%d%H%M%S)" > "$kit/kit_version.txt"
    mkdir -p "$assets"
    python3 -c "import shutil, sys; shutil.make_archive(sys.argv[1], 'zip', sys.argv[2])" "$assets/kit" "$kit"
    ls -la "$assets/kit.zip" "$libs"
else
    echo "Warning: no clang/lld for Android in $toolchain (tools/build_android_toolchain.sh): no build kit in the APK" >&2
fi

# 3b. webcam body tracking (batch 14; cmake/pose.cmake): ONNX Runtime in the native library folder
# and the pose models in assets/pose (the app copies them out when a game's Kinect input is set to
# Camera: PoseModels.kt). Their licences are in the build's out/licenses (the kit's licenses folder).
rm -f "$libs/libonnxruntime.so"
rm -rf "$assets/pose"
if [ -f "$build/out/libonnxruntime.so" ] && [ -f "$build/out/pose/pose_estimation_mediapipe_2023mar.onnx" ]; then
    cp "$build/out/libonnxruntime.so" "$libs/"
    mkdir -p "$assets/pose"
    cp "$build/out/pose/"*.onnx "$assets/pose/"
    echo "webcam pose: libonnxruntime.so $(stat -c %s "$libs/libonnxruntime.so") bytes, models $(du -cb "$assets/pose/"*.onnx | tail -1 | cut -f1) bytes"
else
    echo "Warning: no ONNX Runtime / pose models in $build/out: the APK has no webcam body tracking" >&2
fi

# 4. the APK
export ANDROID_HOME=$sdk
# the release key's alias and passwords (from <keystore>.properties: to Gradle through the
# environment, not its command line, which other programs can see)
alias=""
if [ -n "$key" ] && [ -f "$key.properties" ]; then
    prop() { sed -n "s/^$1=//p" "$key.properties" | tr -d '\r'; }
    alias=$(prop keyAlias)
    RECOMP_KEYSTORE_PASSWORD=$(prop storePassword); export RECOMP_KEYSTORE_PASSWORD
    kp=$(prop keyPassword); [ -n "$kp" ] && { RECOMP_KEY_PASSWORD=$kp; export RECOMP_KEY_PASSWORD; }
    [ -n "$alias" ] && [ -n "$RECOMP_KEYSTORE_PASSWORD" ] || { echo "$key.properties needs keyAlias= and storePassword=" >&2; exit 1; }
    echo "signing with the release key ($alias)"
fi
(cd "$root/android" && ./gradlew --no-daemon -q assembleRelease -PrecompVersion="$version" -PrecompCommit="$(git -C "$root" rev-parse HEAD)" ${key:+-PrecompKeystore="$key"} ${alias:+-PrecompKeyAlias="$alias"})
mkdir -p "$outdir"
apk=$outdir/RecompArch-$version-android-arm64.apk
cp "$root/android/app/build/outputs/apk/release/app-release.apk" "$apk"
ls -la "$apk"
# the finished APK, read whole (its kit.zip too): no known console key in it (README.md says so)
python3 "$root/tools/check_packages.py" "$apk" || { echo "the package check failed" >&2; exit 1; }
