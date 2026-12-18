// SPDX-License-Identifier: GPL-2.0-or-later
// The Classic Controller, as Dolphin's "Classic" extension of an emulated Wii Remote: which
// extension a remote has (Wii Remote mapping window: Extension), the Classic Controller's
// controls and mapping (mapping.h), and what it does each moment. A remote whose Classic
// Controller has no mapping of its own plays it from its PC controller as the built-in
// controls do (motion.cpp): positionally, Nintendo's way (the right face button is a).
#pragma once

#include <cstdint>

struct ControllerKind;
struct GamepadState;

// What an emulated remote has plugged in (the Wii Remote mapping's "extension" setting)
enum class WiiExtChoice { Auto, Nunchuk, Classic, None };
WiiExtChoice WiiExt_Choice(int chan);

// The Classic Controller's controls and settings (for the mapping window)
const ControllerKind& Classic_Kind();

// What a Classic Controller does this moment, in WPAD's terms (WPADCLStatus)
struct ClassicState
{
    uint16_t buttons = 0;           // WPAD_CL_* bits
    float lx = 0, ly = 0;           // left stick -1..1
    float rx = 0, ry = 0;           // right stick -1..1
    float lt = 0, rt = 0;           // analog L / R 0..1
};
// From the port's Classic mapping when it has one (and input isn't scripted), else from the
// PC controller's state as the built-in controls
void Classic_Read(int chan, const GamepadState& pad, ClassicState& out);

// WPADCLStatus's extension fields at st + 0x2A (clButton, sticks, triggers) as the SDK hands
// them to games: sticks signed around 0 (+-512 range), triggers 0..255
void Classic_Write(uint32_t st, const ClassicState& c);
