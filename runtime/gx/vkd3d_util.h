// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// What the backends that take their shaders from vkd3d-shader share (Vulkan: gfx_vulkan.cpp,
// OpenGL: gfx_opengl.cpp; Linux and Android, where vkd3d-shader is linked): the generated
// HLSL compiled to DXBC, as D3D11's compiler makes it (so the shader cache's DXBC files are
// the same for every backend), and a cached file's check.
#include "gfx.h"

#include <string>
#include <vector>

// HLSL (entry point `entry`) to DXBC for shader model 5 (vs_5_0 / ps_5_0). Thread-safe.
bool Vkd3d_CompileHLSL(GfxStage stage, const std::string& hlsl, const char* entry, std::vector<uint8_t>& code,
                       std::string& error);
// Whether DXBC read from the cache is whole (its header's size is the file's)
bool Vkd3d_DXBCValid(const std::vector<uint8_t>& code);
