// SPDX-License-Identifier: GPL-2.0-only
// D3DCompile and D3DCreateBlob for the Direct3D 11 renderer on Linux (dxvk-native): the
// renderer's HLSL is compiled to DXBC by vkd3d-shader, which is linked in, instead of
// Microsoft's d3dcompiler_47. Only what the renderer uses is supported (no include handler).
#include <d3dcompiler.h>
#include <vkd3d_shader.h>
#include <atomic>
#include <cstring>
#include <new>
#include <vector>

namespace
{
// An ID3DBlob: a reference-counted byte buffer.
class Blob final : public ID3D10Blob
{
public:
    explicit Blob(size_t size) : m_data(size, 0) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D10Blob))
        {
            AddRef();
            *out = this;
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        ULONG left = --m_refs;
        if (left == 0) delete this;
        return left;
    }
    void* STDMETHODCALLTYPE GetBufferPointer() override { return m_data.data(); }
    SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return m_data.size(); }

private:
    std::atomic<ULONG> m_refs{1};
    std::vector<uint8_t> m_data;
};

// A new blob of `size` bytes, holding a copy of `data` when it is given; null without memory.
Blob* MakeBlob(const void* data, size_t size)
{
    Blob* b = new (std::nothrow) Blob(size);
    if (b && data && size) memcpy(b->GetBufferPointer(), data, size);
    return b;
}
}  // namespace

extern "C" HRESULT WINAPI D3DCreateBlob(SIZE_T size, ID3DBlob** blob)
{
    if (!blob) return E_INVALIDARG;
    *blob = MakeBlob(nullptr, size);
    return *blob ? S_OK : E_OUTOFMEMORY;
}

extern "C" HRESULT WINAPI D3DCompile(const void* sourceData, SIZE_T sourceSize, const char* sourceName, const D3D_SHADER_MACRO* defines, ID3DInclude* includeHandler, const char* entryPoint, const char* targetProfile, UINT compileFlags, UINT effectFlags, ID3DBlob** compiledShader, ID3DBlob** errorMessages)
{
    (void)compileFlags;   // compile flags: vkd3d-shader has no equivalents we need
    (void)effectFlags;
    if (compiledShader) *compiledShader = nullptr;
    if (errorMessages) *errorMessages = nullptr;
    if (includeHandler) return E_NOTIMPL;   // the renderer never passes an include handler

    // The macros, up to the terminating entry with no name.
    std::vector<vkd3d_shader_macro> macros;
    for (const D3D_SHADER_MACRO* m = defines; m && m->Name; m++) macros.push_back({m->Name, m->Definition ? m->Definition : ""});

    // compile info -> HLSL source info (entry point, profile) -> preprocessor info (macros)
    vkd3d_shader_preprocess_info preprocess{};
    preprocess.type = VKD3D_SHADER_STRUCTURE_TYPE_PREPROCESS_INFO;
    preprocess.macros = macros.data();
    preprocess.macro_count = (unsigned)macros.size();

    vkd3d_shader_hlsl_source_info hlsl{};
    hlsl.type = VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO;
    hlsl.next = &preprocess;
    hlsl.entry_point = entryPoint;
    hlsl.profile = targetProfile;

    static const vkd3d_shader_compile_option kOptions[] = {
        {VKD3D_SHADER_COMPILE_OPTION_API_VERSION, VKD3D_SHADER_API_VERSION_1_19},
    };
    vkd3d_shader_compile_info info{};
    info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    info.next = &hlsl;
    info.source.code = sourceData;
    info.source.size = sourceSize;
    info.source_type = VKD3D_SHADER_SOURCE_HLSL;
    info.target_type = VKD3D_SHADER_TARGET_DXBC_TPF;
    info.options = kOptions;
    info.option_count = 1;
    info.log_level = VKD3D_SHADER_LOG_WARNING;
    info.source_name = sourceName;

    vkd3d_shader_code code{};
    char* messages = nullptr;
    int rc = vkd3d_shader_compile(&info, &code, &messages);
    // Warnings and errors go back as text, terminator included, if the caller wants them.
    if (messages && *messages && errorMessages) *errorMessages = MakeBlob(messages, strlen(messages) + 1);
    vkd3d_shader_free_messages(messages);
    if (rc < 0) return E_FAIL;
    if (compiledShader) *compiledShader = MakeBlob(code.code, code.size);
    vkd3d_shader_free_shader_code(&code);
    return S_OK;
}
