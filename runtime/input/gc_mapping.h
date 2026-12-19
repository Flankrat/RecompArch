// SPDX-License-Identifier: GPL-3.0-or-later
// GameCube controller mappings, as Dolphin's "Standard Controller" configuration (mapping.h):
// for each of the four ports, which device inputs drive each GameCube button, stick and
// trigger. A port without its own mapping keeps the built-in controls (input/pad_status.cpp
// with the [Input] / [Keyboard] bindings), so nothing changes until the player maps a port.
#pragma once

#include <cstdint>

struct ControllerKind;

// The GameCube controller's controls and settings (for the mapping window)
const ControllerKind& GcPad_Kind();

// A port that has its own mapping: fills its PADStatus (12 bytes, pad_status.h) from it and
// returns true; false: the built-in mapping applies. Not while input is scripted
// (Mapping_InputActive).
bool GcMapping_Override(int port, uint8_t out[12]);
// Whether a controller is plugged into the port: a mapped port always is (as Dolphin's
// Standard Controller; it may be played on the keyboard), else when its PC controller is there
bool GcMapping_PortConnected(int port);
