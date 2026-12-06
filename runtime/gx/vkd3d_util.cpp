// SPDX-License-Identifier: GPL-2.0-only
// vkd3d-shader helpers of the Vulkan and OpenGL backends (vkd3d_util.h).
#include "vkd3d_util.h"

#include <vkd3d_shader.h>

#include <cstring>

bool Vkd3d_CompileHLSL(GfxStage stage, const std::string& hlsl, const char* entry, std::vector<uint8_t>& code, std::string& error)
{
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
