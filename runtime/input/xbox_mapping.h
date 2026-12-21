// SPDX-License-Identifier: GPL-3.0-or-later
// Xbox controller mappings, for the games of the other cores (Xbox 360 and Xbox, played by their
// console families in the hub child: family/family_host.cpp). As the GameCube controller's (gc_mapping.h), as
// Dolphin's emulated controllers: for each of the four ports, which device inputs drive each
// button, stick and trigger of an Xbox 360 controller. The original Xbox's Black and White
// buttons are the shoulder buttons (LB, RB), as the Xbox program reads them.
//
// A port without its own mapping is the PC controller in that player slot, as it is (the same
// layout: nothing to translate), so nothing changes until the player maps a port.
#pragma once

#include <cstdint>

struct ControllerKind;

// The Xbox controller's controls and settings (for the mapping window)
const ControllerKind& XboxPad_Kind();

// A port's controller as the game gets it, in XInput's layout and ranges
struct XboxPadState
{
    bool connected = false;
    uint16_t buttons = 0;          // XInput's button bits (input/gamepad.h PAD_*)
    uint8_t lt = 0, rt = 0;        // 0..255
    int16_t lx = 0, ly = 0;        // -32768..32767, up is positive
    int16_t rx = 0, ry = 0;
};

// Reads a port: its mapping when it has one (connected: always, as Dolphin's Standard
// Controller, so it can be played on the keyboard), else player slot `port`'s PC controller
// (connected when there is one and the player's controller isn't set to None)
XboxPadState XboxMapping_Read(int port);
// The game's rumble for a port: the motors of the device the port is mapped to (a PC
// controller), else of the player slot's controller. Only with Rumble on (config.h rumble).
void XboxMapping_Rumble(int port, uint16_t low, uint16_t high);
