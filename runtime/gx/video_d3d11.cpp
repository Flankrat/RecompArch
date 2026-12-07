// SPDX-License-Identifier: GPL-2.0-only
// The Direct3D 11 device and presentation (video_d3d11.h; the window itself is the platform's,
// platform/window.h; where the picture goes in it: video.cpp).
#include "video_d3d11.h"
#include "../config.h"
#include "../log.h"
#include "../platform/platform.h"
#include "../platform/window.h"
#include "../platform/embed.h"
#include "../ui/overlay.h"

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

static IDXGISwapChain1* s_swapchain = nullptr;
static ID3D11RenderTargetView* s_backbufferRTV = nullptr;
static ID3D11VertexShader* s_blitVS = nullptr;
static ID3D11PixelShader* s_blitPS = nullptr;
static ID3D11SamplerState* s_linearSampler = nullptr;
static ID3D11Buffer* s_blitCB = nullptr;
static ID3D11RasterizerState* s_blitRS = nullptr;
static ID3D11BlendState* s_blitBS = nullptr;
static ID3D11DepthStencilState* s_blitDS = nullptr;

#ifdef _WIN32
// Drawn inside the hub's window through shared textures (platform/embed.h): no swap chain; each
// frame goes into the texture the hub isn't reading, guarded by its keyed mutex (both processes
// take key 0: it is a lock between them), then the hub is told it's ready
struct SharedTarget
{
    ID3D11Texture2D* tex = nullptr;
    IDXGIKeyedMutex* mutex = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    HANDLE handle = nullptr;   // the named shared handle (open while the texture lives)
};
static SharedTarget s_shared[kEmbedBuffers];
static uint32_t s_sharedW = 0, s_sharedH = 0, s_sharedGen = 0;

static void ReleaseShared()
{
    for (SharedTarget& t : s_shared)
    {
        if (t.rtv) t.rtv->Release();
        if (t.mutex) t.mutex->Release();
        if (t.tex) t.tex->Release();
        if (t.handle) CloseHandle(t.handle);
        t = SharedTarget{};
    }
}

// (Re)makes the shared textures at the hub's game area size, under a new generation's names
static bool MakeShared(uint32_t w, uint32_t h)
{
    ReleaseShared();
    EmbedShared* b = Embed_Block();
    uint32_t gen = b->generation + 1;
    for (int i = 0; i < kEmbedBuffers; i++)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        SharedTarget& t = s_shared[i];
        HRESULT hr = g_device->CreateTexture2D(&td, nullptr, &t.tex);
        IDXGIResource1* res = nullptr;
        if (SUCCEEDED(hr)) hr = t.tex->QueryInterface(__uuidof(IDXGIResource1), (void**)&res);
        std::string name = Embed_TextureName(Embed_Name(), gen, i);
        std::wstring wname(name.begin(), name.end());
        if (SUCCEEDED(hr)) hr = res->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, wname.c_str(), &t.handle);
        if (res) res->Release();
        if (SUCCEEDED(hr)) hr = t.tex->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&t.mutex);
        if (SUCCEEDED(hr)) hr = g_device->CreateRenderTargetView(t.tex, nullptr, &t.rtv);
        if (FAILED(hr))
        {
            LOG_ERROR("embed: cannot make the shared texture {} ({}x{}): {:08x}", name, w, h, (uint32_t)hr);
            ReleaseShared();
            return false;
        }
    }
    s_sharedW = w;
    s_sharedH = h;
    s_sharedGen = gen;
    b->texW = w;
    b->texH = h;
    b->latest = 0;
    b->generation = gen;   // (last: the hub opens them once it sees the new generation)
    LOG_INFO("embed: shared textures {}x{} (generation {})", w, h, gen);
    return true;
}

// The hub's graphics card, as the block names it (nullptr: any)
static IDXGIAdapter* HubAdapter()
{
    EmbedShared* b = Embed_Block();
    if (!b || (!b->adapterLow && !b->adapterHigh)) return nullptr;
    IDXGIFactory1* f = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) return nullptr;
    IDXGIAdapter1* a = nullptr;
    IDXGIAdapter* found = nullptr;
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++)
    {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(a->GetDesc1(&d)) && d.AdapterLuid.LowPart == b->adapterLow && d.AdapterLuid.HighPart == b->adapterHigh)
        {
            found = a;
            break;
        }
        a->Release();
    }
    f->Release();
    if (!found) LOG_WARN("embed: the hub's graphics card isn't among this process's; using the default one");
    return found;
}
#endif
static ID3DBlob* Compile(const char* src, const char* entry, const char* target)
{
    ID3DBlob* blob = nullptr;
    ID3DBlob* err = nullptr;
    HRESULT hr = D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
    if (FAILED(hr))
    {
        LOG_ERROR("shader compile failed: {}", err ? (const char*)err->GetBufferPointer() : "?");
        if (err) err->Release();
        return nullptr;
    }
    if (err) err->Release();
    return blob;
}

static const char* kBlitHLSL = R"(
cbuffer C : register(b0) { float4 uvRect; float4 dstRect; };
Texture2D tex : register(t0);
SamplerState samp : register(s0);
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID) {
    V o;
    float2 t = float2((id << 1) & 2, id & 2) * 0.5;   // 0..1 quad corners (triangle strip of 4)
    t = float2(id & 1, id >> 1);
    o.pos = float4(lerp(dstRect.x, dstRect.z, t.x), lerp(dstRect.y, dstRect.w, t.y), 0, 1);
    o.uv = lerp(uvRect.xy, uvRect.zw, t);
    return o;
}
float4 ps(V i) : SV_Target { return float4(tex.Sample(samp, i.uv).rgb, 1.0); }
)";

static void CreateBackbufferRTV()
{
    ID3D11Texture2D* bb = nullptr;
    s_swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb);
    g_device->CreateRenderTargetView(bb, nullptr, &s_backbufferRTV);
    bb->Release();
}

bool Video_Init()
{
    Platform_LogHost();
    if (!Window_Create(g_videoConfig.windowWidth, g_videoConfig.windowHeight, g_videoConfig.fullscreen)) return false;
    HWND hwnd = (HWND)Window_Handle();

    UINT flags = 0;
#ifdef _DEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
    // RECOMP_D3D_NO_DRIVER_THREADS=1: the driver does its work on the calling thread, so a fault
    // in it shows which of our calls caused it (it is otherwise in a driver worker thread)
    if (const char* v = getenv("RECOMP_D3D_NO_DRIVER_THREADS"); v && *v == '1')
    {
        flags |= D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS;
        LOG_INFO("D3D11: driver threading optimizations off (RECOMP_D3D_NO_DRIVER_THREADS)");
    }
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    IDXGIAdapter* onCard = nullptr;
#ifdef _WIN32
    if (Embed_Active()) onCard = HubAdapter();   // (shared textures open only on the card that made them)
#endif
    HRESULT hr = D3D11CreateDevice(onCard, onCard ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, &fl, 1,
                                   D3D11_SDK_VERSION, &g_device, nullptr, &g_ctx);
    if (onCard) onCard->Release();
    if (FAILED(hr))
    {
        LOG_ERROR("D3D11CreateDevice failed {:08x}", (uint32_t)hr);
        return false;
    }
    IDXGIDevice* dxgiDev = nullptr;
    g_device->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDev);
    IDXGIAdapter* adapter = nullptr;
    dxgiDev->GetAdapter(&adapter);
    IDXGIFactory2* factory = nullptr;
    adapter->GetParent(__uuidof(IDXGIFactory2), (void**)&factory);
    DXGI_ADAPTER_DESC ad;
    adapter->GetDesc(&ad);
    LOG_INFO("D3D11 adapter: {} (feature level {:x})", Platform_Utf8(ad.Description), (uint32_t)g_device->GetFeatureLevel());
    {
        // for crash reports (crash_report.cpp): the card, its memory and the driver version
        LARGE_INTEGER umd{};
        std::string driver = SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))
                                 ? std::format(", driver {}.{}.{}.{}", (umd.HighPart >> 16) & 0xFFFF, umd.HighPart & 0xFFFF,
                                               (umd.LowPart >> 16) & 0xFFFF, umd.LowPart & 0xFFFF)
                                 : "";
        g_gpuDescription = std::format("{} ({} MB{}, D3D feature level {:x})", Platform_Utf8(ad.Description),
                                       ad.DedicatedVideoMemory >> 20, driver, (uint32_t)g_device->GetFeatureLevel());
    }

#ifdef _WIN32
    if (Embed_Active())
    {
        // no swap chain: the frames go to the hub (Video_Present), at its game area's size
        int cw, ch;
        Window_ClientSize(cw, ch);
        Window_TakeResized();   // (this size is the one made now)
        if (!MakeShared((uint32_t)cw, (uint32_t)ch)) return false;
    }
    else
#endif
    {
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = 0;
    sd.Height = 0;
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    hr = factory->CreateSwapChainForHwnd(g_device, hwnd, &sd, nullptr, nullptr, &s_swapchain);
    if (FAILED(hr))
    {
        LOG_ERROR("CreateSwapChainForHwnd failed {:08x}", (uint32_t)hr);
        return false;
    }
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    CreateBackbufferRTV();
    }
    factory->Release();
    adapter->Release();
    dxgiDev->Release();

    ID3DBlob* vs = Compile(kBlitHLSL, "vs", "vs_5_0");
    ID3DBlob* ps = Compile(kBlitHLSL, "ps", "ps_5_0");
    if (!vs || !ps)
    {
        LOG_ERROR("present shaders failed to compile");
        return false;
    }
    g_device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &s_blitVS);
    g_device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &s_blitPS);
    vs->Release();
    ps->Release();
    D3D11_SAMPLER_DESC smp{};
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.MaxLOD = D3D11_FLOAT32_MAX;
    g_device->CreateSamplerState(&smp, &s_linearSampler);
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = 32;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    g_device->CreateBuffer(&bd, nullptr, &s_blitCB);
    D3D11_RASTERIZER_DESC rs{};
    rs.FillMode = D3D11_FILL_SOLID;
    rs.CullMode = D3D11_CULL_NONE;
    g_device->CreateRasterizerState(&rs, &s_blitRS);
    D3D11_BLEND_DESC bs{};
    bs.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    g_device->CreateBlendState(&bs, &s_blitBS);
    D3D11_DEPTH_STENCIL_DESC ds{};
    g_device->CreateDepthStencilState(&ds, &s_blitDS);
    Overlay_Init(hwnd, g_device, g_ctx);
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
        if (!s_shared[0].tex) return;
        // the texture the hub isn't reading: not the newest one (a short wait at most, while
        // the hub copies; the hub holds it only for that copy)
        sharedIndex = (int)(embed->latest + 1) % kEmbedBuffers;
        HRESULT ar = s_shared[sharedIndex].mutex->AcquireSync(0, 100);
        if (ar != S_OK)
        {
            // (WAIT_TIMEOUT: the hub is stuck; WAIT_ABANDONED: it ended while holding it. Not
            // drawn this time; Present goes on, the game doesn't wait for the hub)
            static int skipped = 0;
            if (skipped++ < 5) LOG_WARN("embed: shared texture {} not free ({:08x}); frame skipped", sharedIndex, (uint32_t)ar);
            if (ar == (HRESULT)WAIT_ABANDONED) s_shared[sharedIndex].mutex->ReleaseSync(0);
            return;
        }
    }
    ID3D11RenderTargetView* target = embed ? s_shared[sharedIndex].rtv : s_backbufferRTV;
    float w = embed ? (float)s_sharedW : 0, h = embed ? (float)s_sharedH : 0;
    if (!embed)
#else
    ID3D11RenderTargetView* target = s_backbufferRTV;
    float w = 0, h = 0;
#endif
    {
    if (Window_TakeResized())
    {
        g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
        if (s_backbufferRTV) s_backbufferRTV->Release();
        s_swapchain->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0);
        CreateBackbufferRTV();
    }
    int cw, ch;
    Window_ClientSize(cw, ch);
    w = (float)std::max(1, cw);
    h = (float)std::max(1, ch);
    target = s_backbufferRTV;
    }
    D3D11_VIEWPORT vp{ 0, 0, w, h, 0, 1 };
    g_ctx->RSSetViewports(1, &vp);
    float black[4] = { 0, 0, 0, 1 };
    g_ctx->OMSetRenderTargets(1, &target, nullptr);
    g_ctx->ClearRenderTargetView(target, black);
    if (srv)
    {
        // letterbox to the picture's shape (Display > GameCube / Wii > Aspect ratio, as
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
        float x0 = r.x, y0 = r.y, dw = r.w, dh = r.h;
        float cb[8] = { u0, v0, u1, v1,
                        x0 / w * 2 - 1, 1 - y0 / h * 2, (x0 + dw) / w * 2 - 1, 1 - (y0 + dh) / h * 2 };
        D3D11_MAPPED_SUBRESOURCE m;
        g_ctx->Map(s_blitCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
        memcpy(m.pData, cb, sizeof(cb));
        g_ctx->Unmap(s_blitCB, 0);
        g_ctx->IASetInputLayout(nullptr);
        g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        g_ctx->VSSetShader(s_blitVS, nullptr, 0);
        g_ctx->VSSetConstantBuffers(0, 1, &s_blitCB);
        g_ctx->PSSetShader(s_blitPS, nullptr, 0);
        g_ctx->PSSetShaderResources(0, 1, &srv);
        g_ctx->PSSetSamplers(0, 1, &s_linearSampler);
        g_ctx->RSSetState(s_blitRS);
        g_ctx->OMSetBlendState(s_blitBS, nullptr, 0xFFFFFFFF);
        g_ctx->OMSetDepthStencilState(s_blitDS, 0);
        g_ctx->GSSetShader(nullptr, nullptr, 0);
        g_ctx->Draw(4, 0);
        ID3D11ShaderResourceView* nullSrv = nullptr;
        g_ctx->PSSetShaderResources(0, 1, &nullSrv);
    }
    Overlay_Render(w, h);   // in-game notices (interpreter fallback), drawn over the game
#ifdef _WIN32
    if (embed)
    {
        // handed to the hub: sent to the card first (the hub's copy waits for it there), then
        // the lock let go, then this one is the newest and the hub woken. VSync is the hub's
        // present now: it follows this setting (platform/embed.h)
        g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
        g_ctx->Flush();
        s_shared[sharedIndex].mutex->ReleaseSync(0);
        embed->vsync = g_videoConfig.vsync ? 1 : 0;
        LARGE_INTEGER qpc;
        QueryPerformanceCounter(&qpc);
        embed->frameQpc = (uint64_t)qpc.QuadPart;
        embed->latest = (uint32_t)sharedIndex;
        embed->frames.fetch_add(1);
        Embed_SignalFrame();
        return;
    }
#endif
    HRESULT hr = s_swapchain->Present(g_videoConfig.vsync ? 1 : 0, 0);
    if (FAILED(hr))
    {
        static int failures = 0;
        if (failures++ < 5)
            LOG_ERROR("Present failed {:08x} (device removed reason {:08x})", (uint32_t)hr, (uint32_t)g_device->GetDeviceRemovedReason());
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
