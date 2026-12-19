// SPDX-License-Identifier: GPL-3.0-or-later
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
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_liveReferences; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        ULONG left = --m_liveReferences;
        if (left == 0) delete this;
        return left;
    }
    void* STDMETHODCALLTYPE GetBufferPointer() override { return m_data.data(); }
    SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return m_data.size(); }

private:
    std::atomic<ULONG> m_liveReferences{1};
    std::vector<uint8_t> m_data;
};

// A new blob of `size` bytes, holding a copy of `data` when it is given; null without memory.
Blob* CreateBlobCopy(const void* data, size_t size)
{
    Blob* b = new (std::nothrow) Blob(size);
    if (b && data && size) memcpy(b->GetBufferPointer(), data, size);
    return b;
}
}  // namespace

extern "C" HRESULT WINAPI D3DCreateBlob(SIZE_T size, ID3DBlob** blob)
{
    if (!blob) return E_INVALIDARG;
    *blob = CreateBlobCopy(nullptr, size);
    return *blob ? S_OK : E_OUTOFMEMORY;
}

extern "C" HRESULT WINAPI D3DCompile(const void* sourceData, SIZE_T sourceSize, const char* sourceName, const D3D_SHADER_MACRO* defines, ID3DInclude* includeHandler, const char* entryPoint, const char* targetProfile, UINT compileFlags, UINT effectFlags, ID3DBlob** compiledShader, ID3DBlob** errorMessages)
{
    // Hands an output back empty; a caller that passed no output is simply skipped.
    auto giveBackNull = [](ID3DBlob** output)
    {
        if (output != nullptr) *output = nullptr;
    };

    // Include handlers are not supported, so refuse before any work is done.
    if (includeHandler != nullptr)
    {
        giveBackNull(errorMessages);
        giveBackNull(compiledShader);
        return E_NOTIMPL;
    }

    // The macros, as vkd3d wants them (a missing value becomes an empty text).
    std::vector<vkd3d_shader_macro> macroList;
    for (const D3D_SHADER_MACRO* macroEntry = defines; macroEntry && macroEntry->Name; ++macroEntry)
    {
        vkd3d_shader_macro macro{};
        macro.name = macroEntry->Name;
        macro.value = macroEntry->Definition ? macroEntry->Definition : "";
        macroList.push_back(macro);
    }

    // These two flag sets have no counterpart in vkd3d and are ignored.
    static_cast<void>(compileFlags);
    static_cast<void>(effectFlags);

    // From here on an output is either a fresh blob or null.
    giveBackNull(compiledShader);
    giveBackNull(errorMessages);

    // Built innermost first, since each description points at the next; the members of each are
    // assigned from the last one back to the first.
    vkd3d_shader_preprocess_info preprocessInfo{};
    preprocessInfo.macro_count = (unsigned int)macroList.size();
    preprocessInfo.macros = macroList.data();
    preprocessInfo.next = nullptr;
    preprocessInfo.type = VKD3D_SHADER_STRUCTURE_TYPE_PREPROCESS_INFO;

    vkd3d_shader_hlsl_source_info hlslInfo{};
    hlslInfo.entry_point = entryPoint;
    hlslInfo.profile = targetProfile;
    hlslInfo.next = &preprocessInfo;
    hlslInfo.type = VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO;

    vkd3d_shader_compile_option apiVersionOption{};
    apiVersionOption.value = VKD3D_SHADER_API_VERSION_1_19;
    apiVersionOption.name = VKD3D_SHADER_COMPILE_OPTION_API_VERSION;

    vkd3d_shader_compile_info compileInfo{};
    compileInfo.source_name = sourceName;
    compileInfo.log_level = VKD3D_SHADER_LOG_WARNING;
    compileInfo.option_count = 1;
    compileInfo.options = &apiVersionOption;
    compileInfo.target_type = VKD3D_SHADER_TARGET_DXBC_TPF;
    compileInfo.source_type = VKD3D_SHADER_SOURCE_HLSL;
    compileInfo.source.size = sourceSize;
    compileInfo.source.code = sourceData;
    compileInfo.next = &hlslInfo;
    compileInfo.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;

    vkd3d_shader_code compiledCode{};
    char* messageText = nullptr;
    const int vkd3dResult = vkd3d_shader_compile(&compileInfo, &compiledCode, &messageText);
    const bool compiled = vkd3dResult >= 0;

    // The shader output comes first: it exists only after a success.
    if (compiled && compiledShader) *compiledShader = CreateBlobCopy(compiledCode.code, compiledCode.size);
    vkd3d_shader_free_shader_code(&compiledCode);

    // Messages exist after a failure as well as after a success.
    if (messageText && messageText[0] && errorMessages)
        *errorMessages = CreateBlobCopy(messageText, strlen(messageText) + 1);
    vkd3d_shader_free_messages(messageText);

    return compiled ? S_OK : E_FAIL;
}
