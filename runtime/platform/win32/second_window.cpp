// SPDX-License-Identifier: GPL-3.0-or-later
// The second window on Windows (second_window.h). A thread of its own makes it and draws in it: a new
// picture is a message to that thread, so it is also drawn while the player drags or sizes the window.
#include "../second_window.h"
#include "../embed.h"
#include "../window.h"
#include "../../config.h"
#include "../../log.h"
#include "test_window.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#include <windows.h>
#include <windowsx.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dxgi1_2.h>

namespace
{
constexpr wchar_t kClass[] = L"RecompArchSecondScreen";
constexpr UINT WM_APP_PICTURE = WM_APP + 1, WM_APP_LEAVE = WM_APP + 2;

std::atomic<HWND> s_window{ nullptr };
std::atomic<bool> s_closed{ false };        // by the player
std::atomic<bool> s_asked{ false };         // a WM_APP_PICTURE is on its way
std::atomic<uint64_t> s_press{ 0 };         // bit 63: pressed; below, x and y in 1/65536ths of the picture

std::mutex s_lock;                          // the newest picture
std::vector<uint8_t> s_newest;
uint32_t s_newestW = 0, s_newestH = 0;

// ---- the window's thread only
std::vector<uint8_t> s_drawn;
uint32_t s_drawnW = 0, s_drawnH = 0;
ID2D1Factory1* s_factory = nullptr;
IDXGISwapChain1* s_chain = nullptr;
ID2D1DeviceContext* s_drawing = nullptr;
ID2D1Bitmap1* s_screen = nullptr;             // the swap chain's next picture
ID2D1Bitmap* s_bitmap = nullptr;              // the newest picture handed over
bool s_covers = false;
RECT s_framed{};                            // where it was before it covered its monitor

template <class T> void Free(T*& p) { if (p) p->Release(), p = nullptr; }

// Where the picture lies in the window: the largest place of its shape, in the middle
D2D1_RECT_F PicturePlace(HWND window)
{
    RECT c{};
    GetClientRect(window, &c);
    const float w = (float)c.right, h = (float)c.bottom;
    if (w <= 0 || h <= 0 || !s_drawnW || !s_drawnH) return {};
    const float scale = std::min(w / s_drawnW, h / s_drawnH), pw = s_drawnW * scale, ph = s_drawnH * scale;
    return { (w - pw) / 2, (h - ph) / 2, (w + pw) / 2, (h + ph) / 2 };
}

void Trouble(const char* what, HRESULT hr)
{
    static int said = 0;
    if (said++ < 3) LOG_WARN("screens: the second window can't {} (0x{:08x})", what, (uint32_t)hr);
}

void LetGo()
{
    Free(s_bitmap);
    Free(s_screen);
    Free(s_drawing);
    Free(s_chain);
}
bool Works(const char* what, HRESULT hr)
{
    if (SUCCEEDED(hr)) return true;
    static int said = 0;
    if (said++ < 3) LOG_WARN("screens: the second window can't {} (0x{:08x})", what, (uint32_t)hr);
    LetGo();                                 // (all is made again with the next picture: the graphics card's driver may have been restarted)
    return false;
}
// The swap chain and what draws into it. (Not Direct2D's own window target: that one can take a window for covered,
// and then never shows anything in it: recomparch_second_window_test)
bool Prepare(HWND window, UINT w, UINT h)
{
    if (s_chain) return true;
    ID3D11Device* device = nullptr;
    IDXGIDevice* dxgi = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory2* factory = nullptr;
    ID2D1Device* drawer = nullptr;
    HRESULT hr = E_FAIL;
    for (const D3D_DRIVER_TYPE type : { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP })
        if (hr = D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr); SUCCEEDED(hr)) break;
    if (SUCCEEDED(hr)) hr = device->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgi);
    if (SUCCEEDED(hr)) hr = dxgi->GetAdapter(&adapter);
    if (SUCCEEDED(hr)) hr = adapter->GetParent(__uuidof(IDXGIFactory2), (void**)&factory);
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = w, d.Height = h;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    d.Scaling = DXGI_SCALING_STRETCH;
    if (SUCCEEDED(hr)) hr = factory->CreateSwapChainForHwnd(device, window, &d, nullptr, nullptr, &s_chain);
    if (SUCCEEDED(hr)) factory->MakeWindowAssociation(window, DXGI_MWA_NO_WINDOW_CHANGES);
    if (SUCCEEDED(hr)) hr = s_factory->CreateDevice(dxgi, &drawer);
    if (SUCCEEDED(hr)) hr = drawer->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &s_drawing);
    Free(drawer);
    Free(factory);
    Free(adapter);
    Free(dxgi);
    Free(device);
    return Works("be drawn in", hr);
}

void Draw(HWND window)
{
    RECT c{};
    GetClientRect(window, &c);
    const UINT w = (UINT)c.right, h = (UINT)c.bottom;
    if (!w || !h || !Prepare(window, w, h)) return;          // (0: minimized)
    DXGI_SWAP_CHAIN_DESC1 now{};
    s_chain->GetDesc1(&now);
    if (now.Width != w || now.Height != h)
    {
        s_drawing->SetTarget(nullptr);
        Free(s_screen);
        if (!Works("take a new size", s_chain->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0))) return;
    }
    if (!s_screen)
    {
        IDXGISurface* surface = nullptr;
        HRESULT hr = s_chain->GetBuffer(0, __uuidof(IDXGISurface), (void**)&surface);
        D2D1_BITMAP_PROPERTIES1 p{ { DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE }, 96, 96, D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, nullptr };
        if (SUCCEEDED(hr)) hr = s_drawing->CreateBitmapFromDxgiSurface(surface, &p, &s_screen);
        Free(surface);
        if (!Works("be drawn in", hr)) return;
        s_drawing->SetTarget(s_screen);
    }
    if (s_bitmap)
        if (const D2D1_SIZE_U b = s_bitmap->GetPixelSize(); b.width != s_drawnW || b.height != s_drawnH) Free(s_bitmap);
    if (!s_bitmap && s_drawnW &&
        !Works("make its picture", s_drawing->CreateBitmap({ s_drawnW, s_drawnH }, nullptr, 0, { { DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE }, 96, 96 }, &s_bitmap)))
        return;
    s_drawing->BeginDraw();
    const D2D1_COLOR_F black = { 0, 0, 0, 1 };
    s_drawing->Clear(&black);
    if (s_bitmap && SUCCEEDED(s_bitmap->CopyFromMemory(nullptr, s_drawn.data(), s_drawnW * 4)))
    {
        const D2D1_RECT_F place = PicturePlace(window);
        s_drawing->DrawBitmap(s_bitmap, &place, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, nullptr);
    }
    if (Works("draw", s_drawing->EndDraw())) Works("show its picture", s_chain->Present(0, 0));
}

// starts: only a press on the picture begins one; what follows is held at its edge
void Press(HWND window, LPARAM where, bool starts)
{
    const D2D1_RECT_F p = PicturePlace(window);
    if (p.right <= p.left || p.bottom <= p.top) return;
    const float x = (GET_X_LPARAM(where) - p.left + 0.5f) / (p.right - p.left), y = (GET_Y_LPARAM(where) - p.top + 0.5f) / (p.bottom - p.top);
    if (starts && (x < 0 || y < 0 || x > 1 || y > 1)) return;
    const auto part = [](float v) { return (uint64_t)(std::clamp(v, 0.0f, 1.0f) * 65536.0f); };
    s_press = 1ull << 63 | part(x) << 32 | part(y);
}

// The monitor the game is seen on: that of the hub's window when it draws there, else of its own
HMONITOR GamesMonitor()
{
    HWND game = Embed_Active() ? (HWND)(uintptr_t)Embed_Block()->hubWindow.load() : (HWND)Window_Handle();
    return game ? MonitorFromWindow(game, MONITOR_DEFAULTTOPRIMARY) : MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
}
struct Search { HMONITOR not_; HMONITOR found; };
BOOL CALLBACK Look(HMONITOR monitor, HDC, LPRECT, LPARAM p)
{
    auto* s = (Search*)p;
    if (monitor == s->not_) return TRUE;
    s->found = monitor;
    return FALSE;
}

void Cover(HWND window, bool on)
{
    if (on == s_covers) return;
    s_covers = on;
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &mi);
    if (on) GetWindowRect(window, &s_framed);
    const RECT& r = on ? mi.rcMonitor : s_framed;
    const LONG visible = GetWindowLongW(window, GWL_STYLE) & WS_VISIBLE;
    SetWindowLongW(window, GWL_STYLE, (on ? WS_POPUP : WS_OVERLAPPEDWINDOW) | visible);
    SetWindowPos(window, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_NOACTIVATE);
}

LRESULT CALLBACK Messages(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    switch (message)
    {
    case WM_APP_PICTURE:
        s_asked = false;
        {
            std::lock_guard g(s_lock);
            if (!s_newestW) return 0;
            std::swap(s_drawn, s_newest);
            s_drawnW = std::exchange(s_newestW, 0);
            s_drawnH = s_newestH;
        }
        Draw(window);
        return 0;
    case WM_PAINT:
        ValidateRect(window, nullptr);
        Draw(window);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEACTIVATE:
        // (pressed: brought in front of what covers it, without the focus)
        SetWindowPos(window, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return MA_NOACTIVATE;
    case WM_LBUTTONDOWN:
        Press(window, lp, true);
        if (s_press) SetCapture(window);
        return 0;
    case WM_MOUSEMOVE:
        if (s_press) Press(window, lp, false);
        return 0;
    case WM_LBUTTONUP:
        if (GetCapture() == window) ReleaseCapture();
        s_press = 0;
        return 0;
    case WM_CAPTURECHANGED: s_press = 0; return 0;
    case WM_RBUTTONUP: Cover(window, !s_covers); return 0;
    case WM_CLOSE:
        s_closed = true;
        LOG_INFO("screens: the second window was closed: both screens go into the game's own");
        DestroyWindow(window);
        return 0;
    case WM_APP_LEAVE: DestroyWindow(window); return 0;
    case WM_DESTROY:
        s_press = 0;
        LetGo();
        s_window = nullptr;                  // (last: from here on the next window may be opened, on a thread of its own, with the same variables)
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
}

struct Wanted
{
    std::wstring title;
    uint32_t width, height;
    bool cover;
    std::atomic<int> ready{ 0 };             // 1: made; -1: not
};

void Run(Wanted* wanted)
{
    if (!s_factory && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &s_factory))) { wanted->ready = -1; return; }
    WNDCLASSW wc{};
    wc.lpfnWndProc = Messages;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));      // (data/icons/recomparch.rc)
    wc.lpszClassName = kClass;
    RegisterClassW(&wc);

    Search search{ GamesMonitor(), nullptr };
    EnumDisplayMonitors(nullptr, nullptr, Look, (LPARAM)&search);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(search.found ? search.found : search.not_, &mi);
    const RECT& work = mi.rcWork;
    // two thirds of the monitor, in the picture's shape
    const float scale = std::min((work.right - work.left) / 1.5f / wanted->width, (work.bottom - work.top) / 1.5f / wanted->height);
    RECT r{ 0, 0, (LONG)(wanted->width * scale), (LONG)(wanted->height * scale) };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    const int w = r.right - r.left, h = r.bottom - r.top;
    int x = work.left + (work.right - work.left - w) / 2, y = work.top + (work.bottom - work.top - h) / 2;
    if (TestWindow_On()) TestWindow_Place(w, h, x, y);
    // (never active, but on the taskbar as any window)
    HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_APPWINDOW, kClass, wanted->title.c_str(), WS_OVERLAPPEDWINDOW, x, y, w, h, nullptr, nullptr,
                                  wc.hInstance, nullptr);
    if (!window)
    {
        LOG_WARN("screens: the second window can't be made (Windows error {})", GetLastError());
        wanted->ready = -1;
        return;
    }
    s_covers = false;
    if (wanted->cover && !TestWindow_On()) Cover(window, true);
    // (a hidden run, config.h g_hiddenRun: never shown)
    if (!g_hiddenRun) SetWindowPos(window, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    s_window = window;
    wanted->ready = 1;                       // (`wanted` is gone after this)
    for (MSG m; GetMessageW(&m, nullptr, 0, 0) > 0;)
    {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}
}  // namespace

int SecondWindow_Monitors() { return GetSystemMetrics(SM_CMONITORS); }

bool SecondWindow_Open(const std::string& title, uint32_t width, uint32_t height, bool cover)
{
    if (s_window) return true;
    if (!width || !height) return false;
    s_closed = false;
    s_asked = false;
    Wanted wanted;
    wanted.width = width, wanted.height = height, wanted.cover = cover;
    wanted.title.assign(MultiByteToWideChar(CP_UTF8, 0, title.data(), (int)title.size(), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, title.data(), (int)title.size(), wanted.title.data(), (int)wanted.title.size());
    std::thread(Run, &wanted).detach();
    while (!wanted.ready) Sleep(1);
    return wanted.ready > 0;
}

void SecondWindow_Close()
{
    HWND window = s_window;
    if (!window) return;
    PostMessageW(window, WM_APP_LEAVE, 0, 0);
    for (int i = 0; i < 500 && s_window; i++) Sleep(1);
}

bool SecondWindow_Closed() { return s_closed; }

void SecondWindow_Show(const uint8_t* bgra, uint32_t width, uint32_t height)
{
    HWND window = s_window;
    if (!window || !width || !height) return;
    {
        std::lock_guard g(s_lock);
        s_newest.assign(bgra, bgra + (size_t)width * height * 4);
        s_newestW = width, s_newestH = height;
    }
    if (!s_asked.exchange(true) && !PostMessageW(window, WM_APP_PICTURE, 0, 0)) s_asked = false;
}

bool SecondWindow_Pressed(float& x, float& y)
{
    const uint64_t press = s_press;
    if (!press) return false;
    x = (float)(press >> 32 & 0x1FFFF) / 65536.0f;
    y = (float)(press & 0x1FFFF) / 65536.0f;
    return true;
}
