// SPDX-License-Identifier: GPL-2.0-or-later
// The Direct3D 11 device and presentation (video_d3d11.h; the window itself is the platform's,
// platform/window.h; where the picture goes in it: video.cpp).
#include "video_d3d11.h"
#include "../config.h"
#include "../log.h"
#include "../platform/platform.h"
#include "../platform/window.h"
#include "../platform/embed.h"
#include "../ui/overlay.h"

#include <imgui_impl_dx11.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#ifdef _WIN32
#include <d3d11_1.h>
#endif

extern std::string g_gpuDescription;   // for crash reports (crash_report.cpp)

namespace gfx_d3d11
{

ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;

static IDXGISwapChain1* s_swapChain = nullptr;
static ID3D11RenderTargetView* s_backbufferRTV = nullptr;   // back buffer 0 as a draw target

namespace
{
// What the final pass binds besides the picture and the target; made once by Video_Init
struct PictureDrawState
{
    ID3D11VertexShader* vertexShader = nullptr;
    ID3D11PixelShader* pixelShader = nullptr;
    ID3D11SamplerState* sampler = nullptr;
    ID3D11Buffer* rectanglesBuffer = nullptr;   // source and destination rectangles, 2 x float4
    ID3D11RasterizerState* rasterizerState = nullptr;
    ID3D11BlendState* blendState = nullptr;
    ID3D11DepthStencilState* depthStencilState = nullptr;
};
PictureDrawState s_pictureDraw;
}   // namespace

#ifdef _WIN32
// Drawn inside the hub's window through shared textures (platform/embed.h, made with this
// device): no swap chain; each frame goes into the texture the hub isn't reading, guarded by its
// keyed mutex (both processes take key 0: it is a lock between them), then the hub is told it's
// ready. A render target view of each, made again with the textures.
static ID3D11RenderTargetView* s_sharedRTV[kEmbedBuffers] = {};

static void ReleaseShared()
{
    for (ID3D11RenderTargetView*& v : s_sharedRTV)
        if (v)
        {
            v->Release();
            v = nullptr;
        }
    Embed_ReleaseTextures();
}

// (Re)makes the shared textures at the hub's game area size, under a new generation's names
static bool MakeShared(uint32_t w, uint32_t h)
{
    ReleaseShared();
    if (!Embed_MakeTextures(g_device, w, h)) return false;
    for (int i = 0; i < kEmbedBuffers; i++)
        if (FAILED(g_device->CreateRenderTargetView(Embed_Texture(i).tex, nullptr, &s_sharedRTV[i])))
        {
            LOG_ERROR("embed: no render target view of shared texture {}", i);
            ReleaseShared();
            return false;
        }
    return true;
}
#endif
// Compiles HLSL source for one entry point; the bytecode, or nullptr (logged) when it fails
static ID3DBlob* CompileHlsl(const char* source, size_t length, const char* entry, const char* target)
{
    ID3DBlob* code = nullptr;
    ID3DBlob* messages = nullptr;
    HRESULT hr = D3DCompile(source, length, nullptr, nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                            &code, &messages);
    if (FAILED(hr))
    {
        LOG_ERROR("presentation shader {} ({}) did not compile: {}", entry, target,
                  messages ? (const char*)messages->GetBufferPointer() : "(no compiler output)");
        if (messages) messages->Release();
        if (code) code->Release();
        return nullptr;
    }
    if (messages) messages->Release();
    return code;
}

// Draws a region of a texture into a rectangle of the target: a 4-vertex strip made from the
// vertex id alone (corner k: x = bit 0, y = bit 1), no vertex buffer
static const char kPresentHlsl[] = R"(
cbuffer PresentRects : register(b0)
{
    float4 srcUV;     // u0, v0, u1, v1
    float4 dstClip;   // left, top, right, bottom in clip space
};
Texture2D picture : register(t0);
SamplerState pictureSampler : register(s0);

struct Corner
{
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

Corner PresentVS(uint id : SV_VertexID)
{
    float2 k = float2(id & 1, (id >> 1) & 1);
    Corner o;
    o.pos = float4(lerp(dstClip.xy, dstClip.zw, k), 0.0, 1.0);
    o.uv = lerp(srcUV.xy, srcUV.zw, k);
    return o;
}

float4 PresentPS(Corner i) : SV_Target
{
    return float4(picture.Sample(pictureSampler, i.uv).rgb, 1.0);
}
)";

// A render target view of the swap chain's back buffer 0, into s_backbufferRTV
static void MakeBackbufferView()
{
    ID3D11Texture2D* back = nullptr;
    if (FAILED(s_swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back)) || !back) return;
    g_device->CreateRenderTargetView(back, nullptr, &s_backbufferRTV);
    back->Release();
}

bool Video_Init()
{
    const VideoConfig& display = g_videoConfig;
    Platform_LogHost();   // the host line goes out before any window exists
    const bool windowMade = Window_Create(display.windowWidth, display.windowHeight, display.fullscreen);
    if (!windowMade) return false;
    HWND window = static_cast<HWND>(Window_Handle());

    unsigned flags = 0;   // device-creation flags
#ifdef _DEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;   // validation messages in debug builds
#endif
    // the driver's own threads off on request: a driver fault then happens on the thread (and in
    // the call) that caused it
    if (const char* v = getenv("RECOMP_D3D_NO_DRIVER_THREADS"); v && v[0] == '1')
    {
        flags |= D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS;
        LOG_INFO("RECOMP_D3D_NO_DRIVER_THREADS: Direct3D 11 driver worker threads disabled");
    }

    // the adapter: the hub's when drawing inside it (its shared textures only open there; an
    // explicit adapter needs driver type UNKNOWN), else the default one
    IDXGIAdapter* useAdapter = nullptr;
    D3D_DRIVER_TYPE driverType = D3D_DRIVER_TYPE_HARDWARE;
#ifdef _WIN32
    if (Embed_Active())
    {
        useAdapter = Embed_HubAdapter();
        driverType = D3D_DRIVER_TYPE_UNKNOWN;
    }
#endif
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(useAdapter, driverType, nullptr, flags, &level, 1, D3D11_SDK_VERSION, &g_device, nullptr, &g_ctx);
    if (useAdapter) useAdapter->Release();
    if (FAILED(hr) || !g_device)
    {
        LOG_ERROR("Direct3D 11 device creation failed ({:08x})", (uint32_t)hr);
        return false;
    }

    // the adapter it runs on and the factory that made it (for the swap chain)
    IDXGIDevice* dxgiDevice = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory2* factory = nullptr;
    DXGI_ADAPTER_DESC ad{};
    // each link is asked for only when the one before it came back
    g_device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDevice));
    if (dxgiDevice) dxgiDevice->GetAdapter(&adapter);
    if (adapter)
    {
        adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&factory));
        adapter->GetDesc(&ad);
    }
    const std::string adapterName = Platform_Utf8(ad.Description);
    const uint32_t featureLevel = (uint32_t)g_device->GetFeatureLevel();
    LOG_INFO("Direct3D 11 on {} (feature level {:x})", adapterName, featureLevel);

    // for crash reports: name, video memory, user-mode driver version (when it can be read)
    std::string gpu = std::format("{}, {} MiB video memory", adapterName, (uint64_t)(ad.DedicatedVideoMemory >> 20));
    LARGE_INTEGER umd{};
    if (adapter && SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd)))
    {
        const uint64_t v = (uint64_t)umd.QuadPart;
        gpu += std::format(", driver {}.{}.{}.{}", (v >> 48) & 0xFFFF, (v >> 32) & 0xFFFF, (v >> 16) & 0xFFFF, v & 0xFFFF);
    }
    gpu += std::format(", Direct3D 11 feature level {:x}", featureLevel);
    g_gpuDescription = gpu;

    bool presentReady = true;
#ifdef _WIN32
    if (Embed_Active())
    {
        // drawn into the hub's shared textures instead of a swap chain; this size is made now,
        // so the resize it reports is taken here and the first frame doesn't make them again
        int cw = 0, ch = 0;
        Window_ClientSize(cw, ch);
        Window_TakeResized();
        presentReady = MakeShared((uint32_t)cw, (uint32_t)ch);
    }
    else
#endif
    {
        // two flip-model buffers sized from the window (width and height left at 0)
        const DXGI_SWAP_CHAIN_DESC1 swapChainDescription{
            .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
            .SampleDesc = { .Count = 1 },
            .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
            .BufferCount = 2,
            .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
        };
        hr = factory ? factory->CreateSwapChainForHwnd(g_device, window, &swapChainDescription, nullptr, nullptr, &s_swapChain)
                     : E_FAIL;
        if (FAILED(hr))
        {
            LOG_ERROR("Direct3D 11 swap chain creation failed ({:08x})", (uint32_t)hr);
            presentReady = false;
        }
        else
        {
            // fullscreen is the window layer's; DXGI must not switch on Alt+Enter
            factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
            MakeBackbufferView();
        }
    }
    if (factory) factory->Release();
    if (adapter) adapter->Release();
    if (dxgiDevice) dxgiDevice->Release();
    if (!presentReady) return false;

    // the presentation shaders
    constexpr size_t presentSourceLength = sizeof(kPresentHlsl) - 1;   // the text without its final '\0'
    ID3DBlob* vertexBytecode = CompileHlsl(kPresentHlsl, presentSourceLength, "PresentVS", "vs_5_0");
    ID3DBlob* pixelBytecode = CompileHlsl(kPresentHlsl, presentSourceLength, "PresentPS", "ps_5_0");
    if (!vertexBytecode || !pixelBytecode)
    {
        LOG_ERROR("Direct3D 11: presentation shaders failed to build");
        for (ID3DBlob* compiled : { vertexBytecode, pixelBytecode })
            if (compiled) compiled->Release();
        return false;
    }
    g_device->CreateVertexShader(vertexBytecode->GetBufferPointer(), vertexBytecode->GetBufferSize(), nullptr,
                                 &s_pictureDraw.vertexShader);
    g_device->CreatePixelShader(pixelBytecode->GetBufferPointer(), pixelBytecode->GetBufferSize(), nullptr,
                                &s_pictureDraw.pixelShader);
    vertexBytecode->Release();
    pixelBytecode->Release();

    // fixed state of the picture pass: no culling, no blending, no depth or stencil work
    // (results not checked)
    const D3D11_RASTERIZER_DESC rasterizerDescription{ .FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE };
    g_device->CreateRasterizerState(&rasterizerDescription, &s_pictureDraw.rasterizerState);
    D3D11_BLEND_DESC blendDescription{};
    blendDescription.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    g_device->CreateBlendState(&blendDescription, &s_pictureDraw.blendState);
    const D3D11_DEPTH_STENCIL_DESC depthStencilDescription{};
    g_device->CreateDepthStencilState(&depthStencilDescription, &s_pictureDraw.depthStencilState);
    // bilinear with clamped edges; every mip level allowed
    const D3D11_SAMPLER_DESC samplerDescription{
        .Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
        .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
        .MaxLOD = D3D11_FLOAT32_MAX,
    };
    g_device->CreateSamplerState(&samplerDescription, &s_pictureDraw.sampler);
    const D3D11_BUFFER_DESC rectanglesDescription{
        .ByteWidth = 2 * 4 * sizeof(float),
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
    };
    g_device->CreateBuffer(&rectanglesDescription, nullptr, &s_pictureDraw.rectanglesBuffer);

    // the overlay (its failure leaves the game running without it)
    if (Overlay_Begin(window) && ImGui_ImplDX11_Init(g_device, g_ctx)) Overlay_SetReady();
    return true;
}

void Video_Present(ID3D11ShaderResourceView* srv, float u0, float v0, float u1, float v1, int scale)
{
#ifdef _WIN32
    EmbedShared* embed = Embed_Block();
    int sharedIndex = -1;
    if (embed)
    {
        // the hub's game area changed size: textures of the new size (the hub reopens them)
        if (Window_TakeResized())
        {
            int cw, ch;
            Window_ClientSize(cw, ch);
            g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
            MakeShared((uint32_t)cw, (uint32_t)ch);
        }
        if (!s_sharedRTV[0]) return;
        // the texture the hub isn't reading: not the newest one (a short wait at most, while
        // the hub copies; the hub holds it only for that copy)
        sharedIndex = Embed_NextTexture();
        HRESULT ar = Embed_Texture(sharedIndex).mutex->AcquireSync(0, 100);
        if (ar != S_OK)
        {
            // (WAIT_TIMEOUT: the hub is stuck; WAIT_ABANDONED: it ended while holding it. Not
            // drawn this time; Present goes on, the game doesn't wait for the hub)
            static int skipped = 0;
            if (skipped++ < 5) LOG_WARN("embed: shared texture {} not free ({:08x}); frame skipped", sharedIndex, (uint32_t)ar);
            if (ar == (HRESULT)WAIT_ABANDONED) Embed_Texture(sharedIndex).mutex->ReleaseSync(0);
            return;
        }
    }
    ID3D11RenderTargetView* target = embed ? s_sharedRTV[sharedIndex] : s_backbufferRTV;
    float w = embed ? (float)Embed_TexturesWidth() : 0, h = embed ? (float)Embed_TexturesHeight() : 0;
    if (!embed)
#else
    ID3D11RenderTargetView* target = s_backbufferRTV;
    float w = 0.0f;   // the window size is filled in just below
    float h = 0.0f;
#endif
    {
    // the window changed size: the back buffers follow it (count and format kept)
    if (Window_TakeResized())
    {
        g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
        if (s_backbufferRTV)
        {
            s_backbufferRTV->Release();
            s_backbufferRTV = nullptr;
        }
        s_swapChain->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0);
        MakeBackbufferView();
    }
    int cw = 0, ch = 0;
    Window_ClientSize(cw, ch);
    w = (float)std::max(1, cw);
    h = (float)std::max(1, ch);
    target = s_backbufferRTV;
    }
    D3D11_VIEWPORT vp{ 0.0f, 0.0f, w, h, 0.0f, 1.0f };
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->OMSetRenderTargets(1, &target, nullptr);
    const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    g_ctx->ClearRenderTargetView(target, black);
    if (srv)
    {
        // where the picture goes in the window: fitted by the aspect mode (as
        // Dolphin's AspectMode, VideoCommon/VideoConfig.h: Auto follows the game's widescreen
        // setting, Force 16:9 / 4:3, Custom, or Stretch fills the window), cropped if asked
        int texW = 0, texH = 0;
        {
            ID3D11Resource* res = nullptr;
            srv->GetResource(&res);
            ID3D11Texture2D* tex = nullptr;
            if (res && SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex)))
            {
                D3D11_TEXTURE2D_DESC td;
                tex->GetDesc(&td);
                texW = (int)(td.Width * (u1 - u0));
                texH = (int)(td.Height * (v1 - v0));
                tex->Release();
            }
            if (res) res->Release();
        }
        VideoRect r = Video_PlacePicture(texW, texH, std::max(1, scale), u0, v0, u1, v1, w, h);
        // corners come from the vertex id: nothing in the input assembler but the strip topology
        g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        g_ctx->IASetInputLayout(nullptr);
        // the vertex stage reads both rectangles from its constant buffer 0
        ID3D11Buffer* const rectangleBuffers[1] = { s_pictureDraw.rectanglesBuffer };
        g_ctx->VSSetConstantBuffers(0, 1, rectangleBuffers);
        g_ctx->VSSetShader(s_pictureDraw.vertexShader, nullptr, 0);
        // (the source region, possibly cropped, and the destination in clip space)
        // writes source u/v then destination edges (x 0..w -> -1..1, y 0..h -> 1..-1) into
        // the rectangles buffer; a refused map skips the write, and drawing goes ahead anyway
        const auto uploadRectangles = [&]
        {
            D3D11_MAPPED_SUBRESOURCE rectanglesMapping{};
            if (FAILED(g_ctx->Map(s_pictureDraw.rectanglesBuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &rectanglesMapping)))
                return;
            // float arithmetic in exactly this order: the picture checks compare pixels bit for bit
            const float left = r.x / w * 2.0f - 1.0f;
            const float top = 1.0f - r.y / h * 2.0f;
            const float right = (r.x + r.w) / w * 2.0f - 1.0f;
            const float bottom = 1.0f - (r.y + r.h) / h * 2.0f;
            const float rectangleValues[8] = { u0, v0, u1, v1, left, top, right, bottom };
            std::copy_n(rectangleValues, 8, static_cast<float*>(rectanglesMapping.pData));
            g_ctx->Unmap(s_pictureDraw.rectanglesBuffer, 0);
        };
        // the pixel stage samples the picture; texture and sampler share slot 0
        ID3D11ShaderResourceView* const pictureSources[1] = { srv };
        ID3D11SamplerState* const pictureSamplers[1] = { s_pictureDraw.sampler };
        g_ctx->PSSetShader(s_pictureDraw.pixelShader, nullptr, 0);
        g_ctx->PSSetShaderResources(0, 1, pictureSources);
        uploadRectangles();
        g_ctx->PSSetSamplers(0, 1, pictureSamplers);
        g_ctx->GSSetShader(nullptr, nullptr, 0);   // geometry stage left out
        constexpr UINT everySample = 0xFFFFFFFFu;   // sample mask with no bit cleared
        g_ctx->OMSetBlendState(s_pictureDraw.blendState, nullptr, everySample);
        g_ctx->OMSetDepthStencilState(s_pictureDraw.depthStencilState, 0);
        constexpr UINT pictureVertexCount = 4;   // one strip, two triangles
        g_ctx->RSSetState(s_pictureDraw.rasterizerState);
        g_ctx->Draw(pictureVertexCount, 0);
        ID3D11ShaderResourceView* const noPicture = nullptr;   // the picture becomes a target again next frame
        g_ctx->PSSetShaderResources(0, 1, &noPicture);
        }
    // in-game notices, frame rate, statistics (ui/overlay.h), drawn over the game
    if (ImDrawData* dd = Overlay_Frame(w, h, ImGui_ImplDX11_NewFrame)) ImGui_ImplDX11_RenderDrawData(dd);
#ifdef _WIN32
    if (embed)
    {
        // handed to the hub: sent to the card first (the hub's copy waits for it there), then
        // the lock let go, then this one is the newest and the hub woken. VSync is the hub's
        // present now: it follows this setting (platform/embed.h)
        g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
        g_ctx->Flush();
        Embed_Texture(sharedIndex).mutex->ReleaseSync(0);
        Embed_Publish(sharedIndex, g_videoConfig.vsync);
        return;
    }
#endif
    const UINT syncInterval = g_videoConfig.vsync ? 1u : 0u;
    const HRESULT hr = s_swapChain->Present(syncInterval, 0);
    if (FAILED(hr))
    {
        // only the first few failures reach the log
        static std::atomic<uint32_t> presentFailureCount{ 0 };
        const uint32_t earlierFailures = presentFailureCount.fetch_add(1, std::memory_order_relaxed);
        if (earlierFailures < 5)
        {
            const uint32_t removedReason = static_cast<uint32_t>(g_device->GetDeviceRemovedReason());
            LOG_ERROR("Direct3D 11: frame presentation failed hr={:08x} removed={:08x}", static_cast<uint32_t>(hr), removedReason);
        }
    }
    }

// Whether this computer can draw with Direct3D 11 (gfx.h's GfxBackend::probe): a device as
// Video_Init makes it (feature level 11_0), without a window, then let go. On Linux this is
// dxvk-native, so it also tells whether the Vulkan it runs on is enough for it.
bool Probe(std::string& why)
{
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    ID3D11Device* dev = nullptr;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &dev, nullptr, nullptr);
    if (FAILED(hr) || !dev)
    {
        why = std::format("no Direct3D 11 device (feature level 11_0; {:08x})", (uint32_t)hr);
        return false;
    }
    why = "Direct3D 11";
    IDXGIDevice* dxgiDev = nullptr;
    IDXGIAdapter* adapter = nullptr;
    DXGI_ADAPTER_DESC ad;
    if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDev)) && SUCCEEDED(dxgiDev->GetAdapter(&adapter)) &&
        SUCCEEDED(adapter->GetDesc(&ad)))
        why = Platform_Utf8(ad.Description);
    if (adapter) adapter->Release();
    if (dxgiDev) dxgiDev->Release();
    dev->Release();
    return true;
}

}   // namespace gfx_d3d11
