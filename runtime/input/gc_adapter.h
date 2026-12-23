// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Nintendo's GameCube Controller Adapter for Wii U (WUP-028, also Mayflash's in Wii U mode),
// as Dolphin's "GameCube Adapter for Wii U" port device (Source/Core/InputCommon/GCAdapter.cpp):
// the real controllers plugged into it reach the game as they are, port for port, with their
// own analog values, origin and rumble. Read straight through the system's HID driver
// (platform/hid.h), so no driver swap (Zadig) is needed; an adapter that was given WinUSB with
// Zadig for Dolphin is read through that (platform/usb.h, Windows). Only the game's process
// opens it; the hub only looks whether one is plugged in.
#include <cstdint>

// The adapter's state for one of its ports: the buttons as PADStatus bits (pad_status.h
// GCPAD_*), and the analog values as the controller sends them (sticks centred near 0x80)
struct GcAdapterPad
{
    uint16_t buttons = 0;
    uint8_t x = 0x80, y = 0x80, cx = 0x80, cy = 0x80, l = 0, r = 0;
};

// Whether the game the family plays may use the adapter: only a GameCube/Wii game (family id
// "gc_wii"), and only when one of its four GameCube ports is set to Auto or to the adapter
// (config controllerN, kControllerTypes). Every other family (Saturn, PlayStation, Xbox, the
// small consoles...) reads its pads through the host's own controller code and never opens
// it; without a family id (the hub with no game) it isn't opened either.
bool GcAdapter_WantedFor(const char* familyId, const int controllerType[4]);
// Starts the thread that finds the adapter, opens it and reads it (the game's process), only
// when GcAdapter_WantedFor says the game may use it; true: started (or already running). The
// only way to start it, so nothing can open it (or post its driver / in-use notices) for a
// game of another family.
bool GcAdapter_StartFor(const char* familyId, const int controllerType[4]);
// An adapter is open (false before it's found)
bool GcAdapter_Open();
// A controller is plugged into this port of the adapter (0-3); wireless: a WaveBird
bool GcAdapter_PortConnected(int port, bool* wireless = nullptr);
// The port's controller now, and its resting position when it was plugged in (the "origin"
// the game asks the controller for, as Dolphin's PAD_GET_ORIGIN). false: nothing plugged in.
bool GcAdapter_Read(int port, GcAdapterPad& now, GcAdapterPad& origin);
// The port's rumble motor (wired controllers only; the adapter needs its grey USB plug for power)
void GcAdapter_SetRumble(int port, bool on);
// An adapter is plugged into the PC, without opening it (for the hub's Controllers window)
bool GcAdapter_Plugged();
