// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// GLSL (Vulkan GLSL 4.50, as Dolphin writes its shaders) to HLSL (shader model 5), the way
// Dolphin's D3D backends compile its GLSL shaders (VideoCommon/Spirv.cpp,
// VideoBackends/D3DCommon/Shader.cpp): glslang turns the GLSL into SPIR-V, and SPIRV-Cross
// writes that as HLSL. The HLSL then goes through Gfx_CompileShader like every other shader,
// so it works on each backend. Used for Dolphin's post-processing shaders (postprocess.cpp).
//
// Resources keep their binding numbers as registers: a uniform block with binding = 0 is b0,
// a sampler2D with binding = 1 is t1 + s1. The entry point is "main".
#include "gfx.h"

#include <filesystem>
#include <string>

// includeDir: where #include "file" looks (empty: no includes)
bool Glsl_ToHlsl(GfxStage stage, const std::string& glsl, const std::filesystem::path& includeDir, std::string& hlsl,
                 std::string& error);
