// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// DSU client ("cemuhook" protocol), as Dolphin's Alternate Input Sources > DSU Client
// (Source/Core/InputCommon/ControllerInterface/DualShockUDPClient): motion (accelerometer and
// gyroscope), buttons and sticks of controllers that a DSU server sends over UDP: DS4Windows,
// BetterJoy, a phone app (e.g. "Motion Source", "PadTest"), SteamDeckGyroDSU... Each server
// has 4 slots; their controllers are devices for the mappings ("DSU 1".."DSU 4" for the first
// server, "DSU 5".. for the second; input/devices.h), so a Wii Remote can take its motion
// from one (Options > Controllers, the remote's IMU Accelerometer / IMU Gyroscope groups).
#include <cstdint>
#include <string>

struct DsuPad
{
    uint8_t model = 0, battery = 0;           // DsModel (2: full gyro), DsBattery
    uint8_t buttons1 = 0, buttons2 = 0;       // cemuhook bits (dsu_client.cpp)
    uint8_t ps = 0, touch = 0;                // PS / touchpad click
    uint8_t lx = 128, ly = 128, rx = 128, ry = 128;   // sticks, 128 centre, y: up is higher
    uint8_t l2 = 0, r2 = 0;                   // analog triggers
    float accel[3] = { 0, 0, 0 };             // g: x, y, z as the server sends them
    float gyro[3] = { 0, 0, 0 };              // degrees per second: pitch, yaw, roll
};

// The servers to listen to ("host:port" separated by ';', e.g. "127.0.0.1:26760"), or off.
// Starts the client's thread the first time it's on; safe to call again with new values.
void DsuClient_Configure(bool enabled, const std::string& servers);
// How many device slots there are (4 per server)
int DsuClient_Slots();
// A slot's controller now (false: nothing there, or no data for a second)
bool DsuClient_Pad(int slot, DsuPad& out);
// What the client is doing, for the Controllers window ("Off", "2 controllers", "No answer
// from 127.0.0.1:26760" ...)
std::string DsuClient_Status();
