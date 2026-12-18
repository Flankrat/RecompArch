// SPDX-License-Identifier: GPL-2.0-or-later
// The emulated Wii Remote of a player driven by a PC controller: its motion (tilt, swings,
// shakes, pointer) and the WPAD sample the game reads.
#pragma once
#include <cstdint>

// Whether the game has the remote's pointer camera on (WPADControlDpd; input/wpad_hle.cpp).
// While it is off a sample carries no IR dots, as a real remote's reports don't.
bool WPAD_PointerOn(int chan);
// Advances player chan's emulated remote by dt seconds: reads its controller and moves the
// tilt, pointer and swing / shake pulses on.
void Motion_Step(int chan, float dt);
// Writes the remote's WPADStatus (0x36 bytes, big-endian, Nunchuk or Classic part included) at
// guest address st; a remote that isn't connected reads as "no device".
void Motion_FillStatus(int chan, uint32_t st, bool connected);
// Accelerometer counts per 1 g that the emulated samples use, for any device type.
int Motion_GravityUnit(uint32_t type);
// The game is played with the remote held sideways and no Nunchuk (motion profile "sideways").
bool Motion_Sideways();
// What the emulated remote has plugged in, as WPAD's device type (0 none, 1 Nunchuk, 2
// Classic Controller): the remote's Extension choice (classic_mapping.h), Auto meaning a
// Nunchuk unless the game is played sideways
uint32_t Motion_DeviceType(int chan);
