// SPDX-License-Identifier: GPL-3.0-or-later
// Test runs on a PC somebody is using: RECOMP_TEST_WINDOW=1 opens this program's windows (the hub's,
// and a game's own when it has one) on the second monitor from the start and never gives them the
// keyboard focus, not even when clicked. With one monitor they open beside the desktop, where nobody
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
