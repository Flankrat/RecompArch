// SPDX-License-Identifier: GPL-2.0-or-later
// vkd3d-shader helpers of the Vulkan and OpenGL backends (vkd3d_util.h).
#include "vkd3d_util.h"
#include "../log.h"

#include <cstring>
#include <mutex>

#ifdef _WIN32
#include <windows.h>

#define VKD3D_DEFINE(f) PFN_vkd3d_shader_##f vkd3d_shader_##f = nullptr;
VKD3D_FUNCS(VKD3D_DEFINE)
#undef VKD3D_DEFINE

bool Vkd3d_Load(std::string& why)
{
    static std::once_flag once;
    static std::string missing;   // why it can't be used ("": it can)
    std::call_once(once, [] {
        // next to the program, not wherever the DLL search would look first
        wchar_t path[MAX_PATH];
        DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring dll(path, n);
        dll = dll.substr(0, dll.find_last_of(L"\\/") + 1) + L"libvkd3d-shader-1.dll";
        HMODULE lib = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!lib)
        {
            missing = "libvkd3d-shader-1.dll is missing next to the program";
            return;
        }
#define VKD3D_LOAD(f)                                                                     \
    vkd3d_shader_##f = (PFN_vkd3d_shader_##f)(void*)GetProcAddress(lib, "vkd3d_shader_" #f); \
    if (!vkd3d_shader_##f && missing.empty()) missing = "libvkd3d-shader-1.dll has no vkd3d_shader_" #f;
        VKD3D_FUNCS(VKD3D_LOAD)
#undef VKD3D_LOAD
        if (missing.empty()) LOG_INFO("vkd3d-shader: loaded libvkd3d-shader-1.dll");
        else LOG_WARN("vkd3d-shader: {}", missing);
    });
    why = missing;
    return missing.empty();
}
#else
bool Vkd3d_Load(std::string&) { return true; }
#endif

bool Vkd3d_CompileHLSL(GfxStage stage, const std::string& hlsl, const char* entry, std::vector<uint8_t>& code, std::string& error)
{
    if (!Vkd3d_Load(error)) return false;
    vkd3d_shader_hlsl_source_info src{};
    src.type = VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO;
    src.entry_point = entry;
    src.profile = stage == GfxStage::Vertex ? "vs_5_0" : "ps_5_0";
    vkd3d_shader_compile_option options[] = { { VKD3D_SHADER_COMPILE_OPTION_API_VERSION, VKD3D_SHADER_API_VERSION_1_19 } };
    vkd3d_shader_compile_info info{};
    info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    info.next = &src;
    info.source = { hlsl.data(), hlsl.size() };
    info.source_type = VKD3D_SHADER_SOURCE_HLSL;
    info.target_type = VKD3D_SHADER_TARGET_DXBC_TPF;
    info.options = options;
    info.option_count = 1;
    info.log_level = VKD3D_SHADER_LOG_WARNING;
    vkd3d_shader_code out{};
    char* messages = nullptr;
    int ret = vkd3d_shader_compile(&info, &out, &messages);
    if (ret < 0) error = messages && *messages ? messages : "vkd3d-shader error " + std::to_string(ret);
    vkd3d_shader_free_messages(messages);
    if (ret < 0) return false;
    code.assign((const uint8_t*)out.code, (const uint8_t*)out.code + out.size);
    vkd3d_shader_free_shader_code(&out);
    return true;
}

bool Vkd3d_DXBCValid(const std::vector<uint8_t>& code)
{
    if (code.size() < 32 || memcmp(code.data(), "DXBC", 4) != 0) return false;
    uint32_t total;
    memcpy(&total, code.data() + 24, 4);
    return total == code.size();
}
