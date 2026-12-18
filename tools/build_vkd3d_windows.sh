#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# build_vkd3d_windows.sh - builds vkd3d-shader for 64-bit Windows (libvkd3d-shader-1.dll) with
# MinGW-w64, for the Windows Vulkan and OpenGL backends (runtime/gx/vkd3d_util.h: they turn the
# generated HLSL into SPIR-V with it, as the Linux and Android builds do with a static copy).
# MSVC can't build vkd3d, so the Windows build takes the DLL this makes:
#   cmake ... -DRECOMP_VKD3D_DLL=<out dir>/libvkd3d-shader-1.dll
#
# usage: bash tools/build_vkd3d_windows.sh [-h] <out dir> [<work dir>]
#   <out dir>   where libvkd3d-shader-1.dll goes
#   <work dir>  where the sources are downloaded and built (default ~/.cache/recomparch-vkd3d-win64;
#               kept between runs, so a second run only copies the DLL again)
# Runs on Linux or in WSL. Needs: x86_64-w64-mingw32-gcc (Debian/Ubuntu: mingw-w64), bison,
# flex, Perl's JSON module (libjson-perl), curl, make. The same vkd3d release and Khronos
# headers as CMakeLists.txt, checked against the same SHA-256 sums. The DLL needs no MinGW
# runtime DLLs (-static-libgcc; MinGW's win32 thread model has no winpthread) and imports only
# KERNEL32 and msvcrt.
[ "$1" = -h ] || [ "$1" = --help ] || [ -z "$1" ] && { sed -n 2,17p "$0"; exit 0; }
set -e
out=$(mkdir -p "$1" && cd "$1" && pwd)
work=${2:-$HOME/.cache/recomparch-vkd3d-win64}
mkdir -p "$work/dl" "$work/stub"

# a pinned archive, downloaded once and checked
fetch() {   # url sha256 file
    [ -f "$work/dl/$3" ] || curl -fsSL -o "$work/dl/$3" "$1"
    echo "$2  $work/dl/$3" | sha256sum -c --quiet - || { echo "$3: wrong checksum"; rm -f "$work/dl/$3"; exit 1; }
}
ver=2.1   # (2.0 added HLSL's SV_ClipDistance: GX's depth clipping, runtime/gx/shadergen.h)
fetch https://dl.winehq.org/vkd3d/source/vkd3d-$ver.tar.xz \
      7510146aff2adfb4ae07ab890701a607e5ff7c66e57100cfc9f630ec92eeda6a vkd3d-$ver.tar.xz
fetch https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/vulkan-sdk-1.4.341.0.tar.gz \
      d73bc5036b6556b741f6985ff600ca720308c5f2850e4a43ceb498bd3de069e7 vulkan-headers.tar.gz
fetch https://github.com/KhronosGroup/SPIRV-Headers/archive/refs/tags/vulkan-sdk-1.4.341.0.tar.gz \
      cab0a654c4917e16367483296b44cdb1d614e3120c721beafcd37e3a8580486c spirv-headers.tar.gz
# unpacked once (vkd3d with the archive's own times: else make reruns autotools)
# (vkd3d's folder by version: a work dir from an older release unpacks the new one beside it)
for a in vkd3d-$ver:vkd3d-$ver.tar.xz vulkan:vulkan-headers.tar.gz spirv:spirv-headers.tar.gz; do
    d=$work/${a%%:*}
    [ -d "$d" ] || { mkdir -p "$d"; tar -xf "$work/dl/${a#*:}" -C "$d" --strip-components=1; }
done

# configure insists on a Vulkan library for libvkd3d (D3D12 on Vulkan), which isn't built here:
# an import library for vulkan-1.dll with one name in it satisfies the check (libvkd3d-shader
# never calls Vulkan, so the DLL has no import of it: see "imports" at the end)
if [ ! -s "$work/stub/libvulkan-1.a" ]; then   # (-s: an empty one from a failed run is made again)
    printf 'LIBRARY vulkan-1.dll\nEXPORTS\nvkGetInstanceProcAddr\n' > "$work/stub/vulkan-1.def"
    (cd "$work/stub" && x86_64-w64-mingw32-dlltool -d vulkan-1.def -l libvulkan-1.a)   # (temp files in the cwd)
fi
mkdir -p "$work/build-$ver"   # (by version too: an older release's Makefile isn't reused)
cd "$work/build-$ver"
if [ ! -f Makefile ]; then
    ../vkd3d-$ver/configure --host=x86_64-w64-mingw32 --disable-tests --disable-demos --disable-doxygen-doc \
        --enable-shared --disable-static --without-ncurses --without-opengl --without-xcb --with-spirv-tools=no \
        "CFLAGS=-O2" "LDFLAGS=-static-libgcc -L$work/stub" \
        "CPPFLAGS=-I$work/vulkan/include -I$work/spirv/include" > configure.log 2>&1 \
        || { tail -20 configure.log; exit 1; }
fi
# only the shader library; its generated version header first (the full build makes it before
# everything, asking for one library alone doesn't)
make include/private/vkd3d_version.h > make.log 2>&1 || { tail -30 make.log; exit 1; }
make -j"$(nproc)" libvkd3d-shader.la >> make.log 2>&1 || { tail -30 make.log; exit 1; }
dll=$(ls .libs/libvkd3d-shader-*.dll | head -1)
x86_64-w64-mingw32-strip -o "$out/libvkd3d-shader-1.dll" "$dll"
echo "built $out/libvkd3d-shader-1.dll ($(stat -c %s "$out/libvkd3d-shader-1.dll") bytes)"
echo "imports:"; x86_64-w64-mingw32-objdump -p "$dll" | grep 'DLL Name' | sed 's/^/  /'
