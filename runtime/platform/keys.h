// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Keys and mouse buttons are identified by Windows virtual-key codes everywhere.
#ifdef _WIN32
#include <windows.h>
#else
// The same numbers Windows gives these keys, as plain int constants (case labels work).
enum : int
{
    // pointer buttons
    VK_LBUTTON = 0x01, VK_MBUTTON = 0x04, VK_RBUTTON = 0x02,
    VK_XBUTTON1 = 0x05, VK_XBUTTON2 = 0x06,

    // typing and editing
    VK_SPACE = 0x20, VK_RETURN = 0x0D, VK_TAB = 0x09, VK_BACK = 0x08,
    VK_DELETE = 0x2E, VK_INSERT = 0x2D, VK_ESCAPE = 0x1B,

    // moving around
    VK_UP = 0x26, VK_DOWN = 0x28, VK_LEFT = 0x25, VK_RIGHT = 0x27,
    VK_HOME = 0x24, VK_END = 0x23, VK_PRIOR = 0x21, VK_NEXT = 0x22,

    // modifiers, left and right side
    VK_LSHIFT = 0xA0, VK_RSHIFT = 0xA1,
    VK_LMENU = 0xA4, VK_RMENU = 0xA5,
    VK_LCONTROL = 0xA2, VK_RCONTROL = 0xA3,

    // function row
    VK_F1 = 0x70, VK_F2 = 0x71, VK_F3 = 0x72, VK_F4 = 0x73, VK_F5 = 0x74, VK_F6 = 0x75,
    VK_F7 = 0x76, VK_F8 = 0x77, VK_F9 = 0x78, VK_F10 = 0x79, VK_F11 = 0x7A, VK_F12 = 0x7B,

    // number pad digits
    VK_NUMPAD0 = 0x60, VK_NUMPAD1 = 0x61, VK_NUMPAD2 = 0x62, VK_NUMPAD3 = 0x63, VK_NUMPAD4 = 0x64,
    VK_NUMPAD5 = 0x65, VK_NUMPAD6 = 0x66, VK_NUMPAD7 = 0x67, VK_NUMPAD8 = 0x68, VK_NUMPAD9 = 0x69,
};
#endif
