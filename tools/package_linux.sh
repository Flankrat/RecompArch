#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Makes the single-file Linux release: dist/RecompArch-<version>-linux-x86_64.AppImage, with no game files in it.
#   tools/package_linux.sh [-b build folder] [-c shader cache folder] [-v version] [-S] [-A AppDir]
# -b  the CMake build folder (default build/linux-clang): the libraries' licences come from it
# -c  a folder with an already compiled shader cache (*.cso and *_keys.bin, e.g. one made by
#     tools/package.ps1 on Windows); without it the packaged program compiles the cache from
#     data/shadercache's key lists itself (--precompile-shaders)
# -v  the version in the file name (default: $RECOMP_VERSION if set; otherwise git describe; otherwise dev)
# Two steps, for when the shader cache is made on another machine: -S only stages dist/AppDir
# and stops; -A <AppDir> later packs an AppDir staged that way.
# Data goes to $XDG_DATA_HOME/RecompArch (~/.local/share/RecompArch), not next to the program,
# because the mounted image cannot be written.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

build="$root/build/linux-clang"
cache=""
version="${RECOMP_VERSION:-}"
stage_only=0
appdir=""
while getopts "b:c:v:SA:" opt; do
    case "$opt" in
        b) build="$OPTARG" ;;
        c) cache="$OPTARG" ;;
        v) version="$OPTARG" ;;
        S) stage_only=1 ;;
        A) appdir="$OPTARG" ;;
        *) exit 2 ;;
    esac
done
if [ -z "$version" ]; then
    version="$(git -C "$root" describe --tags --always --dirty 2>/dev/null || true)"
    [ -n "$version" ] || version="dev"
fi

if [ -z "$appdir" ]; then
    appdir="$root/dist/AppDir"
    if [ ! -x "$root/out/RecompArch" ]; then
        echo "out/RecompArch is missing: build it first (cmake --build --preset linux-clang)"
        exit 1
    fi
    rm -rf "$appdir"
    lic="$appdir/usr/share/licenses/RecompArch"
    mkdir -p "$appdir/usr/bin/shadercache" "$lic" "$appdir/usr/share/applications" \
             "$appdir/usr/share/icons/hicolor/512x512/apps"

    cp "$root/out/RecompArch" "$appdir/usr/bin/"
    strip --strip-debug "$appdir/usr/bin/RecompArch"
    # (-L: out/ holds symlinks to the versioned files)
    cp -L "$root/out/libSDL3.so.0" "$root/out/libdxvk_d3d11.so.0" "$root/out/libdxvk_dxgi.so.0" "$appdir/usr/bin/"
    # webcam body tracking (batch 14; cmake/pose.cmake): ONNX Runtime and the pose models, loaded
    # only when a game's Kinect input is Webcam; licences in out/licenses (copied below)
    if [ -f "$root/out/pose/libonnxruntime.so.1" ]; then
        mkdir -p "$appdir/usr/bin/pose"
        cp "$root/out/pose/"* "$appdir/usr/bin/pose/"
    else
        echo "Warning: no out/pose/libonnxruntime.so.1: no webcam body tracking in the AppImage" >&2
    fi
    # the Kinect driver library and its libusb (batch 13): loaded only when a Kinect is picked for a game
    for lib in librecomparch_kinect.so libusb-1.0.so; do
        [ -f "$root/out/$lib" ] && cp -L "$root/out/$lib" "$appdir/usr/bin/" || echo "Warning: no out/$lib: no real-Kinect support" >&2
    done

    cat > "$appdir/AppRun" <<'EOF'
#!/bin/sh
here="$(dirname "$(readlink -f "$0")")"
exec "$here/usr/bin/RecompArch" "$@"
EOF

    cp "$root/data/linux/recomparch.desktop" "$root/data/icons/recomparch.png" "$appdir/"
    cp "$root/data/linux/recomparch.desktop" "$appdir/usr/share/applications/"
    cp "$root/data/icons/recomparch.png" "$appdir/usr/share/icons/hicolor/512x512/apps/"
    # (the window's own icon when the desktop has none for it)
    cp "$root/data/icons/recomparch.png" "$appdir/usr/bin/"

    # the program's licence and those of everything packed with it
    cp "$root/LICENSE" "$root/README.md" "$root/CREDITS.md" "$lic/"
    cp "$build/_deps/sdl3-src/LICENSE.txt" "$lic/SDL3.txt"
    cp "$build/_deps/imgui-src/LICENSE.txt" "$lic/imgui.txt"
    cp "$build/vkd3d-2.1/src/vkd3d_build/LICENSE" "$lic/vkd3d-shader.txt"   # (PREFIX of vkd3d_build in CMakeLists.txt)
    cp "$root/data/linux/licenses/dxvk.txt" "$lic/dxvk.txt"
    cp "$root/data/linux/licenses/nod.txt" "$lic/nod.txt"
    cp "$build/deps/libarchive/src/recomp_libarchive/COPYING" "$lic/libarchive.txt"
    cp "$build/deps/zlib/src/recomp_zlib/LICENSE" "$lic/zlib.txt"
    cp "$build/deps/xz/src/recomp_lzma/COPYING.0BSD" "$lic/liblzma.txt"
    cp "$build/licenses/nlohmann-json-LICENSE.MIT.txt" "$lic/nlohmann-json.txt"
    cp "$build/_deps/mgba-src/LICENSE" "$lic/mGBA.txt"
    # and everything else the build collects in out/licenses (sentry-native with mpack and
    # libunwind, nod's Rust crates, rcheevos, glslang, SPIRV-Cross, xdelta3, libusb, ...)
    cp "$root/out/licenses/"* "$lic/"

    if [ "$stage_only" = 1 ]; then
        echo "AppDir staged: $appdir"
        exit 0
    fi
fi

# (build artifacts copied between machines lose the executable bit)
chmod +x "$appdir/AppRun" "$appdir/usr/bin/RecompArch"

shaders="$appdir/usr/bin/shadercache"
if [ -n "$cache" ]; then
    cp "$cache"/*.cso "$cache"/*_keys.bin "$shaders/"
else
    cp "$root"/data/shadercache/*_keys.bin "$shaders/"
    "$appdir/usr/bin/RecompArch" --precompile-shaders "$shaders"
fi
# (no pipeline lists are shipped: each game records its own on first play)

# fetched once, checked by SHA-256 and reused on later runs
tools="$build/appimage-tools"
mkdir -p "$tools"
fetch() {
    # keep a cached copy whose hash is right; else download beside it, verify, then put it in place
    local download_address="$1" wanted_digest="$2" destination="$3"
    if [ -f "$destination" ] && printf '%s  %s\n' "$wanted_digest" "$destination" | sha256sum -c --status; then
        return 0
    fi
    local partial_download="$destination.part"
    curl --fail --location --silent --show-error --output "$partial_download" "$download_address"
    if ! printf '%s  %s\n' "$wanted_digest" "$partial_download" | sha256sum -c --status; then
        printf 'checksum mismatch: %s\n' "$download_address"
        exit 1
    fi
    mv -f "$partial_download" "$destination"
}
fetch https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage \
      ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0 "$tools/appimagetool"
chmod +x "$tools/appimagetool"
fetch https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64 \
      2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d "$tools/runtime-x86_64"

mkdir -p "$root/dist"
target="$root/dist/RecompArch-$version-linux-x86_64.AppImage"
rm -f "$target"
# extract-and-run: no FUSE needed (CI containers have none)
ARCH=x86_64 APPIMAGE_EXTRACT_AND_RUN=1 "$tools/appimagetool" --no-appstream \
    --runtime-file "$tools/runtime-x86_64" "$appdir" "$target"
echo "packaged: $target"
