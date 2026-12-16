// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>
#include "keys.h"

// Controller state in XInput's layout and ranges, whatever API the platform reads it from.
struct PadState
{
    uint16_t buttons = 0;       // PAD_* bits (input/gamepad.h), equal to XINPUT_GAMEPAD_* values
    int16_t lx = 0, ly = 0;     // left stick, -32768..32767, up is positive
    int16_t rx = 0, ry = 0;     // right stick, same convention
    uint8_t lt = 0, rt = 0;     // triggers, 0..255
};

// Stick dead zones as documented for XInput.
constexpr int16_t PAD_LEFT_THUMB_DEADZONE = 7849;
constexpr int16_t PAD_RIGHT_THUMB_DEADZONE = 8689;

// Reads the pad in player slot 0..3; false when the slot is empty.
bool Pad_Read(int index, PadState& out);
// Motor speeds 0..65535 for the low- and high-frequency motors.
void Pad_SetRumble(int index, uint16_t low, uint16_t high);
// True when the pad in that slot is a PlayStation one (the settings page then uses its button names).
bool Pad_PlayStation(int index);
// True while the key or mouse button (Windows virtual-key code) is held.
bool Key_Down(int vk);
