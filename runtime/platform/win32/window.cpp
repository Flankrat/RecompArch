// SPDX-License-Identifier: GPL-3.0-or-later
// The game's window on Windows, built on the bare Win32 API. Its messages are handled by a
// thread of its own, so the window keeps answering even while the game thread is busy; other
// threads ask it for changes by posting it our private WM_APP messages. Creating the Vulkan
// surface and the WGL (OpenGL) context for this window is done here as well.
#include "../window.h"
#include "../embed.h"
#include "app_info.h"
#include "game.h"
#include "../../config.h"
#include "../../cpu/game_dll.h"
#include "../../family/family_host.h"
#include "../../log.h"
#include "../platform.h"
#include "test_window.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <thread>
#include <windows.h>
// (Vulkan's types for the window's surface; its functions are loaded, none is linked)
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>


static HWND s_hwnd = nullptr;                    // the game window (made by the window thread)
static std::atomic<bool> s_resized{ false };   // set when the client area got a new size; Window_TakeResized reads and clears it
static bool s_coversMonitor = false;                // our own window covers its monitor (window thread only)
extern std::atomic<bool> g_pauseRequested;       // cpu/cpu.cpp: the game should pause (Pause on focus loss)
static bool s_openGL = false;   // GL renderer in use (Window_UseOpenGL, before the window exists): class gets CS_OWNDC
constexpr UINT WM_APP_COVER_MONITOR = WM_APP + 1;   // wParam: 1 on, 0 off, 2 toggle
constexpr UINT WM_APP_SIZE = WM_APP + 2;         // wParam: client width, lParam: client height
constexpr UINT WM_APP_DISPLAY = WM_APP + 3;      // posted by Window_ApplyDisplay: apply display settings on the window thread
constexpr UINT WM_APP_STANDALONE = WM_APP + 4;   // sent by Window_StandAlone (caller blocks until the window thread handles it)
constexpr UINT_PTR kCursorTimer = 1;

// Display > Mouse cursor (Config::mouseCursor), as Dolphin's "Show Mouse Cursor" (On Movement /
// Always / Never; its render widget hides it after 3 s still). Window thread only.
static ULONGLONG s_lastMove = 0;     // when the mouse last moved over the window
static POINT s_lastPos{ -1, -1 };
static bool s_cursorShown = false;   // the arrow is showing over the window

static bool CursorWanted()
{
    int mode = g_config.mouseCursor;
    return mode == 1 || (mode == 0 && GetTickCount64() - s_lastMove < 3000);
}

static void ShowCursorNow(bool show)
{
    SetCursor(show ? LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)) : nullptr);   // (32512: the arrow)
    s_cursorShown = show;
}

// the mouse is over the window's client area (not over a window in front of it)
static bool CursorOverClient(HWND hwnd)
{
    POINT pt;
    if (!GetCursorPos(&pt) || WindowFromPoint(pt) != hwnd) return false;
    ScreenToClient(hwnd, &pt);
    RECT rc;
    GetClientRect(hwnd, &rc);
    return PtInRect(&rc, pt) != FALSE;
}

// Keep window on top: our own window, or (inside the hub) the hub's
static void ApplyOnTop(HWND hwnd)
{
    bool on = g_config.keepOnTop;
    if (Embed_Active()) Platform_ParentSend(on ? "@@hub ontop 1" : "@@hub ontop 0");
    else SetWindowPos(hwnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

// SetFullscreen: when the window is our own, "on" drops the frame and stretches the window over
// the monitor it sits on, and "off" puts the frame back at the size and place it had before.
// When we run embedded in the hub, the hub owns the real window, so we only note the wanted
// state in g_config.fullscreen and pass the request on to the hub.
static RECT s_windowedRect{};   // where the framed window was before going fullscreen
static void SetFullscreen(HWND hwnd, bool on)
{
    if (Embed_Active())
    {
        g_config.fullscreen = on;
        Platform_ParentSend(on ? "@@hub fullscreen 1" : "@@hub fullscreen 0");
        return;
    }
    if (on == s_coversMonitor) return;   // (nothing to change)
    s_coversMonitor = on;
    if (on)
    {
        // remember the framed position, then cover the whole monitor the window is mostly on
        GetWindowRect(hwnd, &s_windowedRect);
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        const RECT& m = mi.rcMonitor;
        SetWindowLongW(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(hwnd, HWND_TOP, m.left, m.top, m.right - m.left, m.bottom - m.top, SWP_FRAMECHANGED | TestWindow_PosFlags());
    }
    else
    {
        // frame back on, at the remembered place and size, and brought to the top of the Z order
        const RECT& r = s_windowedRect;
        SetWindowLongW(hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowPos(hwnd, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | TestWindow_PosFlags());
    }
}

// Fullscreen on/off, on the window's thread (Window_ToggleFullscreen, Alt+Enter): inside the
// hub the hub's window goes (g_config.fullscreen is its state, kept in step by the hub), else
// this window, and g_config.fullscreen follows it
static void ToggleFullscreen(HWND hwnd)
{
    SetFullscreen(hwnd, Embed_Active() ? !g_config.fullscreen : !s_coversMonitor);
    if (!Embed_Active()) g_config.fullscreen = s_coversMonitor;
}

// The game window's messages (on the window thread)
static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    LRESULT done = 0;
    if (TestWindow_Message(hwnd, msg, wp, lp, done, [](DWORD idle) {
            LOG_WARN("test window: Windows activated the game's window ({} ms after the last key or mouse input), the focus goes back", idle);
        }))
        return done;
    switch (msg)
    {
    case WM_CLOSE:
        // The family writes what the game saved last, then the process ends outright
        // (Platform_Terminate: a normal exit would unload DLLs while other threads are still
        // running, which can hang or crash). Not on this thread: it goes on taking messages, which
        // a game in the middle of a frame may be waiting for.
        LOG_INFO("Game window closed by the user, exiting");
        FamilyHost_EndGame();
        return 0;
    case WM_SIZE:
        s_resized = true;   // (the renderer resizes its swap chain on its next frame)
        return 0;
    case WM_ACTIVATEAPP:
    {
        // (inside the hub the hidden window is never active: its focus flag decides, WM_TIMER)
        if (g_config.pauseOnFocusLoss && !Embed_Active())
            g_pauseRequested = wp == FALSE;   // (wParam FALSE: another program became active)
        break;   // (the default procedure still sees it)
    }
    case WM_SETCURSOR:
        // Windows sends this each time the mouse moves inside the window. Over the picture we
        // show either the arrow or no cursor at all, as Display > Mouse cursor says, because
        // the game draws a pointer of its own (the Wii Remote's).
        if (LOWORD(lp) == HTCLIENT)
        {
            POINT pt;
            if (HIWORD(lp) == WM_MOUSEMOVE && GetCursorPos(&pt) && (pt.x != s_lastPos.x || pt.y != s_lastPos.y))
            {
                // (Windows also sends a "move" when nothing moved, e.g. a window changing below
                // the mouse: only a real move shows the cursor)
                s_lastPos = pt;
                s_lastMove = GetTickCount64();
            }
            ShowCursorNow(CursorWanted());
            return TRUE;   // (we set the cursor ourselves)
        }
        break;   // (over the frame: Windows picks the cursor)
    case WM_TIMER:
        if (wp == kCursorTimer && Embed_Active())
        {
            // drawn through the hub (platform/embed.h): the hub has the keyboard focus and the
            // cursor; Display > Pause on focus loss follows its focus flag
            static bool was = true;
            bool now = Embed_Block()->focused != 0;
            if (now != was && g_config.pauseOnFocusLoss)
            // (the hub's window lost the focus: pause; got it back: go on)
            {
                g_pauseRequested = !now;
            }
            was = now;
            return 0;
        }
        // the mouse stood still for 3 s: hide the arrow (no message comes by itself for that)
        if (wp == kCursorTimer && s_cursorShown && !CursorWanted() && CursorOverClient(hwnd)) ShowCursorNow(false);
        return 0;
    case WM_APP_STANDALONE:
    {
        // made hidden for the hub (a tool window that is never shown): now a window of its own,
        // framed, at the size asked for, in the middle of the screen, and fullscreen if set
        extern int g_windowCreateW, g_windowCreateH;
        SetWindowLongW(hwnd, GWL_EXSTYLE, (LONG)TestWindow_ExStyle());
        SetWindowLongW(hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW);
        RECT r{ 0, 0, g_windowCreateW, g_windowCreateH };
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);   // (client size -> size with the frame)
        int w = r.right - r.left, h = r.bottom - r.top;
        int x = std::max(0, (GetSystemMetrics(SM_CXSCREEN) - w) / 2), y = std::max(0, (GetSystemMetrics(SM_CYSCREEN) - h) / 2);
        if (TestWindow_On()) TestWindow_Place(w, h, x, y);   // (a test run: the second monitor, no focus)
        SetWindowPos(hwnd, HWND_TOP, x, y, w, h, SWP_FRAMECHANGED | TestWindow_PosFlags());
        if (!g_hiddenRun)
        {
            if (TestWindow_On()) TestWindow_Show(hwnd);
            else ShowWindow(hwnd, SW_SHOW);
        }
        if (g_config.fullscreen) SetFullscreen(hwnd, true);
        ApplyOnTop(hwnd);
        s_resized = true;
        return 0;
    }
    case WM_APP_DISPLAY:
        ApplyOnTop(hwnd);
        if (CursorOverClient(hwnd)) ShowCursorNow(CursorWanted());
        return 0;
    case WM_APP_COVER_MONITOR:
        if (wp == 2) ToggleFullscreen(hwnd);   // (Window_ToggleFullscreen)
        else SetFullscreen(hwnd, wp != 0);
        return 0;
    case WM_APP_SIZE:
        // a new client size from the settings; only a framed window of our own takes it
        if (!s_coversMonitor && !Embed_Active())
        {
            RECT r{ 0, 0, (LONG)wp, (LONG)lp };
            AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
            SetWindowPos(hwnd, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
        }
        return 0;
    case WM_KEYDOWN:
        // (the rebindable hotkeys, by default F11 for fullscreen, are handled in input/hotkeys.cpp;
        // Alt+Enter cannot be rebound and is still caught here)
        if (wp == VK_RETURN && (GetKeyState(VK_MENU) & 0x8000))
        {
            ToggleFullscreen(hwnd);
        }
        else if (wp == VK_F9 && (GetKeyState(VK_CONTROL) & 0x8000))
        {
            // Ctrl+F9: log every draw and EFB copy of the next frame (capture.txt + BMPs)
            extern uint32_t g_framesPresented, g_captureFrame;
            g_captureFrame = g_framesPresented + 2;
        }
        break;
    case WM_SYSKEYDOWN:
        // With Alt held, Return arrives as a system key; hand it to WM_KEYDOWN above, which
        // checks for Alt+Return. (Returning 0 also keeps Windows from beeping.)
        if (wp == VK_RETURN)
        {
            WindowProc(hwnd, WM_KEYDOWN, wp, lp);
            return 0;
        }
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// What Window_Create gives the window thread
struct WindowThreadParams
{
    int width = 0, height = 0;      // client area asked for
    bool fullscreen = false;
    std::atomic<int> ready{ 0 };    // 0: still starting, 1: window made, -1: it could not be made
    DWORD error = 0;                // GetLastError on the window thread when it failed
};

// The window thread: makes the window, then handles its messages for as long as it exists
static void RunWindowMessageLoop(WindowThreadParams* p)
{
    // (OpenGL: a device context of its own that keeps its pixel format, as WGL wants)
    WNDCLASSW wc{};
    wc.style = s_openGL ? CS_OWNDC : 0;
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));   // (32512: IDC_ARROW, the standard arrow)
    // the game's own icon (made from its banner when its code was built, next to its
    // library; the program holds no game picture), else RecompArch's (resource 1,
    // data/icons/recomparch.rc), else the stock one
    std::filesystem::path icon = GameDll_IconPath(".ico");
    if (!icon.empty())
        wc.hIcon = (HICON)LoadImageW(nullptr, icon.c_str(), IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE);
    if (!wc.hIcon) wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = AppInfo::kNameW;
    RegisterClassW(&wc);   // (a failure shows up as CreateWindow failing below)
    // the window's outer size for the client size asked for
    RECT rect{ 0, 0, p->width, p->height };
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    // the game's title once a release is selected (it is before the game window opens)
    std::wstring title = AppInfo::kTitleW;
    if (const GameInfo* g = Game_Current())
    {
        std::string t = std::string(g->title) + " - Recompiled";
        title.assign(MultiByteToWideChar(CP_UTF8, 0, t.data(), (int)t.size(), nullptr, 0), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, t.data(), (int)t.size(), title.data(), (int)title.size());
    }
    if (Embed_Active())
    {
        // drawn through textures shared with the hub (platform/embed.h, gx/video_d3d11.cpp): a
        // window that is never shown, for this thread's messages and the overlay; the hub draws
        // the picture in its own window and tells us its size, focus and cursor
        s_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, AppInfo::kNameW, title.c_str(), WS_POPUP, 0, 0, p->width,
                                 p->height, nullptr, nullptr, wc.hInstance, nullptr);
        if (s_hwnd && p->fullscreen) SetFullscreen(s_hwnd, true);   // hidden window keeps its size; the request is forwarded to the hub's visible window
    }
    else
    {
        // (a test run, RECOMP_TEST_WINDOW: made hidden on the second monitor, then shown without the focus)
        const int w = rect.right - rect.left, h = rect.bottom - rect.top;
        int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
        if (TestWindow_On()) TestWindow_Place(w, h, x, y);
        // (a hidden run, config.h g_hiddenRun: never shown; the game still draws into it)
        s_hwnd = CreateWindowExW(TestWindow_ExStyle(), AppInfo::kNameW, title.c_str(),
                                 WS_OVERLAPPEDWINDOW | (g_hiddenRun || TestWindow_On() ? 0 : WS_VISIBLE), x, y, w, h, nullptr,
                                 nullptr, wc.hInstance, nullptr);
        if (s_hwnd && TestWindow_On() && !g_hiddenRun) TestWindow_Show(s_hwnd);
        if (s_hwnd && p->fullscreen) SetFullscreen(s_hwnd, true);
    }
    if (s_hwnd)
    {
        SetTimer(s_hwnd, kCursorTimer, 250, nullptr);   // (hides the cursor once the mouse stands still)
        ApplyOnTop(s_hwnd);
    }
    // tell Window_Create how it went (it waits for this)
    if (!s_hwnd) p->error = GetLastError();
    p->ready = s_hwnd ? 1 : -1;
    if (!s_hwnd) return;
    // the message loop; GetMessageW returns 0 for WM_QUIT and -1 on an error
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

int g_windowCreateW = 0, g_windowCreateH = 0;   // (the size asked for: Window_StandAlone)

bool Window_Create(int width, int height, bool fullscreen)
{
    g_windowCreateW = width;
    g_windowCreateH = height;
    // (static: the thread reads it after this function has returned)
    static WindowThreadParams params;
    params.width = width;
    params.height = height;
    params.fullscreen = fullscreen;
    params.ready = 0;
    std::thread(RunWindowMessageLoop, &params).detach();
    // wait until the window thread has made the window, or failed to
    while (params.ready.load() == 0) Sleep(1);
    if (params.ready.load() < 0)
    {
        LOG_ERROR("Could not create the game window (Windows error {})", params.error);
        return false;
    }
    return true;
}

void* Window_Handle() { return s_hwnd; }

// ---------------------------------------------------------------- Vulkan (gx/gfx_vulkan.cpp)
// The loader the GPU's driver installs (vulkan-1.dll), loaded once; on Windows it needs no
// window first, so the backend's probe asks here too. A surface for this window, as Dolphin's
// VulkanContext makes it (VK_KHR_win32_surface).
void* Window_VulkanGetInstanceProcAddr()
{
    static HMODULE lib = LoadLibraryW(L"vulkan-1.dll");
    return lib ? (void*)GetProcAddress(lib, "vkGetInstanceProcAddr") : nullptr;
}

int Window_SurfaceGeneration() { return 0; }   // (one window, one surface)
std::vector<const char*> Window_VulkanInstanceExtensions()
{
    return { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME };
}

bool Window_VulkanCreateSurface(void* instance, uint64_t* surface)
{
    auto gipa = (PFN_vkGetInstanceProcAddr)Window_VulkanGetInstanceProcAddr();
    auto create = gipa ? (PFN_vkCreateWin32SurfaceKHR)gipa((VkInstance)instance, "vkCreateWin32SurfaceKHR") : nullptr;
    if (!create)
    {
        LOG_ERROR("Vulkan: the driver has no vkCreateWin32SurfaceKHR");
        return false;
    }
    VkWin32SurfaceCreateInfoKHR ci{ VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR };
    ci.hinstance = GetModuleHandleW(nullptr);
    ci.hwnd = s_hwnd;
    VkSurfaceKHR s = VK_NULL_HANDLE;
    VkResult r = create((VkInstance)instance, &ci, nullptr, &s);
    if (r != VK_SUCCESS)
    {
        LOG_ERROR("Vulkan: cannot make a surface for the window ({})", (int)r);
        return false;
    }
    *surface = (uint64_t)s;
    return true;
}

// ---------------------------------------------------------------- OpenGL (gx/gfx_opengl.cpp)
// WGL, as Dolphin's GLContextWGL: a pixel format on the window's own device context (CS_OWNDC),
// a plain context first only to get wglCreateContextAttribsARB, then the 4.5 core context made
// with it. Its constants (WGL_ARB_create_context, WGL_ARB_create_context_profile) are written
// out here: wglext.h isn't part of the Windows SDK.
namespace
{
constexpr int WGL_CONTEXT_MAJOR_VERSION_ARB = 0x2091, WGL_CONTEXT_MINOR_VERSION_ARB = 0x2092,
              WGL_CONTEXT_FLAGS_ARB = 0x2094, WGL_CONTEXT_PROFILE_MASK_ARB = 0x9126,
              WGL_CONTEXT_CORE_PROFILE_BIT_ARB = 0x0001;
using CreateContextAttribs = HGLRC(WINAPI*)(HDC, HGLRC, const int*);
using SwapIntervalEXT = BOOL(WINAPI*)(int);
HDC s_dc = nullptr;                 // the game window's device context (CS_OWNDC: always the same)
SwapIntervalEXT s_swapInterval = nullptr;

// A 32-bit RGBA, double-buffered pixel format without depth or stencil (the backend draws into
// textures of its own and only blits the picture to the window)
bool SetPixelFormatFor(HDC dc)
{
    PIXELFORMATDESCRIPTOR pfd{ sizeof(pfd), 1 };
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cAlphaBits = 8;
    pfd.iLayerType = PFD_MAIN_PLANE;
    int format = ChoosePixelFormat(dc, &pfd);
    if (!format) return false;
    if (GetPixelFormat(dc) == format) return true;   // (set already: a window's format is set once)
    return SetPixelFormat(dc, format, &pfd) != FALSE;
}

// A 4.5 core context for dc (its pixel format set), current on this thread afterwards (nullptr:
// none). The plain context made on the way is gone again.
HGLRC CreateCoreContext(HDC dc)
{
    HGLRC legacy = wglCreateContext(dc);
    if (!legacy || !wglMakeCurrent(dc, legacy))
    {
        if (legacy) wglDeleteContext(legacy);
        return nullptr;
    }
    auto create = (CreateContextAttribs)(void*)wglGetProcAddress("wglCreateContextAttribsARB");
    if (!s_swapInterval) s_swapInterval = (SwapIntervalEXT)(void*)wglGetProcAddress("wglSwapIntervalEXT");
    const int attribs[] = { WGL_CONTEXT_MAJOR_VERSION_ARB, 4, WGL_CONTEXT_MINOR_VERSION_ARB, 5,
                            WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB, 0 };
    HGLRC core = create ? create(dc, nullptr, attribs) : nullptr;
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(legacy);
    if (core && !wglMakeCurrent(dc, core))
    {
        wglDeleteContext(core);
        core = nullptr;
    }
    return core;
}
}   // namespace

void Window_UseOpenGL() { s_openGL = true; }

void* Window_GLCreateContext()
{
    s_dc = GetDC(s_hwnd);
    if (!s_dc || !SetPixelFormatFor(s_dc))
    {
        LOG_ERROR("OpenGL: no pixel format for the window ({})", GetLastError());
        return nullptr;
    }
    HGLRC c = CreateCoreContext(s_dc);
    if (!c) LOG_ERROR("OpenGL: cannot make a 4.5 core context ({})", GetLastError());
    return c;
}

bool Window_GLMakeCurrent(void* context)
{
    // (nullptr: none current on this thread any more, as SDL_GL_MakeCurrent with no context)
    if (wglMakeCurrent(context ? s_dc : nullptr, (HGLRC)context)) return true;
    LOG_ERROR("OpenGL: wglMakeCurrent failed ({})", GetLastError());
    return false;
}

void* Window_GLGetProcAddress(const char* name)
{
    // wglGetProcAddress has what came after OpenGL 1.1; 1.1's own functions are opengl32.dll's
    // exports (some drivers answer 1, 2, 3 or -1 for those instead of nullptr)
    void* p = (void*)wglGetProcAddress(name);
    if (p == nullptr || p == (void*)1 || p == (void*)2 || p == (void*)3 || p == (void*)-1)
    {
        static HMODULE gl = LoadLibraryW(L"opengl32.dll");
        p = gl ? (void*)GetProcAddress(gl, name) : nullptr;
    }
    return p;
}

void Window_GLSwap() { SwapBuffers(s_dc); }
void Window_GLSetSwapInterval(int interval)
{
    if (s_swapInterval) s_swapInterval(interval);
}

// A shared context's surface: WGL has no context without one, so each gets a 1x1 pbuffer, as
// Dolphin's GLContextWGL::CreateSharedContext and CreatePBuffer (WGL_ARB_pixel_format and
// WGL_ARB_pbuffer; constants written out as above). Not a hidden window: that would belong to the
// thread that made it, which doesn't pump messages, and a window that doesn't answer holds up
// other programs' broadcasts.
namespace
{
constexpr int WGL_DRAW_TO_PBUFFER_ARB = 0x202D, WGL_SUPPORT_OPENGL_ARB = 0x2010, WGL_ACCELERATION_ARB = 0x2003,
              WGL_FULL_ACCELERATION_ARB = 0x2027, WGL_COLOR_BITS_ARB = 0x2014, WGL_ALPHA_BITS_ARB = 0x201B;
DECLARE_HANDLE(HPBUFFER_);
using ChoosePixelFormatARB = BOOL(WINAPI*)(HDC, const int*, const FLOAT*, UINT, int*, UINT*);
using CreatePbufferARB = HPBUFFER_(WINAPI*)(HDC, int, int, int, const int*);
using GetPbufferDCARB = HDC(WINAPI*)(HPBUFFER_);
using ReleasePbufferDCARB = int(WINAPI*)(HPBUFFER_, HDC);
using DestroyPbufferARB = BOOL(WINAPI*)(HPBUFFER_);
struct SharedGL
{
    HPBUFFER_ pbuffer;
    HDC dc;
    HGLRC context;
};
}   // namespace

void* Window_GLCreateSharedContext()
{
    HGLRC main = wglGetCurrentContext();
    if (!main || !s_dc) return nullptr;
    // (the main context is current here, so wglGetProcAddress answers)
    auto choose = (ChoosePixelFormatARB)(void*)wglGetProcAddress("wglChoosePixelFormatARB");
    auto createPbuffer = (CreatePbufferARB)(void*)wglGetProcAddress("wglCreatePbufferARB");
    auto getDc = (GetPbufferDCARB)(void*)wglGetProcAddress("wglGetPbufferDCARB");
    auto releaseDc = (ReleasePbufferDCARB)(void*)wglGetProcAddress("wglReleasePbufferDCARB");
    auto destroy = (DestroyPbufferARB)(void*)wglGetProcAddress("wglDestroyPbufferARB");
    auto create = (CreateContextAttribs)(void*)wglGetProcAddress("wglCreateContextAttribsARB");
    if (!choose || !createPbuffer || !getDc || !releaseDc || !destroy || !create)
    {
        LOG_WARN("OpenGL: no WGL_ARB_pbuffer: shaders are compiled on the drawing thread");
        return nullptr;
    }
    const int formatAttribs[] = { WGL_DRAW_TO_PBUFFER_ARB, 1, WGL_SUPPORT_OPENGL_ARB, 1, WGL_ACCELERATION_ARB, WGL_FULL_ACCELERATION_ARB,
                                  WGL_COLOR_BITS_ARB, 24, WGL_ALPHA_BITS_ARB, 8, 0 };
    int format = 0;
    UINT formats = 0;
    if (!choose(s_dc, formatAttribs, nullptr, 1, &format, &formats) || formats == 0) return nullptr;
    const int pbufferAttribs[] = { 0 };
    HPBUFFER_ pbuffer = createPbuffer(s_dc, format, 1, 1, pbufferAttribs);
    if (!pbuffer) return nullptr;
    HDC dc = getDc(pbuffer);
    const int attribs[] = { WGL_CONTEXT_MAJOR_VERSION_ARB, 4, WGL_CONTEXT_MINOR_VERSION_ARB, 5,
                            WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB, 0 };
    // (sharing with main: the programs a worker links are names the main context can use)
    HGLRC c = dc ? create(dc, main, attribs) : nullptr;
    if (!c)
    {
        LOG_WARN("OpenGL: no shared context for compiling shaders ({})", GetLastError());
        if (dc) releaseDc(pbuffer, dc);
        destroy(pbuffer);
        return nullptr;
    }
    return new SharedGL{ pbuffer, dc, c };
}

bool Window_GLMakeSharedCurrent(void* shared)
{
    auto* s = (SharedGL*)shared;
    if (s && wglMakeCurrent(s->dc, s->context)) return true;
    LOG_WARN("OpenGL: a shader worker's context can't be made current ({})", GetLastError());
    return false;
}

GLProbe Window_GLProbe()
{
    GLProbe r;
    // a hidden window of its own class (CS_OWNDC), its context, and the old current one back
    static const wchar_t* kClass = L"RecompArchGLProbe";
    static bool registered = [] {
        WNDCLASSW wc{};
        wc.style = CS_OWNDC;
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kClass;
        return RegisterClassW(&wc) != 0;
    }();
    if (!registered) return r;
    HWND w = CreateWindowW(kClass, L"OpenGL check", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!w) return r;
    HDC oldDc = wglGetCurrentDC();
    HGLRC oldContext = wglGetCurrentContext();
    HDC dc = GetDC(w);
    if (dc && SetPixelFormatFor(dc))
        if (HGLRC c = CreateCoreContext(dc))
        {
            r.context = true;
            using GetString = const unsigned char*(WINAPI*)(unsigned);
            using GetStringi = const unsigned char*(WINAPI*)(unsigned, unsigned);
            using GetIntegerv = void(WINAPI*)(unsigned, int*);
            auto getString = (GetString)Window_GLGetProcAddress("glGetString");
            auto getStringi = (GetStringi)Window_GLGetProcAddress("glGetStringi");
            auto getIntegerv = (GetIntegerv)Window_GLGetProcAddress("glGetIntegerv");
            if (getString && getIntegerv)
            {
                const unsigned GL_RENDERER_ = 0x1F01, GL_MAJOR_VERSION_ = 0x821B, GL_MINOR_VERSION_ = 0x821C,
                               GL_NUM_EXTENSIONS_ = 0x821D, GL_EXTENSIONS_ = 0x1F03;
                if (const unsigned char* name = getString(GL_RENDERER_)) r.renderer = (const char*)name;
                getIntegerv(GL_MAJOR_VERSION_, &r.major);
                getIntegerv(GL_MINOR_VERSION_, &r.minor);
                r.spirv = r.major > 4 || (r.major == 4 && r.minor >= 6);
                int n = 0;
                getIntegerv(GL_NUM_EXTENSIONS_, &n);
                for (int i = 0; i < n && !r.spirv && getStringi; i++)
                    if (const unsigned char* e = getStringi(GL_EXTENSIONS_, (unsigned)i); e && !strcmp((const char*)e, "GL_ARB_gl_spirv"))
                        r.spirv = true;
            }
            wglMakeCurrent(oldDc, oldContext);
            wglDeleteContext(c);
        }
    if (dc) ReleaseDC(w, dc);
    DestroyWindow(w);
    return r;
}

void Window_ClientSize(int& width, int& height)
{
    if (EmbedShared* b = Embed_Block())
    {
        // the game area in the hub's window: the shared textures' size
        width = std::max<int>(1, (int)b->areaW.load());
        height = std::max<int>(1, (int)b->areaH.load());
        return;
    }
    // our own window: its client area
    RECT rc{};
    GetClientRect(s_hwnd, &rc);
    width = rc.right - rc.left;
    height = rc.bottom - rc.top;
}

bool Window_TakeResized()
{
    if (EmbedShared* b = Embed_Block())
    {
        // (the hub resized its game area since the last call)
        static uint32_t lastW = 0, lastH = 0;
        uint32_t w = b->areaW, h = b->areaH;
        bool changed = w != lastW || h != lastH;
        lastW = w;
        lastH = h;
        return changed;
    }
    return s_resized.exchange(false);   // (WM_SIZE sets it)
}

// The changes below are done by the window thread: these only post it a message
void Window_SetFullscreen(bool on)
{
    if (s_hwnd) PostMessageW(s_hwnd, WM_APP_COVER_MONITOR, on ? 1 : 0, 0);
}

void Window_ToggleFullscreen()
{
    if (s_hwnd) PostMessageW(s_hwnd, WM_APP_COVER_MONITOR, 2, 0);
}

void Window_SetSize(int width, int height)
{
    if (s_hwnd) PostMessageW(s_hwnd, WM_APP_SIZE, (WPARAM)width, (LPARAM)height);
}

void Window_ApplyDisplay() { if (s_hwnd) PostMessageW(s_hwnd, WM_APP_DISPLAY, 0, 0); }
// (sent, not posted: the window is a normal one when this returns, so the swap chain or
// context made next is for the window as it is shown)
void Window_StandAlone() { if (s_hwnd) SendMessageW(s_hwnd, WM_APP_STANDALONE, 0, 0); }

bool Window_Focused()
{
    if (EmbedShared* b = Embed_Block()) return b->focused != 0;   // (the hub decides: its window and game area)
    return GetForegroundWindow() == s_hwnd;
}

bool Window_Cursor(int& x, int& y)
{
    // inside the hub: where the hub last saw the cursor (screen pixels)
    if (EmbedShared* b = Embed_Block())
    {
        x = b->cursorX;
        y = b->cursorY;
        return true;
    }
    // our own window: the cursor's screen position
    POINT pt;
    if (!GetCursorPos(&pt)) return false;
    x = pt.x;
    y = pt.y;
    return true;
}

bool Window_CursorInClient(int x, int y, float& u, float& v)
{
    if (EmbedShared* b = Embed_Block())
    {
        // (where the hub saw it over the game area; x, y are what Window_Cursor gave)
        if (!b->cursorIn) return false;
        u = b->cursorU;
        v = b->cursorV;
        // (the first few, in the log: the hub's cursor reaches the Wii Remote pointer)
        static int logged = 0;
        if (logged < 4)
        {
            logged++;
            LOG_INFO("embed: pointer from the hub's cursor at {:.2f}, {:.2f}", u, v);
        }
        return true;
    }
    // our own window: the screen point in client coordinates, as a share of the client area
    POINT pt{ x, y };
    RECT rc{};
    if (!ScreenToClient(s_hwnd, &pt) || !GetClientRect(s_hwnd, &rc)) return false;
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0 || !PtInRect(&rc, pt)) return false;
    u = (float)pt.x / (float)w;
    v = (float)pt.y / (float)h;
    return true;
}
