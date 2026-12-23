#!/bin/sh
# SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
# Turns the two uber shaders into C arrays (SPIR-V), so neither a player's build nor the running
# game needs a shader compiler. Needs glslangValidator and spirv-val (Debian: glslang-tools, spirv-tools).
#   sh build_shaders.sh
set -e
cd "$(dirname "$0")"
for s in vert frag; do
    glslangValidator -V --target-env vulkan1.2 -o /tmp/nv2a.$s.spv nv2a.$s
    spirv-val --target-env vulkan1.2 /tmp/nv2a.$s.spv
    glslangValidator -V --target-env vulkan1.2 --vn nv2a_$s -o nv2a_$s.h nv2a.$s
done
