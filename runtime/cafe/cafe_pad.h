// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Wii U GamePad as a game reads it (the console's vpad library): buttons, sticks, the touch screen,
// and how it lies in the hand.
#include "cafe_base.h"

namespace cafe
{
// The buttons, as vpad numbers them
enum PadButton : uint32
{
    kPadSync = 0x0001, kPadHome = 0x0002, kPadMinus = 0x0004, kPadPlus = 0x0008, kPadR = 0x0010, kPadL = 0x0020, kPadZR = 0x0040, kPadZL = 0x0080,
    kPadDown = 0x0100, kPadUp = 0x0200, kPadRight = 0x0400, kPadLeft = 0x0800, kPadY = 0x1000, kPadX = 0x2000, kPadB = 0x4000, kPadA = 0x8000,
    kPadStickR = 0x00020000, kPadStickL = 0x00040000,
};
struct PadState
{
    uint32 buttons = 0;
    float leftX = 0, leftY = 0, rightX = 0, rightY = 0;    // -1..1, up is positive
    bool touched = false;
    float touchX = 0, touchY = 0;                          // the GamePad's picture, 0..1 from the upper left
};
// What the player does now. From any thread of the PC.
void SetPad(const PadState& state);
// Whether the GamePad's motor runs at this moment of the PC's time (a game gives it up to a second of on and off, 120 a second)
bool MotorRuns();
// What the game is told when it looks: that, and what was pressed or touched since it last looked, even if it is let go again
// already (a game that is slow on this PC looks seldom, and would not see a short press at all). Told once.
PadState TakePad();
void ForgetPad();          // nothing was pressed (a game starts, or goes on after a pause)
}

namespace vpad { void Initialize(); }
