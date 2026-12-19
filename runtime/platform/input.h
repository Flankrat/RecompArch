// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include "keys.h"

// A controller snapshot in XInput's terms (fields and ranges), whichever system interface read it.
// Member order matters: some code fills it positionally.
struct PadState
{
    uint16_t buttons{0};   // PAD_* bits (input/gamepad.h), the same values XInput uses
    int16_t lx{0};         // left stick, full signed 16-bit range, up is positive
    int16_t ly{0};
    int16_t rx{0};         // right stick, same convention
    int16_t ry{0};
    uint8_t lt{0};         // triggers, 0..255
    uint8_t rt{0};
};

// Keyboard and mouse: whether the key or mouse button with this Windows virtual-key code is down.
bool Key_Down(int virtualKey);

// -- Controllers, ports 0..3 --
// Motor speeds 0..65535: the low-frequency motor first, then the high-frequency one.
void Pad_SetRumble(int port, uint16_t lowMotor, uint16_t highMotor);
// Fills the snapshot for that port; false when nothing is plugged in there.
bool Pad_Read(int port, PadState& snapshot);
// Whether the controller in that port is a PlayStation model.
bool Pad_PlayStation(int port);

// Stick dead zones, XInput's published figures
constexpr int16_t PAD_RIGHT_THUMB_DEADZONE = 8689;
constexpr int16_t PAD_LEFT_THUMB_DEADZONE = 7849;
