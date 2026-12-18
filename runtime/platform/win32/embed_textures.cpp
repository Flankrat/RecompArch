// SPDX-License-Identifier: GPL-2.0-or-later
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

    // a w x h RGBA texture that can be drawn into and read from
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    if (!device)
    {
        // Vulkan and OpenGL: this module's own device on the hub's card, made the first time
        if (!s_ownDevice)
        {
            IDXGIAdapter* adapter = Embed_HubAdapter();
            const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
            HRESULT r = D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                          &level, 1, D3D11_SDK_VERSION, &s_ownDevice, nullptr, nullptr);
            if (adapter) adapter->Release();
            if (FAILED(r))
            {
                s_ownDevice = nullptr;
                LOG_ERROR("embed: could not make a Direct3D 11 device for the shared textures (0x{:08x})", (uint32_t)r);
                return false;
            }
            s_ownDevice->GetImmediateContext(&s_ownContext);
        }
        device = s_ownDevice;
        // OpenGL's plain texture to draw into (no harm when Vulkan doesn't use it)
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &s_interop))) s_interop = nullptr;
    }

    uint32_t gen = b->generation + 1;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    for (int i = 0; i < kEmbedBuffers; i++)
    {
        std::string name = Embed_TextureName(Embed_Name(), gen, i);
        std::wstring wname(name.begin(), name.end());   // (the names are plain ASCII)
        EmbedTexture& t = s_tex[i];
        HRESULT r = device->CreateTexture2D(&desc, nullptr, &t.tex);
        if (SUCCEEDED(r))
        {
            IDXGIResource1* res = nullptr;
            r = t.tex->QueryInterface(__uuidof(IDXGIResource1), (void**)&res);
            if (SUCCEEDED(r))
            {
                HANDLE handle = nullptr;
                r = res->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, wname.c_str(), &handle);
                if (SUCCEEDED(r)) t.handle = handle;
                res->Release();
            }
        }
        else
            t.tex = nullptr;
        if (SUCCEEDED(r)) r = t.tex->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&t.mutex);
        if (FAILED(r))
        {
            LOG_ERROR("embed: could not make the shared texture {} ({}x{}): 0x{:08x}", name, w, h, (uint32_t)r);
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
    // last: a new generation is what makes the hub open the textures, so all else must be set
    b->generation = gen;
    LOG_INFO("embed: shared textures {}x{} made (generation {})", w, h, gen);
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
