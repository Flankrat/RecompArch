// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The pictures a Wii U program shows: the television's and the GamePad's. Whoever makes them (OSScreen now,
// the graphics later) hands them in here; whoever shows or keeps them takes them from here.
#include <vector>

#include "cafe_base.h"

namespace cafe
{
enum class Screen { Television, GamePad };
struct Picture
{
    uint32 width = 0, height = 0;
    uint64 number = 0;               // counts up; 0: none yet
    std::vector<uint8> pixels;       // red, green, blue, alpha; the top row first
};
void ShowPicture(Screen screen, uint32 width, uint32 height, uint32 pitch, const uint8* pixels);
// Takes the newest picture if it is newer than `into`.
bool TakePicture(Screen screen, Picture& into);
bool WaitForPicture(Screen screen, Picture& into, int milliseconds);   // the same, but waits for one
void ForgetPictures();
// Both pictures as one: the television's, and the GamePad's at its lower right, kPadShare of its width. Where the GamePad's lies:
struct PadPlace { uint32 x = 0, y = 0, width = 0, height = 0, allWidth = 0, allHeight = 0; };
PadPlace PlaceOfPad(const Picture& television);
// (blue, green, red, 255 for each pixel, as the host takes them; `into` keeps its memory from one picture to the next)
PadPlace DrawBoth(const Picture& television, const Picture& pad, std::vector<uint8>& into);
}
