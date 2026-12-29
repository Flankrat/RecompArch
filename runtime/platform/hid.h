// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Raw HID access, for devices the engine talks to directly (real Wii Remotes,
// runtime/input/wiimote_real.cpp). Windows: the Win32 HID API (platform/win32/hid.cpp);
// Linux: SDL3's hidapi (platform/linux/hid.cpp). Reports start with their report ID byte,
// in both directions.
#include <cstdint>
#include <string>
#include <vector>

struct HidDeviceInfo
{
    std::string path;      // opens the device (Hid_Open)
    uint16_t vendor = 0, product = 0;
    std::string name;      // product string, when the system gives one
    std::string serial;    // serial number (a Bluetooth device's address), where the path isn't always the same (Linux)
};

struct HidDevice;

// Present devices with this vendor ID (product 0: any product).
std::vector<HidDeviceInfo> Hid_Enumerate(uint16_t vendor, uint16_t product);
HidDevice* Hid_Open(const std::string& path);
void Hid_Close(HidDevice* dev);
// Sends an output report (data[0] = report ID). false when the device is gone.
bool Hid_Write(HidDevice* dev, const uint8_t* data, size_t len);
// Waits up to timeoutMs for an input report: its length (data[0] = report ID),
// 0 on timeout, -1 when the device is gone.
int Hid_Read(HidDevice* dev, uint8_t* data, size_t size, int timeoutMs);
