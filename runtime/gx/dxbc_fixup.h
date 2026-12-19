// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Helpers for DXBC shader containers (the bytecode D3DCompile returns), used by the Direct3D 11
// backend (gfx_d3d11.cpp) when it makes a shader.
#include <cstddef>
#include <cstdint>

// The container's checksum: Microsoft's MD5 variant over the bytes from offset 20 to `size`.
// The four words go to `out` in the order the container stores them at bytes 4-19.
void DxbcChecksum(const void* data, size_t size, uint32_t out[4]);

// Moves a pixel shader's output declarations that come before its last input declaration to
// just after it, in place, and stores a new checksum. Wine's / Proton's HLSL compiler
// (vkd3d-shader) writes outputs first, and DXVK 2.6.2 (Proton 10.0) then gets dual-source
// blending wrong. Returns true only when the blob was changed; any other blob (vertex shaders,
// blobs already in order, damaged ones) is left byte for byte as it was.
bool FixDxbcDeclarationOrder(void* data, size_t size);
