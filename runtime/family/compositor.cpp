// SPDX-License-Identifier: GPL-3.0-or-later
// The compositor (compositor.h): RaHost.present() of family.h, on Windows with Direct3D 11.
//
// How a frame travels, in plain words:
//  1. The family's thread calls present(). A picture in memory is copied into the "newest frame"
//     slot (one slot: a frame not yet drawn is simply replaced), a Direct3D 11 texture is copied
//     on the GPU into the compositor's own texture; then the drawing thread is woken. present()
//     never waits for the display.
//  2. The drawing thread takes the newest frame and draws it, scaled to fit and keeping its shape
//     (black bars where the shapes differ), with one triangle that covers the picture's rectangle
//     and samples the frame with linear filtering:
//     - inside the hub's window: into the shared texture the hub isn't reading (platform/embed.h,
//       its keyed mutex held while drawing), then the hub is told (Embed_Publish), exactly as a
//       GameCube/Wii game's Direct3D 11 renderer does; the hub presents it with the game's VSync;
//     - in this process's own window: into its swap chain, presented with the VSync setting.
//     Over it, the overlay's notices and frame rate (ui/overlay.h), as over a GameCube/Wii game.
//  3. The frame counter goes up (the status line's fps).
//  4. If a screenshot was asked for, the frame is read back and saved (family/frame_shot.h).
#include "family/compositor.h"
#include "config.h"
#include "log.h"

#include <cstddef>

#ifdef _WIN32
#include "family/family_host.h"
#include "family/frame_shot.h"
#include "input/hotkeys.h"
#include "platform/embed.h"
#include "platform/window.h"
#include "ui/overlay.h"

#include <windows.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#ifdef RECOMP_HAS_OVERLAY
#include <imgui.h>
#include <imgui_impl_dx11.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace
{
template <class T> void Free(T*& p)
{
    if (p) p->Release();
    p = nullptr;
}

// One triangle covering the viewport, made from the vertex number; the frame sampled into it
// (alpha ignored: the families' pictures have none)
const char kHlsl[] =
    "Texture2D t : register(t0); SamplerState s : register(s0);\n"
    "struct V { float4 p : SV_Position; float2 uv : TEXCOORD0; };\n"
    "V vs(uint i : SV_VertexID) { V o; float2 q = float2((i << 1) & 2, i & 2);\n"
    "  o.uv = q; o.p = float4(q * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
    "float4 ps(V i) : SV_Target { return float4(t.Sample(s, i.uv).rgb, 1); }\n";

// The newest frame handed over and not drawn yet (s_frameLock)
struct Newest
{
    std::vector<uint8_t> pixels;   // CPU frames: rows packed, 4 bytes a pixel
    uint32_t w = 0, h = 0;
    float aspect = 0;
    bool onGpu = false;            // already in s_frameTex (a Direct3D 11 frame)
    bool d3d12 = false;            // a Direct3D 12 frame still in the family's image (below)
    void* image = nullptr;         //   its image, fences, fence value and generation
    void* fence = nullptr;
    void* release = nullptr;
    uint64_t value = 0, generation = 0;
    uint64_t seq = 0;              // +1 for every frame handed over
};
std::mutex s_frameLock;
Newest s_newest;

// the device's immediate context (the drawing thread, present() of Direct3D 11 frames)
std::mutex s_deviceLock;
HANDLE s_wake = nullptr;   // a frame was handed over
std::atomic<bool> s_started{ false };
std::atomic<uint64_t> s_shown{ 0 };

ID3D11Device* s_dev = nullptr;
ID3D11Device1* s_dev1 = nullptr;   // (opens NT-handle textures)
ID3D11Device5* s_dev5 = nullptr;   // (opens shared fences: Direct3D 12 frames; Windows 10 1703 and later)
ID3D11DeviceContext* s_ctx = nullptr;
ID3D11DeviceContext4* s_ctx4 = nullptr;   // (waits on and signals those fences on the GPU)
ID3D11VertexShader* s_vs = nullptr;
ID3D11PixelShader* s_ps = nullptr;
ID3D11SamplerState* s_samp = nullptr;

// the frame as the family gave it, on the GPU (made again when its size or format changes)
ID3D11Texture2D* s_frameTex = nullptr;
ID3D11ShaderResourceView* s_frameSrv = nullptr;
uint32_t s_fw = 0, s_fh = 0;
DXGI_FORMAT s_fmt = DXGI_FORMAT_UNKNOWN;

// inside the hub: draw targets for the shared textures of one generation
ID3D11RenderTargetView* s_embedRtv[kEmbedBuffers] = {};
uint32_t s_embedGen = 0;

// own window: its swap chain
IDXGISwapChain1* s_swap = nullptr;
ID3D11RenderTargetView* s_swapRtv = nullptr;
uint32_t s_sw = 0, s_sh = 0;

// the family's shared Direct3D 11 textures, opened once each (by their handle)
std::map<void*, ID3D11Texture2D*> s_opened;

// The family's Direct3D 12 images and its two fences, opened once per generation (the family
// makes them again when the picture's size changes, and then closes the old handles, whose
// numbers Windows may give to new ones: so everything is let go when the generation changes)
struct D3D12Shared
{
    uint64_t generation = ~0ull;
    std::map<void*, ID3D11Texture2D*> images;
    void* fenceHandle = nullptr;
    void* releaseHandle = nullptr;
    ID3D11Fence* fence = nullptr;     // the family signals it: the image is finished
    ID3D11Fence* release = nullptr;   // this side signals it: our copy is queued, the image is free again
};
D3D12Shared s_d3d12;

ID3DBlob* Compile(const char* entry, const char* target)
{
    ID3DBlob *code = nullptr, *err = nullptr;
    HRESULT hr = D3DCompile(kHlsl, sizeof(kHlsl) - 1, "compositor", nullptr, nullptr, entry, target, 0, 0, &code, &err);
    if (FAILED(hr)) LOG_ERROR("compositor: shader {}: {}", entry, err ? (const char*)err->GetBufferPointer() : "failed");
    Free(err);
    return SUCCEEDED(hr) ? code : nullptr;
}

// s_frameTex at w x h in format fmt (true: it is there)
bool FrameTexture(uint32_t w, uint32_t h, DXGI_FORMAT fmt)
{
    if (s_frameTex && s_fw == w && s_fh == h && s_fmt == fmt) return true;
    Free(s_frameSrv);
    Free(s_frameTex);
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(s_dev->CreateTexture2D(&td, nullptr, &s_frameTex)) ||
        FAILED(s_dev->CreateShaderResourceView(s_frameTex, nullptr, &s_frameSrv)))
    {
        LOG_ERROR("compositor: could not make the frame's texture ({}x{}, format {})", w, h, (int)fmt);
        Free(s_frameSrv);
        Free(s_frameTex);
        return false;
    }
    s_fw = w, s_fh = h, s_fmt = fmt;
    return true;
}

// The frame, scaled to the largest rectangle of its shape that fits tw x th, centred, black around
void DrawTo(ID3D11RenderTargetView* rtv, uint32_t tw, uint32_t th, float aspect)
{
    static const float black[4] = { 0, 0, 0, 1 };
    s_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    s_ctx->ClearRenderTargetView(rtv, black);
    const float a = aspect > 0 ? aspect : (float)s_fw / (float)s_fh;
    float vw = (float)tw, vh = (float)tw / a;
    if (vh > (float)th) vh = (float)th, vw = (float)th * a;
    D3D11_VIEWPORT vp = {};
    vp.Width = vw;
    vp.Height = vh;
    vp.TopLeftX = ((float)tw - vw) * 0.5f;
    vp.TopLeftY = ((float)th - vh) * 0.5f;
    vp.MaxDepth = 1;
    s_ctx->RSSetViewports(1, &vp);
    s_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    s_ctx->IASetInputLayout(nullptr);
    s_ctx->VSSetShader(s_vs, nullptr, 0);
    s_ctx->PSSetShader(s_ps, nullptr, 0);
    s_ctx->PSSetShaderResources(0, 1, &s_frameSrv);
    s_ctx->PSSetSamplers(0, 1, &s_samp);
    s_ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    s_ctx->PSSetShaderResources(0, 1, &none);
#ifdef RECOMP_HAS_OVERLAY
    // (nothing to show, as nearly always: nullptr. ImGui's renderer puts the state it changes back)
    if (ImDrawData* dd = Overlay_Frame((float)tw, (float)th, ImGui_ImplDX11_NewFrame)) ImGui_ImplDX11_RenderDrawData(dd);
#endif
    s_ctx->OMSetRenderTargets(0, nullptr, nullptr);
}

void ReleaseEmbedTargets()
{
    for (auto& r : s_embedRtv) Free(r);
    s_embedGen = 0;
}

// Inside the hub's window: the shared textures at the game area's size (made again when it
// changes), the frame drawn into the one the hub isn't reading, the hub told
void ShowInHub(float aspect)
{
    EmbedShared* b = Embed_Block();
    uint32_t aw = b->areaW, ah = b->areaH;
    // (a 0 area, the hub minimized: the textures as they are, or the frame's own size)
    if (!aw || !ah) aw = Embed_TexturesWidth() ? Embed_TexturesWidth() : s_fw, ah = Embed_TexturesHeight() ? Embed_TexturesHeight() : s_fh;
    if (aw > 16384 || ah > 16384) return;
    if (!Embed_TexturesGeneration() || aw != Embed_TexturesWidth() || ah != Embed_TexturesHeight())
    {
        ReleaseEmbedTargets();
        if (!Embed_MakeTextures(s_dev, aw, ah)) return;   // (logged; tried again with the next frame)
    }
    if (Embed_TexturesGeneration() != s_embedGen)
    {
        ReleaseEmbedTargets();
        for (int i = 0; i < kEmbedBuffers; i++)
            if (FAILED(s_dev->CreateRenderTargetView(Embed_Texture(i).tex, nullptr, &s_embedRtv[i])))
            {
                LOG_ERROR("compositor: no render target for shared texture {}", i);
                ReleaseEmbedTargets();
                return;
            }
        s_embedGen = Embed_TexturesGeneration();
    }
    const int index = Embed_NextTexture();
    const EmbedTexture& t = Embed_Texture(index);
    const HRESULT got = t.mutex->AcquireSync(0, 100);
    if (got != S_OK)
    {
        // the hub holds it (timeout) or ended holding it (abandoned): this frame is skipped
        static int said = 0;
        if (said++ < 5) LOG_WARN("compositor: shared texture {} not free ({:08x}); frame skipped", index, (uint32_t)got);
        if (got == (HRESULT)WAIT_ABANDONED) t.mutex->ReleaseSync(0);
        return;
    }
    DrawTo(s_embedRtv[index], Embed_TexturesWidth(), Embed_TexturesHeight(), aspect);
    t.mutex->ReleaseSync(0);
    s_ctx->Flush();   // (to the GPU now: the hub's copy waits for it there)
    Embed_Publish(index, g_config.vsync);
    s_shown++;
}

// In this process's own window: its swap chain, at the window's inside size
void ShowInWindow(float aspect)
{
    HWND hwnd = (HWND)Window_Handle();
    if (!hwnd) return;
    RECT rc = {};
    GetClientRect(hwnd, &rc);
    const uint32_t cw = (uint32_t)std::max<LONG>(rc.right - rc.left, 1), ch = (uint32_t)std::max<LONG>(rc.bottom - rc.top, 1);
    if (!s_swap)
    {
        IDXGIDevice* dxgi = nullptr;
        IDXGIAdapter* adapter = nullptr;
        IDXGIFactory2* factory = nullptr;
        HRESULT hr = s_dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgi);
        if (SUCCEEDED(hr)) hr = dxgi->GetAdapter(&adapter);
        if (SUCCEEDED(hr)) hr = adapter->GetParent(__uuidof(IDXGIFactory2), (void**)&factory);
        if (SUCCEEDED(hr))
        {
            DXGI_SWAP_CHAIN_DESC1 sd = {};
            sd.Width = cw;
            sd.Height = ch;
            sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            sd.SampleDesc.Count = 1;
            sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.BufferCount = 2;
            sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            hr = factory->CreateSwapChainForHwnd(s_dev, hwnd, &sd, nullptr, nullptr, &s_swap);
            if (SUCCEEDED(hr)) factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);   // (F11 is ours)
        }
        Free(factory);
        Free(adapter);
        Free(dxgi);
        if (FAILED(hr))
        {
            static bool said = false;
            if (!said) LOG_ERROR("compositor: no swap chain for the window (0x{:08x})", (uint32_t)hr);
            said = true;
            return;
        }
        s_sw = cw, s_sh = ch;
        LOG_INFO("compositor: drawing the game in its own window ({}x{})", cw, ch);
    }
    if (cw != s_sw || ch != s_sh)
    {
        Free(s_swapRtv);
        if (FAILED(s_swap->ResizeBuffers(0, cw, ch, DXGI_FORMAT_UNKNOWN, 0))) return;
        s_sw = cw, s_sh = ch;
    }
    if (!s_swapRtv)
    {
        ID3D11Texture2D* back = nullptr;
        if (FAILED(s_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back))) return;
        const HRESULT hr = s_dev->CreateRenderTargetView(back, nullptr, &s_swapRtv);
        Free(back);
        if (FAILED(hr)) return;
    }
    DrawTo(s_swapRtv, s_sw, s_sh, aspect);
    s_swap->Present(g_config.vsync ? 1 : 0, 0);
    s_shown++;
}

bool CopyD3D12(const Newest& n);

// (holding s_deviceLock) The frame in s_frameTex, read back for a screenshot
bool ReadFrame(std::vector<uint32_t>& rgba)
{
    D3D11_TEXTURE2D_DESC d = {};
    s_frameTex->GetDesc(&d);
    const FramePixels kind = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8X8_UNORM ? FramePixels::Bgra8
                             : d.Format == DXGI_FORMAT_R8G8B8A8_UNORM    ? FramePixels::Rgba8
                             : d.Format == DXGI_FORMAT_R10G10B10A2_UNORM ? FramePixels::Rgb10A2
                                                                         : FramePixels::Unknown;
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    ID3D11Texture2D* copy = nullptr;
    if (kind == FramePixels::Unknown || FAILED(s_dev->CreateTexture2D(&d, nullptr, &copy)))
    {
        LOG_WARN("compositor: a frame of format {} can't be read for a screenshot", (int)d.Format);
        return false;
    }
    s_ctx->CopyResource(copy, s_frameTex);
    D3D11_MAPPED_SUBRESOURCE m = {};
    bool ok = SUCCEEDED(s_ctx->Map(copy, 0, D3D11_MAP_READ, 0, &m));
    if (ok)
    {
        ok = FrameShot_Rgba((const uint8_t*)m.pData, (size_t)m.RowPitch * d.Height, m.RowPitch, d.Width, d.Height, kind, rgba);
        s_ctx->Unmap(copy, 0);
    }
    Free(copy);
    return ok;
}

// The drawing thread: the newest frame, when there is one
void DrawThread()
{
#ifdef RECOMP_HAS_OVERLAY
    // the overlay (its failure leaves the game running without it: notices are only logged then)
    if (Overlay_Begin(Window_Handle()) && ImGui_ImplDX11_Init(s_dev, s_ctx)) Overlay_SetReady();
#endif
    std::vector<uint8_t> drawn;   // (the buffer the newest frame's pixels are swapped into)
    uint64_t seen = 0;
    for (;;)
    {
        WaitForSingleObject(s_wake, 100);
        uint32_t w = 0, h = 0;
        float aspect = 0;
        bool onGpu = false;
        Newest d12;   // (a Direct3D 12 frame: its handles and values)
        {
            std::lock_guard g(s_frameLock);
            if (s_newest.seq == seen) continue;
            seen = s_newest.seq;
            w = s_newest.w, h = s_newest.h, aspect = s_newest.aspect, onGpu = s_newest.onGpu;
            d12.d3d12 = s_newest.d3d12, d12.image = s_newest.image, d12.fence = s_newest.fence, d12.release = s_newest.release;
            d12.value = s_newest.value, d12.generation = s_newest.generation;
            // (the two buffers change places: present() fills the other one next time)
            if (!onGpu && !d12.d3d12) std::swap(drawn, s_newest.pixels);
        }
        std::filesystem::path shot;   // a screenshot asked for: its file, and this frame
        std::vector<uint32_t> picture;
        uint32_t pw = 0, ph = 0;
        {
            std::lock_guard g(s_deviceLock);
            if (d12.d3d12)
            {
                if (!CopyD3D12(d12)) continue;
            }
            else if (!onGpu)
            {
                if (!FrameTexture(w, h, DXGI_FORMAT_B8G8R8A8_UNORM) || drawn.size() < (size_t)w * h * 4) continue;
                s_ctx->UpdateSubresource(s_frameTex, 0, nullptr, drawn.data(), w * 4, 0);
            }
            else if (!s_frameTex)
                continue;
            if (Hotkeys_TakeScreenshotIn(FamilyHost_GameFolder(), shot) && ReadFrame(picture)) pw = s_fw, ph = s_fh;
            if (Embed_Active()) ShowInHub(aspect);
            else ShowInWindow(aspect);
        }
        // (written with the device let go: the family's thread never waits for the file)
        if (pw) FrameShot_Save(shot, pw, ph, picture);
        else if (!shot.empty()) FrameShot_Failed(shot);
    }
}

// A Direct3D 11 texture shared by an NT handle, copied into s_frameTex on the GPU
int PresentD3D11(const RaFrame* f)
{
    if (!f->shared_handle) return RA_ERR_ARGS;
    {
        std::lock_guard g(s_deviceLock);
        if (!s_dev1) return RA_ERR_UNSUPPORTED;
        ID3D11Texture2D*& tex = s_opened[f->shared_handle];
        if (!tex && FAILED(s_dev1->OpenSharedResource1((HANDLE)f->shared_handle, __uuidof(ID3D11Texture2D), (void**)&tex)))
        {
            s_opened.erase(f->shared_handle);
            LOG_ERROR("compositor: could not open the family's shared texture");
            return RA_ERR_FAILED;
        }
        D3D11_TEXTURE2D_DESC d = {};
        tex->GetDesc(&d);
        if (!FrameTexture(d.Width, d.Height, d.Format)) return RA_ERR_FAILED;
        IDXGIKeyedMutex* km = nullptr;
        tex->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&km);
        if (km && km->AcquireSync(0, 100) != S_OK)
        {
            Free(km);
            return RA_OK;   // (busy: this frame is dropped, the next one wins)
        }
        s_ctx->CopyResource(s_frameTex, tex);
        if (km) km->ReleaseSync(0);
        Free(km);
    }
    {
        std::lock_guard g(s_frameLock);
        s_newest.w = s_fw, s_newest.h = s_fh, s_newest.aspect = f->aspect, s_newest.onGpu = true, s_newest.d3d12 = false;
        s_newest.seq++;
    }
    SetEvent(s_wake);
    return RA_OK;
}

// A Direct3D 12 image shared by an NT handle with a shared fence (the Xbox 360: ReXGlue's
// frame export, cores/x360/patches/rexglue/0001).
// present() (on the family's thread) only records the newest frame and wakes the drawing thread:
// it never touches the device, so the family's thread is never held up by the display. The
// drawing thread then, holding the device (CopyD3D12):
//  - opens the image and both fences once per generation on this Direct3D 11 device;
//  - lets the GPU (not a CPU thread) wait until the family's fence reaches fence_value, i.e. until
//    the family's copy into the image is done, then copies it into s_frameTex;
//  - signals the release fence with the same value: the family may write that image again.
// A frame replaced by a newer one before the drawing thread got to it is never copied; the newer
// frame's release value is higher, and fence values only grow, so it frees the older images as
// well. (The family keeps a ring of 3 images and skips, never waits, while all are unreleased;
// it calls present() only for the frames it exported, so the newest one handed over is always
// released in the end. Releasing nothing for a frame present() gave up on stopped the pictures
// for good in the first test: the family then exported, and handed over, nothing more.)
// The Xbox 360 on Vulkan (batch 7b, cores/x360/patches/rexglue/0002) comes the same way: on
// Windows the family makes Direct3D 11 textures and shared fences on this graphics card
// (RaHost.setting "adapter_luid"), ReXGlue's Vulkan driver imports them and copies each frame
// into one, and the frame names them with RA_HANDLE_D3D_SHARED; so both kinds share this path.
int PresentFenced(const RaFrame* f)
{
    if (!f->shared_handle || !f->fence_handle) return RA_ERR_ARGS;
    if (!s_dev1 || !s_dev5 || !s_ctx4)
    {
        static bool said = false;
        if (!said) LOG_ERROR("compositor: Direct3D 12 and Vulkan frames need shared fences in Direct3D 11 (Windows 10 1703 "
                             "or later); the game's pictures can't be shown");
        said = true;
        return RA_ERR_UNSUPPORTED;
    }
    const bool hasNew = RA_HAS_FIELD(RaFrame, f, generation);
    {
        std::lock_guard l(s_frameLock);
        s_newest.w = f->width, s_newest.h = f->height, s_newest.aspect = f->aspect, s_newest.onGpu = false;
        s_newest.d3d12 = true;
        s_newest.image = f->shared_handle, s_newest.fence = f->fence_handle;
        s_newest.release = hasNew ? f->release_fence_handle : nullptr;
        s_newest.value = f->fence_value, s_newest.generation = hasNew ? f->generation : 0;
        s_newest.seq++;
    }
    SetEvent(s_wake);
    return RA_OK;
}

// (the drawing thread, holding s_deviceLock) the Direct3D 12 frame n into s_frameTex
bool CopyD3D12(const Newest& n)
{
    D3D12Shared& s = s_d3d12;
    if (n.generation != s.generation)
    {
        for (auto& [h, tex] : s.images) Free(tex);
        s.images.clear();
        Free(s.fence);
        Free(s.release);
        s.fenceHandle = s.releaseHandle = nullptr;
        s.generation = n.generation;
    }
    // (the fences: also when a handle changes within a generation)
    if (s.fenceHandle != n.fence)
    {
        Free(s.fence);
        s.fenceHandle = nullptr;
        if (FAILED(s_dev5->OpenSharedFence((HANDLE)n.fence, __uuidof(ID3D11Fence), (void**)&s.fence)))
        {
            LOG_ERROR("compositor: could not open the family's Direct3D 12 fence");
            return false;
        }
        s.fenceHandle = n.fence;
    }
    if (s.releaseHandle != n.release)
    {
        Free(s.release);
        s.releaseHandle = nullptr;
        if (n.release && FAILED(s_dev5->OpenSharedFence((HANDLE)n.release, __uuidof(ID3D11Fence), (void**)&s.release)))
        {
            LOG_ERROR("compositor: could not open the family's release fence");
            return false;
        }
        s.releaseHandle = n.release;
    }
    ID3D11Texture2D*& tex = s.images[n.image];
    if (!tex)
    {
        if (FAILED(s_dev1->OpenSharedResource1((HANDLE)n.image, __uuidof(ID3D11Texture2D), (void**)&tex)))
        {
            s.images.erase(n.image);
            static int said = 0;
            if (said++ < 3)
                LOG_ERROR("compositor: could not open the family's shared image (is it on another graphics card than the "
                          "hub's?)");
            return false;
        }
        D3D11_TEXTURE2D_DESC d = {};
        tex->GetDesc(&d);
        LOG_INFO("compositor: shared image opened: {}x{}, format {}, generation {}", d.Width, d.Height, (int)d.Format,
                 n.generation);
    }
    D3D11_TEXTURE2D_DESC d = {};
    tex->GetDesc(&d);
    if (!FrameTexture(d.Width, d.Height, d.Format)) return false;
    s_ctx4->Wait(s.fence, n.value);             // (on the GPU: the family's copy is done)
    s_ctx->CopyResource(s_frameTex, tex);
    if (s.release) s_ctx4->Signal(s.release, n.value);   // (on the GPU, after the copy)
    return true;
}

// The GPU kinds of later batches: their place, and a clear answer until then
int NotYet(const char* what, const char* batch)
{
    static std::atomic<int> said{ 0 };
    if (said++ < 1) LOG_WARN("compositor: {} frames are not shown yet ({}); the family should present another kind", what, batch);
    return RA_ERR_UNSUPPORTED;
}
}  // namespace

bool Compositor_Start()
{
    if (s_started) return true;
    // the window first: hidden when the game is drawn inside the hub (it still takes messages:
    // fullscreen requests go to the hub), else the game's own window
    if (!Window_Handle() && !Window_Create(g_config.windowWidth, g_config.windowHeight, g_config.fullscreen)) return false;
    IDXGIAdapter* adapter = Embed_Active() ? Embed_HubAdapter() : nullptr;   // (shared textures open only on the card that made them)
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1,
                                   D3D11_SDK_VERSION, &s_dev, nullptr, &s_ctx);
    Free(adapter);
    if (FAILED(hr))
    {
        LOG_ERROR("compositor: no Direct3D 11 device (0x{:08x}); the game's pictures can't be shown", (uint32_t)hr);
        return false;
    }
    s_dev->QueryInterface(__uuidof(ID3D11Device1), (void**)&s_dev1);
    s_dev->QueryInterface(__uuidof(ID3D11Device5), (void**)&s_dev5);          // (null before Windows 10 1703)
    s_ctx->QueryInterface(__uuidof(ID3D11DeviceContext4), (void**)&s_ctx4);
    ID3DBlob* vsb = Compile("vs", "vs_4_0");
    ID3DBlob* psb = Compile("ps", "ps_4_0");
    D3D11_SAMPLER_DESC smp = {};
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.MaxLOD = D3D11_FLOAT32_MAX;
    const bool ok = vsb && psb &&
                    SUCCEEDED(s_dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &s_vs)) &&
                    SUCCEEDED(s_dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &s_ps)) &&
                    SUCCEEDED(s_dev->CreateSamplerState(&smp, &s_samp));
    Free(vsb);
    Free(psb);
    if (!ok)
    {
        LOG_ERROR("compositor: could not make its drawing resources");
        return false;
    }
    // inside the hub: the shared textures at once (the game area's size, or the Xbox's 640x480
    // while the hub hasn't said), so a computer that can't share them is found out now and the
    // game plays in its own window instead
    if (Embed_Active())
    {
        EmbedShared* b = Embed_Block();
        if (!Embed_MakeTextures(s_dev, b->areaW ? b->areaW.load() : 640, b->areaH ? b->areaH.load() : 480))
        {
            LOG_WARN("compositor: the shared textures can't be made here; the game plays in a window of its own");
            Embed_Leave();
        }
        else
            LOG_INFO("compositor: drawing the game inside the hub's window");
    }
    s_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::thread(DrawThread).detach();
    s_started = true;
    return true;
}

bool Compositor_Started() { return s_started; }

int Compositor_Present(const RaFrame* f)
{
    if (!f || f->struct_size < offsetof(RaFrame, pitch) + sizeof(f->pitch)) return RA_ERR_ARGS;
    if (!s_started) return RA_ERR_UNSUPPORTED;
    if (!f->width || !f->height || f->width > 16384 || f->height > 16384) return RA_ERR_ARGS;
    switch (f->kind)
    {
    case RA_FRAME_CPU_BGRA8:
    {
        if (!f->pixels || f->pitch < f->width * 4) return RA_ERR_ARGS;
        {
            std::lock_guard g(s_frameLock);
            const size_t row = (size_t)f->width * 4;
            s_newest.pixels.resize(row * f->height);
            const uint8_t* src = (const uint8_t*)f->pixels;
            if (f->pitch == row) std::memcpy(s_newest.pixels.data(), src, row * f->height);
            else
                for (uint32_t y = 0; y < f->height; y++) std::memcpy(s_newest.pixels.data() + row * y, src + (size_t)f->pitch * y, row);
            s_newest.w = f->width, s_newest.h = f->height, s_newest.aspect = f->aspect, s_newest.onGpu = false, s_newest.d3d12 = false;
            s_newest.seq++;
        }
        SetEvent(s_wake);
        return RA_OK;
    }
    case RA_FRAME_D3D11_NT: return PresentD3D11(f);
    // the Xbox 360 on Direct3D 12 (batch 7)
    case RA_FRAME_D3D12_FENCED: return PresentFenced(f);
    // the Xbox 360 on Vulkan (batch 7b): Direct3D textures and fences the Vulkan driver imported
    // (RA_HANDLE_D3D_SHARED). Opaque Vulkan handles can't be opened by Direct3D 11; the Vulkan
    // compositor of Linux (compositor_vulkan.cpp, batch 11) takes those.
    case RA_FRAME_VULKAN_EXPORTED:
        if (RA_HAS_FIELD(RaFrame, f, handle_type) && f->handle_type == RA_HANDLE_D3D_SHARED) return PresentFenced(f);
        return NotYet("Vulkan (opaque handles)", "only the Vulkan compositor of Linux takes them");
    default: return RA_ERR_ARGS;
    }
}

uint64_t Compositor_FramesShown() { return s_shown; }

bool Compositor_AdapterLuid(uint8_t luid[8])
{
    if (!s_started || !s_dev) return false;
    IDXGIDevice* dxgi = nullptr;
    IDXGIAdapter* adapter = nullptr;
    DXGI_ADAPTER_DESC desc = {};
    const bool ok = SUCCEEDED(s_dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) &&
                    SUCCEEDED(adapter->GetDesc(&desc));
    Free(adapter);
    Free(dxgi);
    if (ok) std::memcpy(luid, &desc.AdapterLuid, 8);
    return ok;
}

// (the family makes its images here: x360_family.cpp's Direct3D 11 VulkanTargets)
int Compositor_FrameTargets(const RaFrameTargetRequest*, RaFrameTargets*) { return RA_ERR_UNSUPPORTED; }

#endif   // (Linux and Android: compositor_vulkan.cpp)
