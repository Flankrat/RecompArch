// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// GameCube controller status as the game's PAD library returns it (PADRead), built from the
// host gamepad. Kept free of the rest of the runtime so tools/pad_test can test it.
#include "gamepad.h"

#include <cstdint>

// PADStatus field offsets (12 bytes per channel, big-endian halfword at 0)
enum : uint32_t
{
    PADST_BUTTON = 0, PADST_STICK_X = 2, PADST_STICK_Y = 3, PADST_SUBSTICK_X = 4, PADST_SUBSTICK_Y = 5,
    PADST_TRIGGER_L = 6, PADST_TRIGGER_R = 7, PADST_ANALOG_A = 8, PADST_ANALOG_B = 9, PADST_ERR = 10,
    PADST_SIZE = 12,
};

// PADStatus.button bits
enum : uint16_t
{
    GCPAD_LEFT = 0x0001, GCPAD_RIGHT = 0x0002, GCPAD_DOWN = 0x0004, GCPAD_UP = 0x0008,
    GCPAD_Z = 0x0010, GCPAD_R = 0x0020, GCPAD_L = 0x0040,
    GCPAD_A = 0x0100, GCPAD_B = 0x0200, GCPAD_X = 0x0400, GCPAD_Y = 0x0800, GCPAD_START = 0x1000,
};

// PADStatus.err values
enum : int8_t
{
    GCPAD_ERR_NONE = 0, GCPAD_ERR_NO_CONTROLLER = -1, GCPAD_ERR_NOT_READY = -2, GCPAD_ERR_TRANSFER = -3,
};

// Writes one channel's PADStatus (out: 12 bytes, as in guest memory) for a host gamepad.
// Not connected: all zero with err = GCPAD_ERR_NO_CONTROLLER, as the SDK reports an empty port.
// Mapping (like Dolphin's default for an Xbox-style pad): A/B/X/Y by name, Start, RB = Z,
// left stick = control stick, right stick = C-stick, triggers = analog L/R (digital L/R
// past 90%), D-pad = D-pad.
void PadStatus_Fill(const GamepadState& pad, bool connected, uint8_t out[PADST_SIZE]);
