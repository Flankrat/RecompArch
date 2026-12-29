// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_second_window_test: the window for a console's second screen (runtime/platform/second_window.h), without
// a game: it is opened with made-up pictures, what it shows is read back, it is pressed and closed. Nobody at the PC notices:
// on Windows it is made next to invisible and lets clicks through, takes no focus and is there for a moment; on Linux
// SDL's dummy display is used.
// Usage: recomparch_second_window_test   (exit code 0 when every check passes)
#include "config.h"
#include "log.h"
#include "platform/embed.h"
#include "platform/second_window.h"
#include "platform/ui.h"
#include "platform/window.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>

#include "platform/win32/test_window.h"
#else
#include "platform/linux/sdl.h"
bool SecondWindow_HandleEvent(const SDL_Event& e);
#endif

static int s_failed = 0, s_checks = 0, s_warnings = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        s_checks++;                                                                   \
        if (!(cond)) { s_failed++; printf("FAILED line %d: %s\n", __LINE__, #cond); } \
    } while (0)

// ---------------------------------------------------------------- stand-ins for the rest of the program
Config g_config;
bool g_hiddenRun = false;
void Log_Write(int level, const std::string& text) { s_warnings += level >= 2; printf("log %d: %s\n", level, text.c_str()); fflush(stdout); }
void* Window_Handle() { return nullptr; }
#ifdef _WIN32
bool Embed_Active() { return false; }
EmbedShared* Embed_Block() { return nullptr; }
#else
void Sdl_SetAppIcon(SDL_Window*) {}
#endif

static void Wait(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
// Waits up to two seconds for it
static bool Comes(const std::function<bool()>& what)
{
    for (int i = 0; i < 200; i++, Wait(10))
        if (what()) return true;
    return what();
}

// The left half blue, the right half red, its lower half green
static std::vector<uint8_t> Picture(uint32_t w, uint32_t h)
{
    std::vector<uint8_t> p((size_t)w * h * 4);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) p[((size_t)y * w + x) * 4 + (x < w / 2 ? 0 : y > h / 2 ? 1 : 2)] = 250;
    return p;
}

struct Seen
{
    int w = 0, h = 0;
    std::vector<uint8_t> pixels;             // blue, green, red, unused
    // which of the three colours lies at a place, 0..1 across the window; -1: black, -2: another
    int At(float x, float y) const
    {
        if (!w || !h) return -2;
        const uint8_t* p = &pixels[((size_t)(y * (h - 1)) * w + (size_t)(x * (w - 1))) * 4];
        int found = -1;
        for (int c = 0; c < 3; c++)
            if (p[c] > 200) found = found == -1 ? c : -2;
            else if (p[c] > 40) return -2;
        return found;
    }
};

#ifdef _WIN32
static HWND s_window = nullptr;
static bool Find()
{
    s_window = FindWindowW(L"RecompArchSecondScreen", nullptr);
    DWORD process = 0;
    if (s_window) GetWindowThreadProcessId(s_window, &process);
    return s_window && process == GetCurrentProcessId();
}
// Windows only draws what lies on the desktop: there, but next to invisible, and clicks go through it
static void PutWhereItIsDrawn(int w, int h)
{
    SetWindowLongW(s_window, GWL_EXSTYLE, GetWindowLongW(s_window, GWL_EXSTYLE) | WS_EX_LAYERED | WS_EX_TRANSPARENT);
    SetLayeredWindowAttributes(s_window, 0, 1, LWA_ALPHA);
    RECT r{ 0, 0, w, h };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    SetWindowPos(s_window, HWND_TOPMOST, 40, 40, r.right - r.left, r.bottom - r.top, SWP_NOACTIVATE);
}
static Seen Look()
{
    Seen s;
    RECT r{};
    GetClientRect(s_window, &r);
    s.w = r.right, s.h = r.bottom;
    if (!s.w || !s.h) return s;
    HDC screen = GetDC(s_window), memory = CreateCompatibleDC(screen);
    BITMAPINFO info{};
    info.bmiHeader = { sizeof(BITMAPINFOHEADER), s.w, -s.h, 1, 32, BI_RGB };
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(memory, bitmap);
    PrintWindow(s_window, memory, 3);        // (its client area, also what the graphics card drew)
    GdiFlush();
    s.pixels.assign((uint8_t*)bits, (uint8_t*)bits + (size_t)s.w * s.h * 4);
    SelectObject(memory, old);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(s_window, screen);
    return s;
}
static void Mouse(int what, int x, int y) { PostMessageW(s_window, what == 0 ? WM_LBUTTONDOWN : what == 1 ? WM_MOUSEMOVE : WM_LBUTTONUP, what < 2, MAKELPARAM(x, y)); }
static void PlayerCloses() { PostMessageW(s_window, WM_CLOSE, 0, 0); }
#else
static SDL_Window* s_window = nullptr;
template <class F> static void OnMain(F f) { SDL_RunOnMainThread([](void* p) { (*(F*)p)(); }, &f, true); }
static bool Find()
{
    OnMain([] {
        int count = 0;
        SDL_Window** all = SDL_GetWindows(&count);
        s_window = count == 1 ? all[0] : nullptr;
        SDL_free(all);
    });
    return s_window != nullptr;
}
static void PutWhereItIsDrawn(int w, int h) { OnMain([=] { SDL_SetWindowSize(s_window, w, h); }); }
static Seen Look()
{
    Seen s;
    OnMain([&] {
        SDL_Surface* read = SDL_RenderReadPixels(SDL_GetRenderer(s_window), nullptr);
        SDL_Surface* mine = read ? SDL_ConvertSurface(read, SDL_PIXELFORMAT_XRGB8888) : nullptr;
        if (mine)
        {
            s.w = mine->w, s.h = mine->h;
            for (int y = 0; y < mine->h; y++) s.pixels.insert(s.pixels.end(), (uint8_t*)mine->pixels + y * mine->pitch, (uint8_t*)mine->pixels + y * mine->pitch + mine->w * 4);
        }
        SDL_DestroySurface(mine);
        SDL_DestroySurface(read);
    });
    return s;
}
static void Mouse(int what, int x, int y)
{
    SDL_Event e{};
    if (what == 1)
    {
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.windowID = SDL_GetWindowID(s_window);
        e.motion.x = (float)x, e.motion.y = (float)y;
    }
    else
    {
        e.type = what == 0 ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.windowID = SDL_GetWindowID(s_window);
        e.button.button = SDL_BUTTON_LEFT;
        e.button.x = (float)x, e.button.y = (float)y;
    }
    SDL_PushEvent(&e);
}
static void PlayerCloses()
{
    SDL_Event e{};
    e.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    e.window.windowID = SDL_GetWindowID(s_window);
    SDL_PushEvent(&e);
}
#endif

static void Checks()
{
    float x = 0, y = 0;
    CHECK(SecondWindow_Monitors() >= 1);
    CHECK(!SecondWindow_Open("none", 0, 45, false));
    const std::vector<uint8_t> picture = Picture(80, 45);
    SecondWindow_Show(picture.data(), 80, 45);               // (no window: nothing happens)
    CHECK(!SecondWindow_Pressed(x, y));

    CHECK(SecondWindow_Open("GamePad", 854, 480, false));
    CHECK(SecondWindow_Open("GamePad", 854, 480, false));    // (it is there already)
    if (!Find()) { CHECK(!"the window was found"); return; }
    PutWhereItIsDrawn(400, 225);
    Seen seen;
    const auto shows = [&](const std::function<bool()>& right) {
        return Comes([&] {
            SecondWindow_Show(picture.data(), 80, 45);
            Wait(30);
            seen = Look();
            return right();
        });
    };
    CHECK(shows([&] { return seen.At(0.1f, 0.1f) == 0 && seen.At(0.1f, 0.9f) == 0 && seen.At(0.9f, 0.1f) == 2 && seen.At(0.9f, 0.9f) == 1; }));
    printf("window %d x %d: corners %d %d %d %d\n", seen.w, seen.h, seen.At(0.1f, 0.1f), seen.At(0.9f, 0.1f), seen.At(0.1f, 0.9f), seen.At(0.9f, 0.9f));

    // twice as wide as the picture's shape: black at both sides, and presses count from the picture
    PutWhereItIsDrawn(800, 225);
    CHECK(shows([&] { return seen.At(0.05f, 0.5f) == -1 && seen.At(0.95f, 0.5f) == -1 && seen.At(0.4f, 0.5f) == 0 && seen.At(0.6f, 0.2f) == 2; }));
    CHECK(!SecondWindow_Pressed(x, y));
    Mouse(0, 100, 100);                                      // (beside the picture)
    Wait(100);
    CHECK(!SecondWindow_Pressed(x, y));
    Mouse(2, 100, 100);
    Mouse(0, 400, 112);
    CHECK(Comes([&] { return SecondWindow_Pressed(x, y); }) && x > 0.49f && x < 0.51f && y > 0.49f && y < 0.51f);
    Mouse(1, 790, 112);                                      // (slid off: held at the edge)
    CHECK(Comes([&] { return SecondWindow_Pressed(x, y) && x == 1.0f; }) && y > 0.49f && y < 0.51f);
    Mouse(2, 790, 112);
    CHECK(Comes([&] { return !SecondWindow_Pressed(x, y); }));

    CHECK(!SecondWindow_Closed());
    PlayerCloses();
    CHECK(Comes([] { return SecondWindow_Closed(); }));
    SecondWindow_Show(picture.data(), 80, 45);
    SecondWindow_Close();
    CHECK(SecondWindow_Open("GamePad", 854, 480, false) && !SecondWindow_Closed());      // (the player chose two windows again)
    CHECK(Find());
    SecondWindow_Close();
    CHECK(Comes([] { return !Find(); }) && !SecondWindow_Closed());
    CHECK(s_warnings == 0);
}

#ifdef _WIN32
// A test run's windows hand the focus back (platform/win32/test_window.h). On a desktop of its own that nobody sees, so that
// nothing here can take it from the person at the PC. Windows has no foreground window on such a desktop and refuses to
// activate another thread's window there: all windows here belong to one thread, and what is looked at is which of
// them is the active one. (Between two programs it isn't tried here.)
static int s_activated = 0;
static LRESULT CALLBACK Quiet(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    LRESULT done = 0;
    if (TestWindow_Message(w, m, wp, lp, done, [](DWORD) { s_activated++; })) return done;
    return DefWindowProcW(w, m, wp, lp);
}

static void FocusChecks(HDESK desk)
{
    CHECK(SetThreadDesktop(desk));
    const auto make = [](const wchar_t* name, WNDPROC proc, DWORD style, int show) {
        WNDCLASSW c{};
        c.lpfnWndProc = proc;
        c.hInstance = GetModuleHandleW(nullptr);
        c.lpszClassName = name;
        RegisterClassW(&c);
        HWND w = CreateWindowExW(style, name, name, WS_OVERLAPPEDWINDOW, 0, 0, 200, 100, nullptr, nullptr, c.hInstance, nullptr);
        CHECK(w != nullptr);
        if (show >= 0) ShowWindow(w, show);
        else TestWindow_Show(w);
        return w;
    };
    const auto pump = [] {
        for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
    };
    // (each new one lies above the ones before it)
    const HWND ordinary = make(L"focus_ordinary", DefWindowProcW, 0, SW_SHOW);
    const HWND minimized = make(L"focus_minimized", DefWindowProcW, 0, SW_SHOWMINNOACTIVE);
    const HWND other = make(L"focus_quiet", Quiet, TestWindow_ExStyle(), -1);          // (a second test run's)
    const HWND quiet = make(L"focus_quiet", Quiet, TestWindow_ExStyle(), -1);
    // what Windows itself does here, with two windows that have none of our code: whether SetForegroundWindow is allowed differs
    // from one computer to the next (said in the log; the checks below have to pass either way)
    {
        const HWND plain = make(L"focus_plain", DefWindowProcW, 0, SW_SHOW);
        SetActiveWindow(plain);
        const BOOL allowed = SetForegroundWindow(ordinary);
        pump();
        printf("SetForegroundWindow between two plain windows: %s, the focus %s\n", allowed ? "allowed" : "refused",
               GetActiveWindow() == ordinary ? "went back" : "did not go back");
        DestroyWindow(plain);
    }
    SetActiveWindow(ordinary);
    pump();
    CHECK(GetActiveWindow() == ordinary && s_activated == 0);                           // (shown without being activated)
    CHECK(SendMessageW(quiet, WM_MOUSEACTIVATE, (WPARAM)quiet, MAKELPARAM(HTCAPTION, WM_LBUTTONDOWN)) == MA_NOACTIVATE);
    for (int i = 1; i <= 3; i++)
    {
        SetActiveWindow(quiet);
        CHECK(s_activated == i);
        pump();
        CHECK(GetActiveWindow() == ordinary && s_activated == i);
    }
    // whom it goes to when Windows doesn't say who had it: not a minimized one, not a test run's
    SetWindowPos(quiet, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    CHECK(TestWindow_Before(quiet, nullptr) == ordinary);
    CHECK(TestWindow_Before(quiet, minimized) == ordinary && TestWindow_Before(quiet, other) == ordinary);
    for (HWND w : { quiet, other, minimized, ordinary }) DestroyWindow(w);
}

// A test run's progress window (platform/win32/progress_dialog.cpp): on the second monitor, never active, and its Cancel button works.
// On the same hidden desktop
static void ProgressChecks(HDESK desk)
{
    CHECK(SetThreadDesktop(desk));
    const HWND ordinary = CreateWindowExW(0, L"STATIC", L"ordinary", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 200, 100, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetActiveWindow(ordinary);
    const auto pump = [] {
        for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
    };
    {
        ProgressDialog progress("Made up", "Looking...", "C:\\a folder\\" + std::string(200, 'x') + "\\the end");
        pump();
        struct Seen { HWND ordinary, window = nullptr; int count = 0; } seen{ ordinary };
        EnumDesktopWindows(desk, [](HWND w, LPARAM p) -> BOOL {
            auto* s = reinterpret_cast<Seen*>(p);
            wchar_t title[64] = {};
            GetWindowTextW(w, title, 63);
            if (w != s->ordinary && IsWindowVisible(w) && title[0]) s->window = w, s->count++;
            return TRUE;
        }, (LPARAM)&seen);
        CHECK(seen.count == 1);
        const HMONITOR on = MonitorFromWindow(seen.window, MONITOR_DEFAULTTONULL);   // (none: beside the desktop, with one monitor)
        CHECK(on != MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY) && (on != nullptr) == (GetSystemMetrics(SM_CMONITORS) > 1));
        CHECK((GetWindowLongW(seen.window, GWL_EXSTYLE) & WS_EX_NOACTIVATE) && GetActiveWindow() == ordinary);
        CHECK(!progress.Update(1, 2) && !progress.Update(5, 0));
        SendMessageW(GetDlgItem(seen.window, IDCANCEL), BM_CLICK, 0, 0);
        pump();
        CHECK(progress.Update(1, 2) && GetActiveWindow() == ordinary);
    }
    {
        ProgressDialog again("Made up", "", "");
        CHECK(!again.Update(0, 1));
        SendMessageW(FindWindowW(L"RecompArchTestProgress", nullptr), WM_CLOSE, 0, 0);
        CHECK(again.Update(0, 1));
    }
    pump();
    CHECK(!FindWindowW(L"RecompArchTestProgress", nullptr));
    DestroyWindow(ordinary);
}
#endif

int main()
{
#ifdef _WIN32
    _putenv_s("RECOMP_TEST_WINDOW", "1");
    Checks();
    HDESK desk = CreateDesktopW(L"recomparch_focus_test", nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    CHECK(desk != nullptr);
    if (desk) std::thread(FocusChecks, desk).join();
    if (desk) std::thread(ProgressChecks, desk).join();
    if (desk) CloseDesktop(desk);
#else
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
    if (!SDL_Init(SDL_INIT_VIDEO)) { printf("SDL: %s\n", SDL_GetError()); return 1; }
    std::atomic<bool> over{ false };
    std::thread checks([&] { Checks(); over = true; });
    for (SDL_Event e; !over;)
        if (SDL_WaitEventTimeout(&e, 20)) SecondWindow_HandleEvent(e);
    checks.join();
    SDL_Quit();
#endif
    printf("recomparch_second_window_test: %d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
