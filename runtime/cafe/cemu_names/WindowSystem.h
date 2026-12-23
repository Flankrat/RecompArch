// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Pictures leave through cafe_screen.h: there is no window here. Each screen's picture has its own size.
namespace WindowSystem
{
void GetWindowPhysSize(int& width, int& height);
void GetPadWindowPhysSize(int& width, int& height);
inline bool IsPadWindowOpen() { return true; }
inline void UpdateWindowTitles(bool, bool, double) {}
}
