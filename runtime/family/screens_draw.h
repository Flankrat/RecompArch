// SPDX-License-Identifier: GPL-3.0-or-later
// A console's screens drawn into one picture (screens_host.h uses it when they don't get a window each), and the
// ways a player can have them ("display" in a console's settings, also for one game). Only arithmetic and
// pixels: no window, no graphics card, so recomparch_family_test checks all of it.
#pragma once
#include "family/screens.h"

#include <cstdint>
#include <string>
#include <vector>

enum class ScreensMode
{
    Automatic,       // two windows where there are two monitors, else Beside; a phone: MainOnly
    Windows,         // the second screen in a window of its own
    Beside,          // the main one at its full size, the second smaller at its lower right
    Corner,          // the second in a corner of the main one
    Stacked,         // one above the other
    SideBySide,
    MainOnly,
    SecondOnly,
};
// A setting's text ("auto", "windows", "beside", "corner", "stacked", "side", "tv", "gamepad"); any other: Automatic
ScreensMode Screens_ModeOf(const std::string& text);
// What Automatic is here
ScreensMode Screens_Resolve(ScreensMode mode, bool phone, bool hidden, int monitors);

struct ScreenPicture
{
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> pixels;       // blue, green, red, unused; the top row first
};
struct ScreensPlan
{
    uint32_t width = 0, height = 0;    // the picture they are drawn into; 0: nothing to show
    std::vector<ScreenRect> rects;     // where each lies in it; w = 0: not shown
    ScreenOptions options;             // for Screens_Hit
};
// How the screens lie in one picture for a window of this shape (0: not known). The main one keeps its pixels one to
// one, where the picture doesn't get too large by it. swapped: the first two change places.
ScreensPlan Screens_Plan(ScreensMode mode, bool swapped, const std::vector<ScreenDesc>& screens, const std::vector<ScreenPicture>& pictures,
                         int windowW, int windowH);
// Draws them (black where none lies); `into` keeps its memory from one picture to the next
void Screens_Draw(const ScreensPlan& plan, const std::vector<ScreenPicture>& pictures, std::vector<uint8_t>& into);
