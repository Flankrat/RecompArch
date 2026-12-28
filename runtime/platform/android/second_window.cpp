// SPDX-License-Identifier: GPL-3.0-or-later
// A phone has one screen and one window (second_window.h): one of a console's screens is shown at a time there, and
// the player changes over (family/screens_host.h ScreensHost_Swap).
#include "../second_window.h"

int SecondWindow_Monitors() { return 1; }
bool SecondWindow_Open(const std::string&, uint32_t, uint32_t, bool) { return false; }
void SecondWindow_Close() {}
bool SecondWindow_Closed() { return false; }
void SecondWindow_Show(const uint8_t*, uint32_t, uint32_t) {}
bool SecondWindow_Pressed(float&, float&) { return false; }
