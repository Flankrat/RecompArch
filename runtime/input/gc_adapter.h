// SPDX-License-Identifier: GPL-2.0-or-later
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

// Starts the thread that finds the adapter, opens it and reads it (the game's process)
void GcAdapter_Start();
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
