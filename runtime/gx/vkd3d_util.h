// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the backends that take their shaders from vkd3d-shader share (Vulkan: gfx_vulkan.cpp,
// OpenGL: gfx_opengl.cpp): vkd3d-shader itself, the generated HLSL compiled to DXBC, as
// D3D11's compiler makes it (so the shader cache's DXBC files are the same for every
// backend), and a cached file's check.
//
// Linux and Android link vkd3d-shader (a static copy). Windows loads it when a backend first
// needs it, from libvkd3d-shader-1.dll next to the program (built with MinGW-w64:
// tools/build_vkd3d_windows.sh; MSVC can't build it), so a program without the DLL still
// starts and plays with Direct3D 11: Vulkan and OpenGL then say why they can't be used. As
// Dolphin loads its optional libraries (Common/DynamicLibrary.h).
#include "gfx.h"

#include <string>
#include <vector>

#ifdef _WIN32
// no declared functions: the names below are pointers with the functions' names, so the code
// that uses them reads the same as where the library is linked
#define VKD3D_SHADER_NO_PROTOTYPES
#include <vkd3d_shader.h>
#define VKD3D_FUNCS(X)                                                                           \
    X(compile) X(free_messages) X(free_shader_code) X(scan) X(free_scan_combined_resource_sampler_info) \
    X(parse_input_signature) X(free_shader_signature)
#define VKD3D_DECLARE(f) extern PFN_vkd3d_shader_##f vkd3d_shader_##f;
VKD3D_FUNCS(VKD3D_DECLARE)
#undef VKD3D_DECLARE
#else
#include <vkd3d_shader.h>
#endif

// Whether vkd3d-shader can be used (Windows: loads the DLL once, and every function above;
// false with why when it isn't there). Elsewhere it is linked: always true. Thread-safe.
bool Vkd3d_Load(std::string& why);

// HLSL (entry point `entry`) to DXBC for shader model 5 (vs_5_0 / ps_5_0). Thread-safe.
bool Vkd3d_CompileHLSL(GfxStage stage, const std::string& hlsl, const char* entry, std::vector<uint8_t>& code,
                       std::string& error);
// Whether DXBC read from the cache is whole (its header's size is the file's)
bool Vkd3d_DXBCValid(const std::vector<uint8_t>& code);
