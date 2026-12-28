// SPDX-License-Identifier: GPL-3.0-or-later
// The hub's side of a game drawn through shared textures (embed_view.h, platform/embed.h).
#include "embed_view.h"
#include "../platform/embed.h"
#include "../platform/ui.h"
#include "../log.h"

#include <algorithm>

#ifdef _WIN32
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <windows.h>

namespace
{
ID3D11Device* s_dev = nullptr;
ID3D11DeviceContext* s_ctx = nullptr;
EmbedShared* s_block = nullptr;

// the game's textures, opened by name, and their keyed mutexes
ID3D11Texture2D* s_shared[kEmbedBuffers] = {};
IDXGIKeyedMutex* s_mutex[kEmbedBuffers] = {};
uint32_t s_openGen = 0;
// the hub's own copy of the newest frame: what it draws (so it can draw it again, in a frame
// where none came, without touching the game's)
ID3D11Texture2D* s_copy = nullptr;
ID3D11ShaderResourceView* s_srv = nullptr;
int s_w = 0, s_h = 0;
uint64_t s_taken = 0;        // the game's frame count when the newest was copied
uint64_t s_takenQpc = 0;     // when the game finished it (for the latency figures)
uint64_t s_frameTick = 0;    // when the hub last saw a new frame (GetTickCount64; 0: none yet)
bool s_presentPending = false;
// latency figures: frames shown, and their time from the game finishing them to the present
uint64_t s_shown = 0;
double s_latencySum = 0, s_latencyMax = 0;
uint64_t s_latencyFrames = 0;

void CloseShared()
{
    for (int i = 0; i < kEmbedBuffers; i++)
    {
        if (s_mutex[i]) s_mutex[i]->Release();
        if (s_shared[i]) s_shared[i]->Release();
        s_mutex[i] = nullptr;
        s_shared[i] = nullptr;
    }
    s_openGen = 0;
}

void CloseCopy()
{
    if (s_srv) s_srv->Release();
    if (s_copy) s_copy->Release();
    s_srv = nullptr;
    s_copy = nullptr;
    s_w = s_h = 0;
}

// The game made its textures again (a new size): open the new ones
bool OpenShared(uint32_t gen)
{
    CloseShared();
    ID3D11Device1* dev1 = nullptr;
    if (FAILED(s_dev->QueryInterface(__uuidof(ID3D11Device1), (void**)&dev1))) return false;
    bool ok = true;
    for (int i = 0; i < kEmbedBuffers && ok; i++)
    {
        std::string name = Embed_TextureName(Embed_Name(), gen, i);
        std::wstring wname(name.begin(), name.end());
        HRESULT hr = dev1->OpenSharedResourceByName(wname.c_str(), DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                    __uuidof(ID3D11Texture2D), (void**)&s_shared[i]);
        if (SUCCEEDED(hr)) hr = s_shared[i]->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&s_mutex[i]);
        if (FAILED(hr))
        {
            // (once per generation: e.g. the game's device is on another graphics card)
            LOG_WARN("embed: cannot open the game's shared texture {}: {:08x}", name, (uint32_t)hr);
            ok = false;
        }
    }
    dev1->Release();
    if (!ok)
    {
        CloseShared();
        return false;
    }
    s_openGen = gen;
    // the hub's own copy, at the new size
    D3D11_TEXTURE2D_DESC td;
    s_shared[0]->GetDesc(&td);
    if (!s_copy || (int)td.Width != s_w || (int)td.Height != s_h)
    {
        CloseCopy();
        td.MiscFlags = 0;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(s_dev->CreateTexture2D(&td, nullptr, &s_copy)) || FAILED(s_dev->CreateShaderResourceView(s_copy, nullptr, &s_srv)))
        {
            CloseCopy();
            return false;
        }
        s_w = (int)td.Width;
        s_h = (int)td.Height;
        s_taken = 0;   // (nothing copied into this one yet)
    }
    return true;
}
}   // namespace

std::string EmbedView_Begin(ID3D11Device* device, ID3D11DeviceContext* ctx)
{
    EmbedView_End();
    std::string name = Embed_Create(&s_block);
    if (name.empty()) return {};
    s_dev = device;
    s_ctx = ctx;
    s_block->hubWindow = (uint64_t)(uintptr_t)UiWindow_Handle();
    // the hub's graphics card: the game makes its device there, so these textures open here
    IDXGIDevice* dxgiDev = nullptr;
    IDXGIAdapter* adapter = nullptr;
    DXGI_ADAPTER_DESC ad;
    if (SUCCEEDED(device->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDev)) && SUCCEEDED(dxgiDev->GetAdapter(&adapter)) &&
        SUCCEEDED(adapter->GetDesc(&ad)))
    {
        s_block->adapterLow = ad.AdapterLuid.LowPart;
        s_block->adapterHigh = ad.AdapterLuid.HighPart;
    }
    if (adapter) adapter->Release();
    if (dxgiDev) dxgiDev->Release();
    s_shown = s_latencyFrames = 0;
    s_latencySum = s_latencyMax = 0;
    return name;
}

void EmbedView_End()
{
    if (s_latencyFrames)
        LOG_INFO("embed: {} game frames shown; from the game finishing one to the hub presenting it: {:.2f} ms on average, {:.2f} ms at most",
                 s_shown, s_latencySum / s_latencyFrames, s_latencyMax);
    CloseShared();
    CloseCopy();
    Embed_Close();
    s_block = nullptr;
    s_taken = 0;
    s_frameTick = 0;
    s_presentPending = false;
    s_latencyFrames = 0;
}

bool EmbedView_Active() { return s_block != nullptr; }

void EmbedView_Update(int areaW, int areaH, bool focused, bool cursorIn, float u, float v, int screenX, int screenY)
{
    if (!s_block) return;
    s_block->areaW = (uint32_t)std::max(1, areaW);
    s_block->areaH = (uint32_t)std::max(1, areaH);
    s_block->focused = focused ? 1 : 0;
    s_block->cursorIn = cursorIn ? 1 : 0;
    s_block->cursorU = u;
    s_block->cursorV = v;
    s_block->cursorX = screenX;
    s_block->cursorY = screenY;
}

ID3D11ShaderResourceView* EmbedView_Frame(int& width, int& height)
{
    width = s_w;
    height = s_h;
    if (!s_block) return nullptr;
    uint32_t gen = s_block->generation;
    if (gen && gen != s_openGen && !OpenShared(gen)) return nullptr;
    width = s_w;
    height = s_h;
    uint64_t frames = s_block->frames;
    if (s_openGen && frames != s_taken)
    {
        // the newest one: held only for the copy (the game draws into the other meanwhile)
        int i = (int)(s_block->latest % kEmbedBuffers);
        uint64_t qpc = s_block->frameQpc;
        HRESULT hr = s_mutex[i]->AcquireSync(0, 8);
        if (hr == S_OK || hr == (HRESULT)WAIT_ABANDONED)
        {
            s_ctx->CopyResource(s_copy, s_shared[i]);
            s_mutex[i]->ReleaseSync(0);
            s_taken = frames;
            s_takenQpc = qpc;
            s_frameTick = GetTickCount64();
            s_presentPending = true;
        }
    }
    return s_taken ? s_srv : nullptr;
}

bool EmbedView_WaitFrame(unsigned ms) { return s_block && Embed_WaitFrame(ms); }

double EmbedView_SecondsSinceFrame() { return s_block && s_frameTick ? (GetTickCount64() - s_frameTick) / 1000.0 : 0; }

int EmbedView_VSync() { return s_block ? (int)s_block->vsync.load() : 1; }

void EmbedView_Presented()
{
    if (!s_presentPending) return;
    s_presentPending = false;
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    double ms = (double)((int64_t)now.QuadPart - (int64_t)s_takenQpc) * 1000.0 / (double)freq.QuadPart;
    s_shown++;
    if (ms >= 0 && ms < 1000)
    {
        s_latencySum += ms;
        s_latencyMax = std::max(s_latencyMax, ms);
        s_latencyFrames++;
    }
    // every 10 s while it plays: the figures so far
    static uint64_t nextLog = 600;
    if (s_shown >= nextLog)
    {
        nextLog = s_shown + 600;
        if (s_latencyFrames)
            LOG_INFO("embed: {} frames shown, game-to-present {:.2f} ms on average ({:.2f} at most)", s_shown,
                     s_latencySum / s_latencyFrames, s_latencyMax);
    }
}

#else   // (Linux, Android: a game always has a window of its own there)
std::string EmbedView_Begin(ID3D11Device*, ID3D11DeviceContext*) { return {}; }
void EmbedView_End() {}
bool EmbedView_Active() { return false; }
void EmbedView_Update(int, int, bool, bool, float, float, int, int) {}
ID3D11ShaderResourceView* EmbedView_Frame(int& w, int& h) { w = h = 0; return nullptr; }
bool EmbedView_WaitFrame(unsigned) { return false; }
int EmbedView_VSync() { return 1; }
void EmbedView_Presented() {}
double EmbedView_SecondsSinceFrame() { return 0; }
#endif
