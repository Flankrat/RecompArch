// SPDX-License-Identifier: GPL-2.0-only
// The textures a game draws into for the hub (platform/embed.h "the shared textures"): made by
// whichever backend draws, Direct3D 11 on its own device, Vulkan and OpenGL through a small
// Direct3D 11 device of this module's own on the hub's card (Vulkan imports the textures;
// OpenGL draws into a plain texture of this device through WGL_NV_DX_interop2, which the
// device then copies into the shared one: Embed_CopyInterop).
#include "../embed.h"
#include "../../log.h"

#include <cstring>
#include <d3d11_1.h>
#include <dxgi1_2.h>

namespace
{
EmbedTexture s_tex[kEmbedBuffers];
uint32_t s_w = 0, s_h = 0, s_gen = 0;
ID3D11Device* s_ownDevice = nullptr;   // (Vulkan, OpenGL: made once, kept)
ID3D11DeviceContext* s_ownContext = nullptr;
ID3D11Texture2D* s_interop = nullptr;  // (OpenGL: what it draws into, on the own device)
}   // namespace

IDXGIAdapter* Embed_HubAdapter()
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

bool Embed_HubLuid(uint8_t luid[8])
{
    EmbedShared* b = Embed_Block();
    if (!b || (!b->adapterLow && !b->adapterHigh)) return false;
    // (a LUID's bytes: LowPart then HighPart, little-endian, as VkPhysicalDeviceIDProperties
    // and GL_DEVICE_LUID_EXT give them)
    uint32_t low = b->adapterLow;
    int32_t high = b->adapterHigh;
    memcpy(luid, &low, 4);
    memcpy(luid + 4, &high, 4);
    return true;
}

void Embed_ReleaseTextures()
{
    if (s_interop) s_interop->Release();
    s_interop = nullptr;
    for (EmbedTexture& t : s_tex)
    {
        if (t.mutex) t.mutex->Release();
        if (t.tex) t.tex->Release();
        if (t.handle) CloseHandle((HANDLE)t.handle);
        t = EmbedTexture{};
    }
}

bool Embed_MakeTextures(ID3D11Device* device, uint32_t w, uint32_t h)
{
    Embed_ReleaseTextures();
    EmbedShared* b = Embed_Block();
    if (!b) return false;
    if (!device)
    {
        // Vulkan / OpenGL: a device on the hub's card only to make the textures (shared
        // textures open only on the card that made them)
        if (!s_ownDevice)
        {
            IDXGIAdapter* onCard = Embed_HubAdapter();
            D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
            HRESULT hr = D3D11CreateDevice(onCard, onCard ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &fl,
                                           1, D3D11_SDK_VERSION, &s_ownDevice, nullptr, nullptr);
            if (onCard) onCard->Release();
            if (FAILED(hr))
            {
                LOG_ERROR("embed: no Direct3D 11 device to make the shared textures ({:08x})", (uint32_t)hr);
                return false;
            }
            s_ownDevice->GetImmediateContext(&s_ownContext);
        }
        device = s_ownDevice;
        // (OpenGL's: a plain texture, the same size and format, not shared)
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&td, nullptr, &s_interop))) s_interop = nullptr;
    }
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
        EmbedTexture& t = s_tex[i];
        HRESULT hr = device->CreateTexture2D(&td, nullptr, &t.tex);
        IDXGIResource1* res = nullptr;
        if (SUCCEEDED(hr)) hr = t.tex->QueryInterface(__uuidof(IDXGIResource1), (void**)&res);
        std::string name = Embed_TextureName(Embed_Name(), gen, i);
        std::wstring wname(name.begin(), name.end());
        HANDLE handle = nullptr;
        if (SUCCEEDED(hr)) hr = res->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, wname.c_str(), &handle);
        t.handle = handle;
        if (res) res->Release();
        if (SUCCEEDED(hr)) hr = t.tex->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&t.mutex);
        if (FAILED(hr))
        {
            LOG_ERROR("embed: cannot make the shared texture {} ({}x{}): {:08x}", name, w, h, (uint32_t)hr);
            Embed_ReleaseTextures();
            return false;
        }
    }
    s_w = w;
    s_h = h;
    s_gen = gen;
    b->texW = w;
    b->texH = h;
    b->latest = 0;
    b->generation = gen;   // (last: the hub opens them once it sees the new generation)
    LOG_INFO("embed: shared textures {}x{} (generation {})", w, h, gen);
    return true;
}

void* Embed_OwnDevice() { return s_ownDevice; }
void* Embed_InteropTexture() { return s_interop; }

bool Embed_CopyInterop(int index, uint32_t ms)
{
    IDXGIKeyedMutex* m = s_tex[index].mutex;
    if (!m || !s_interop || !s_ownContext) return false;
    HRESULT r = m->AcquireSync(0, ms);
    if (r != S_OK)
    {
        // (WAIT_ABANDONED: the hub ended while holding it; let go, not copied this time)
        if (r == (HRESULT)WAIT_ABANDONED) m->ReleaseSync(0);
        return false;
    }
    // (after OpenGL's unlock: the device's copy waits for OpenGL's drawing on the GPU)
    s_ownContext->CopyResource(s_tex[index].tex, s_interop);
    m->ReleaseSync(0);
    s_ownContext->Flush();   // (to the GPU now: the hub's copy waits for it there)
    return true;
}

const EmbedTexture& Embed_Texture(int index) { return s_tex[index]; }
uint32_t Embed_TexturesWidth() { return s_w; }
uint32_t Embed_TexturesHeight() { return s_h; }
uint32_t Embed_TexturesGeneration() { return s_tex[0].tex ? s_gen : 0; }

int Embed_NextTexture()
{
    EmbedShared* b = Embed_Block();
    return b ? (int)(b->latest + 1) % kEmbedBuffers : 0;
}

void Embed_Publish(int index, bool vsync)
{
    EmbedShared* b = Embed_Block();
    if (!b) return;
    b->vsync = vsync ? 1 : 0;
    LARGE_INTEGER qpc;
    QueryPerformanceCounter(&qpc);
    b->frameQpc = (uint64_t)qpc.QuadPart;
    b->latest = (uint32_t)index;
    b->frames.fetch_add(1);
    Embed_SignalFrame();
}
