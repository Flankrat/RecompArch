// SPDX-License-Identifier: GPL-3.0-or-later
// Test runs on a PC somebody is using: RECOMP_TEST_WINDOW=1 opens this program's windows (the hub's,
// and a game's own when it has one) on the second monitor from the start and never gives them the
// keyboard focus, not even when clicked; should Windows give it to one all the same, the window hands
// it back (TestWindow_Message). With one monitor they open beside the desktop, where nobody
// sees them (they still draw: a minimized window has no size and shows nothing to test). Not set, as
// for every player: nothing changes.
//
// It has to be done here: a script that moves the window afterwards comes too late, the window has
// been shown and has taken the focus by then.
#pragma once
#include <windows.h>

#include <cstdlib>
#include <cstring>

inline bool TestWindow_On()
{
    static const bool on = [] {
        const char* v = std::getenv("RECOMP_TEST_WINDOW");
        return v && *v && std::strcmp(v, "0") != 0;
    }();
    return on;
}

// The extended style that keeps a window from being activated (0 for players)
inline DWORD TestWindow_ExStyle() { return TestWindow_On() ? WS_EX_NOACTIVATE | WS_EX_APPWINDOW : 0; }

// What SetWindowPos calls that show or raise a window add (0 for players)
inline UINT TestWindow_PosFlags() { return TestWindow_On() ? SWP_NOACTIVATE : 0; }

// Where a w x h window goes: the second monitor's work area, a step further for each of several runs at
// once; beside the desktop when there is only one monitor
inline void TestWindow_Place(int w, int h, int& x, int& y)
{
    struct Found { bool any = false; RECT work{}; } second;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
        MONITORINFO mi{ sizeof(mi) };
        if (!GetMonitorInfoW(m, &mi) || (mi.dwFlags & MONITORINFOF_PRIMARY)) return TRUE;   // (look further)
        auto* f = reinterpret_cast<Found*>(p);
        f->any = true;
        f->work = mi.rcWork;
        return FALSE;
    }, (LPARAM)&second);
    if (!second.any)
    {
        x = GetSystemMetrics(SM_XVIRTUALSCREEN) - w - 200;
        y = GetSystemMetrics(SM_YVIRTUALSCREEN);
        return;
    }
    const int step = (int)(GetCurrentProcessId() / 4 % 8) * 40;
    const int roomX = (int)(second.work.right - second.work.left) - w, roomY = (int)(second.work.bottom - second.work.top) - h;
    x = second.work.left + (roomX > 0 ? step % (roomX + 1) : 0);
    y = second.work.top + (roomY > 0 ? step % (roomY + 1) : 0);
}

// Shows the window where it is, without activating it. (Not ShowWindow: its first call in a program can be
// overridden by how the program was started, and "minimized" from most launchers activates.)
inline void TestWindow_Show(HWND hwnd)
{
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

// The window to hand the focus to: the one that lost it when Windows says which (it does only within one
// thread), else the next one below `hwnd` that a person can use, which is the one used last. Test windows
// (WS_EX_NOACTIVATE) are passed over: two of them would hand it to each other for ever.
inline HWND TestWindow_Before(HWND hwnd, HWND lost)
{
    const auto usable = [&](HWND w) {
        return w && w != hwnd && IsWindowVisible(w) && !IsIconic(w) && IsWindowEnabled(w) && !(GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_NOACTIVATE);
    };
    if (usable(lost)) return lost;
    for (HWND w = GetWindow(hwnd, GW_HWNDNEXT); w; w = GetWindow(w, GW_HWNDNEXT))
        if (usable(w)) return w;
    return GetShellWindow();   // (nothing else is open: the desktop)
}

// WS_EX_NOACTIVATE only keeps a click inside the window from activating it. The taskbar button, Alt+Tab and
// other programs still can. A window procedure asks this first: true = done, return `result`. When the
// window is activated, `activated` is called with the milliseconds since the last key or mouse input (few:
// a person did it) and the focus goes back. Players: always false.
template <class F> bool TestWindow_Message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT& result, F&& activated)
{
    if (!TestWindow_On()) return false;
    static const UINT s_giveBack = RegisterWindowMessageW(L"RecompArchTestWindowGiveBack");
    if (msg == WM_MOUSEACTIVATE)
    {
        result = MA_NOACTIVATE;
        return true;
    }
    if (msg == WM_ACTIVATE && LOWORD(wp) != WA_INACTIVE)
    {
        LASTINPUTINFO input{ sizeof(input) };
        activated(GetLastInputInfo(&input) ? GetTickCount() - input.dwTime : 0);
        PostMessageW(hwnd, s_giveBack, 0, lp);   // (not from here: Windows is in the middle of activating it)
    }
    if (msg != s_giveBack || !s_giveBack) return false;
    if (GetActiveWindow() == hwnd)
    {
        const HWND to = TestWindow_Before(hwnd, (HWND)lp);
        SetForegroundWindow(to);
        // (Windows may refuse that to a program that isn't in the foreground itself. Between windows of one thread it needs no leave;
        // for another program's window this does nothing)
        if (GetActiveWindow() == hwnd) SetActiveWindow(to);
    }
    result = 0;
    return true;
}
