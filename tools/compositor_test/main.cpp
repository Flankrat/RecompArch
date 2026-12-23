// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_compositor_test: the picture path of a console family that draws by itself (the Xbox, the
// Xbox 360), without a game: made-up frames go into the real compositor (runtime/family/compositor.cpp,
// compositor_vulkan.cpp), as a family hands them over, and a screenshot is asked for, as the hub's button
// does. Checked: the picture has the frame's own size and exactly its colours, only one is taken for one
// request, the player is told where it is or that it couldn't be written, and the notice is drawn over
// the game (Windows, where the shown picture can be read here) but is never in a screenshot.
// No window opens: Windows draws into shared textures, as inside the hub; Linux into a Vulkan surface
// without a screen (VK_EXT_headless_surface; Mesa's software driver will do).
// Usage: recomparch_compositor_test   (exit code 0 when every check passes; "skipped" without a graphics
// driver that can do this)
#include "config.h"
#include "family/compositor.h"
#include "family/family_host.h"
#include "family/frame_shot.h"
#include "gx/video.h"
#include "input/hotkeys.h"
#include "notices.h"
#include "platform/image.h"
#include "platform/window.h"
#include "ui/overlay.h"

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include "platform/embed.h"
#include <d3d11_1.h>
#include <dxgi1_2.h>
#else
#include <dlfcn.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#endif

namespace fs = std::filesystem;

static int s_failed = 0, s_checks = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        s_checks++;                                                                   \
        if (!(cond)) { s_failed++; printf("FAILED line %d: %s\n", __LINE__, #cond); } \
    } while (0)

// ---------------------------------------------------------------- stand-ins for the rest of the program
static std::mutex s_lock;
static bool s_wanted = false, s_writeFails = false;
struct Saved
{
    fs::path file;
    uint32_t w = 0, h = 0;
    std::vector<uint32_t> rgba;
};
static std::vector<Saved> s_saved;
static std::vector<Notice> s_told;
static std::deque<Notice> s_notices;

Config g_config;
VideoConfig g_videoConfig;
uint32_t g_framesShown = 0;
VideoRect Video_LastPicture() { return {}; }
void Log_Write(int level, const std::string& text) { printf("  log %d: %s\n", level, text.c_str()); }
bool Tas_Active() { return false; }
bool Discovered_TakeNotice(std::string&) { return false; }
namespace gxstats
{
std::string Summary() { return "numbers of the GameCube/Wii renderer"; }
}
std::string Platform_UiFont() { return {}; }
uint64_t Platform_TickMs()
{
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
void SettingsUI_AddFallbackFonts() {}
void SettingsUI_ApplyStyle() {}
void UiBackend_Init(void*) {}
void UiBackend_NewFrame() {}

fs::path FamilyHost_GameFolder() { return "games/Test"; }
bool Hotkeys_TakeScreenshotIn(const fs::path& gameFolder, fs::path& out)
{
    std::lock_guard g(s_lock);
    if (!s_wanted) return false;
    s_wanted = false;
    out = gameFolder / "screenshots" / "TEST01.png";
    return true;
}
void Image_Init() {}
bool Image_SavePNG(const fs::path& file, uint32_t w, uint32_t h, const uint32_t* rgba)
{
    std::lock_guard g(s_lock);
    if (s_writeFails) return false;
    s_saved.push_back({ file, w, h, { rgba, rgba + (size_t)w * h } });
    return true;
}
void Notice_Post(NoticeKind kind, const std::string& title, const std::string& text)
{
    std::lock_guard g(s_lock);
    s_told.push_back({ kind, title, text });
    s_notices.push_back({ kind, title, text });
}
bool Notice_Take(Notice& out)
{
    std::lock_guard g(s_lock);
    if (s_notices.empty()) return false;
    out = s_notices.front();
    s_notices.pop_front();
    return true;
}

bool Window_Create(int, int, bool) { return true; }
void Window_ClientSize(int& w, int& h) { w = 640, h = 480; }
#ifdef _WIN32
void* Window_Handle() { return nullptr; }

static EmbedShared s_block;
static EmbedTexture s_textures[kEmbedBuffers];
static std::atomic<int> s_latest{ -1 };
static ID3D11Device* s_device = nullptr;   // the compositor's
static uint32_t s_textureW = 0, s_textureH = 0;
bool Embed_Active() { return true; }
EmbedShared* Embed_Block() { return &s_block; }
void Embed_Leave() {}
IDXGIAdapter* Embed_HubAdapter() { return nullptr; }
bool Embed_MakeTextures(ID3D11Device* device, uint32_t w, uint32_t h)
{
    s_device = device;
    for (EmbedTexture& t : s_textures)
    {
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = w, d.Height = h, d.MipLevels = d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        d.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        if (FAILED(device->CreateTexture2D(&d, nullptr, &t.tex)) ||
            FAILED(t.tex->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&t.mutex)))
            return false;
    }
    s_textureW = w, s_textureH = h;
    return true;
}
const EmbedTexture& Embed_Texture(int i) { return s_textures[i]; }
uint32_t Embed_TexturesWidth() { return s_textureW; }
uint32_t Embed_TexturesHeight() { return s_textureH; }
uint32_t Embed_TexturesGeneration() { return s_textureW ? 1 : 0; }
int Embed_NextTexture() { return s_latest == 0 ? 1 : 0; }
void Embed_Publish(int i, bool) { s_latest = i; }
#else
static void* s_vulkan = nullptr;
void* Window_Handle() { return &s_vulkan; }   // (the compositor and the overlay's stand-in only pass it on)
void* Window_VulkanGetInstanceProcAddr() { return s_vulkan ? dlsym(s_vulkan, "vkGetInstanceProcAddr") : nullptr; }
std::vector<const char*> Window_VulkanInstanceExtensions()
{
    return { VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME };
}
bool Window_VulkanCreateSurface(void* instance, uint64_t* surface)
{
    auto gipa = (PFN_vkGetInstanceProcAddr)Window_VulkanGetInstanceProcAddr();
    auto make = (PFN_vkCreateHeadlessSurfaceEXT)gipa((VkInstance)instance, "vkCreateHeadlessSurfaceEXT");
    VkHeadlessSurfaceCreateInfoEXT ci = { VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT };
    VkSurfaceKHR s = VK_NULL_HANDLE;
    if (!make || make((VkInstance)instance, &ci, nullptr, &s) != VK_SUCCESS) return false;
    *surface = (uint64_t)s;
    return true;
}
#endif

// ---------------------------------------------------------------- made-up frames
// Every pixel's colour says where it is; `n` turns the colours, so frames differ
static uint32_t Colour(uint32_t x, uint32_t y, uint32_t n) { return (x + n & 0xFF) | (y & 0xFF) << 8 | ((x >> 8) * 80 + (y >> 8) * 40 & 0xFF) << 16; }

static int PresentCpu(uint32_t w, uint32_t h, uint32_t n)
{
    // (rows longer than the picture and a fourth byte of rubbish, as the Xbox's have)
    const uint32_t pitch = w * 4 + 64;
    static std::vector<uint8_t> rows;
    rows.assign((size_t)pitch * h, 0xEE);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
        {
            const uint32_t c = Colour(x, y, n);
            uint8_t* p = &rows[(size_t)pitch * y + x * 4];
            p[0] = (uint8_t)(c >> 16), p[1] = (uint8_t)(c >> 8), p[2] = (uint8_t)c, p[3] = (uint8_t)(x * 7);
        }
    RaFrame f = {};
    f.struct_size = sizeof(f);
    f.kind = RA_FRAME_CPU_BGRA8;
    f.width = w, f.height = h, f.pixels = rows.data(), f.pitch = pitch;
    return Compositor_Present(&f);
}

// Hands frames over until `done` (false: not within 20 s)
static bool Play(const std::function<int(uint32_t)>& present, const std::function<bool()>& done)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    for (uint32_t n = 0; std::chrono::steady_clock::now() < end; n++)
    {
        if (present(n) != RA_OK) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (done()) return true;
    }
    return false;
}
static bool Shown(const std::function<int(uint32_t)>& present, int frames)
{
    const uint64_t from = Compositor_FramesShown();
    return Play(present, [&] { return Compositor_FramesShown() >= from + (uint64_t)frames; });
}

static size_t Count(std::vector<Saved>* last = nullptr)
{
    std::lock_guard g(s_lock);
    if (last) *last = s_saved;
    return s_saved.size();
}
static void Ask()
{
    std::lock_guard g(s_lock);
    s_wanted = true;
}

// The last saved picture is one of the frames, whole: its size and every colour (n from its first pixel)
static bool IsFrame(uint32_t w, uint32_t h, const std::function<uint32_t(uint32_t)>& seen = [](uint32_t c) { return c; })
{
    std::vector<Saved> all;
    if (!Count(&all) || all.back().w != w || all.back().h != h || all.back().rgba.size() != (size_t)w * h) return false;
    const std::vector<uint32_t>& p = all.back().rgba;
    for (uint32_t n = 0; n < 256; n++)
        if (p[0] == (seen(Colour(0, 0, n)) | 0xFF000000u))
        {
            for (uint32_t y = 0; y < h; y++)
                for (uint32_t x = 0; x < w; x++)
                    if (p[(size_t)y * w + x] != (seen(Colour(x, y, n)) | 0xFF000000u)) return false;
            return true;
        }
    return false;
}

#ifdef _WIN32
// How many pixels of the notice's border blue the picture shown last has near its top left corner
static int NoticePixels()
{
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11Texture2D* copy = nullptr;
    int n = -1;
    // (a second device: the first one's context is the drawing thread's)
    ID3D11Device* dev = nullptr;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) return n;
    ID3D11Device1* dev1 = nullptr;
    dev->QueryInterface(__uuidof(ID3D11Device1), (void**)&dev1);
    IDXGIResource1* res = nullptr;
    HANDLE h = nullptr;
    ID3D11Texture2D* tex = nullptr;
    IDXGIKeyedMutex* km = nullptr;
    s_textures[s_latest].tex->QueryInterface(__uuidof(IDXGIResource1), (void**)&res);
    if (dev1 && res && SUCCEEDED(res->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ, nullptr, &h)) &&
        SUCCEEDED(dev1->OpenSharedResource1(h, __uuidof(ID3D11Texture2D), (void**)&tex)) &&
        SUCCEEDED(tex->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&km)) && km->AcquireSync(0, 2000) == S_OK)
    {
        D3D11_TEXTURE2D_DESC d = {};
        tex->GetDesc(&d);
        d.Usage = D3D11_USAGE_STAGING, d.BindFlags = 0, d.MiscFlags = 0, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &copy)))
        {
            ctx->CopyResource(copy, tex);
            if (SUCCEEDED(ctx->Map(copy, 0, D3D11_MAP_READ, 0, &m)))
            {
                n = 0;
                for (uint32_t y = 0; y < d.Height / 2; y++)
                    for (uint32_t x = 0; x < d.Width; x++)
                    {
                        // (the overlay's blue, 0.35 0.6 1.0 at 0.9: no made-up frame has so much blue)
                        const uint8_t* p = (const uint8_t*)m.pData + (size_t)m.RowPitch * y + x * 4;
                        n += p[2] > 225 && p[1] > 120 && p[1] < 190 && p[0] < 130;
                    }
                ctx->Unmap(copy, 0);
            }
        }
        km->ReleaseSync(0);
    }
    if (h) CloseHandle(h);
    for (IUnknown* u : std::initializer_list<IUnknown*>{ km, tex, res, copy, dev1, ctx, dev })
        if (u) u->Release();
    return n;
}

// Frames in a Direct3D 11 texture of 10 bits a colour on another device (the Xbox 360's kind of picture)
struct GpuFrames
{
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11Texture2D* tex = nullptr;
    IDXGIKeyedMutex* km = nullptr;
    HANDLE handle = nullptr;
    uint32_t w, h;
    static uint32_t To10(uint32_t c) { return c * 1023 / 255; }

    GpuFrames(uint32_t w, uint32_t h) : w(w), h(h)
    {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) return;
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = w, d.Height = h, d.MipLevels = d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
        d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        d.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        IDXGIResource1* res = nullptr;
        if (FAILED(dev->CreateTexture2D(&d, nullptr, &tex))) return;
        tex->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&km);
        tex->QueryInterface(__uuidof(IDXGIResource1), (void**)&res);
        res->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &handle);
        res->Release();
    }
    int Present(uint32_t n)
    {
        std::vector<uint32_t> px((size_t)w * h);
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++)
            {
                const uint32_t c = Colour(x, y, n);
                px[(size_t)y * w + x] = To10(c & 0xFF) | To10(c >> 8 & 0xFF) << 10 | To10(c >> 16 & 0xFF) << 20;
            }
        if (!km || km->AcquireSync(0, 2000) != S_OK) return RA_ERR_FAILED;
        ctx->UpdateSubresource(tex, 0, nullptr, px.data(), w * 4, 0);
        ctx->Flush();
        km->ReleaseSync(0);
        RaFrame f = {};
        f.struct_size = sizeof(f);
        f.kind = RA_FRAME_D3D11_NT;
        f.width = w, f.height = h, f.pitch = 0;
        f.shared_handle = handle;
        return Compositor_Present(&f);
    }
};
#endif

static void Pixels()
{
    // the converter alone: each kind's bytes, a row length that isn't the width, too few bytes, no kind
    std::vector<uint32_t> out;
    const uint8_t bgra[] = { 3, 2, 1, 0, 6, 5, 4, 9, 0xEE, 0xEE, 0xEE, 0xEE, 30, 20, 10, 0, 60, 50, 40, 0 };
    CHECK(FrameShot_Rgba(bgra, sizeof(bgra), 12, 2, 2, FramePixels::Bgra8, out));
    CHECK((out == std::vector<uint32_t>{ 0xFF030201, 0xFF060504, 0xFF1E140A, 0xFF3C3228 }));
    CHECK(FrameShot_Rgba(bgra, sizeof(bgra), 12, 2, 2, FramePixels::Rgba8, out) && out[0] == 0xFF010203);
    CHECK(!FrameShot_Rgba(bgra, sizeof(bgra) - 1, 12, 2, 2, FramePixels::Bgra8, out));
    CHECK(!FrameShot_Rgba(bgra, sizeof(bgra), 7, 2, 2, FramePixels::Bgra8, out));
    CHECK(!FrameShot_Rgba(bgra, sizeof(bgra), 12, 2, 2, FramePixels::Unknown, out));
    const uint32_t ten[] = { 1023u, 1023u << 10, 1023u << 20 | 3u << 30, 512u | 256u << 10 | 1u << 20 };
    CHECK(FrameShot_Rgba((const uint8_t*)ten, sizeof(ten), 16, 4, 1, FramePixels::Rgb10A2, out));
    CHECK((out == std::vector<uint32_t>{ 0xFF0000FF, 0xFF00FF00, 0xFFFF0000, 0xFF004080 }));
}

int main()
{
    Pixels();
    g_config.vsync = false;
#ifndef _WIN32
    s_vulkan = dlopen("libvulkan.so.1", RTLD_NOW);
#else
    s_block.areaW = 640, s_block.areaH = 480;
#endif
    if (!Compositor_Start())
    {
        printf("%d checks, %d failed; the compositor's checks were skipped: no graphics driver here can do them\n", s_checks, s_failed);
        return s_failed != 0;
    }
    auto screen = [](uint32_t n) { return PresentCpu(640, 480, n); };
    // nobody asked: frames are shown, none is saved
    CHECK(Shown(screen, 5));
    CHECK(Overlay_Ready());
    CHECK(Count() == 0);
#ifdef _WIN32
    CHECK(NoticePixels() == 0);
#endif
    // one request: one picture, the frame as the game made it, and the player told where it is
    Ask();
    CHECK(Play(screen, [] { return Count() == 1; }));
    CHECK(IsFrame(640, 480));
    CHECK(Shown(screen, 5));
    CHECK(Count() == 1);
    CHECK(s_told.size() == 1 && s_told[0].title == "Screenshot saved" && fs::path(s_told[0].text) == fs::path("games/Test/screenshots/TEST01.png"));
#ifdef _WIN32
    CHECK(NoticePixels() > 200);   // (the notice's border, over the game's picture)
#endif
    // another size, while the notice is up: the notice isn't in the picture
    auto large = [](uint32_t n) { return PresentCpu(1280, 720, n); };
    CHECK(Shown(large, 3));
    Ask();
    CHECK(Play(large, [] { return Count() == 2; }));
    CHECK(IsFrame(1280, 720));
#ifdef _WIN32
    // the graphics card's own frames, 10 bits a colour
    GpuFrames gpu(800, 600);
    auto onGpu = [&](uint32_t n) { return gpu.Present(n); };
    CHECK(Shown(onGpu, 3));
    Ask();
    CHECK(Play(onGpu, [] { return Count() == 3; }));
    CHECK(IsFrame(800, 600));
#endif
    // the file can't be written: said, and the game goes on
    const size_t saved = Count();
    {
        std::lock_guard g(s_lock);
        s_writeFails = true;
        s_told.clear();
    }
    Ask();
    CHECK(Play(screen, [] { std::lock_guard g(s_lock); return !s_told.empty(); }));
    CHECK(!s_told.empty() && s_told[0].title == "Screenshot not saved" && s_told[0].kind == NoticeKind::Warning);
    CHECK(Count() == saved);
    CHECK(Shown(screen, 5));
    printf("%d checks, %d failed\n", s_checks, s_failed);
    fflush(stdout);
    std::_Exit(s_failed != 0);   // (the drawing thread never ends: as the program itself)
}
