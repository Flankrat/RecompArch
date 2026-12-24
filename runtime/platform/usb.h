// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Raw USB access to devices bound to Microsoft's WinUSB driver: what Zadig installs, and what
// Dolphin's guide tells players to install for the GameCube Controller Adapter for Wii U. Such
// a device is no longer a HID device, so platform/hid.h can't see it; this reads it the way
// Dolphin does (through libusb, which uses WinUSB on Windows), with Windows' own WinUSB API, so
// no library has to ship. Interrupt endpoints only (what the adapter has).
//
// Windows: platform/win32/usb.cpp. Elsewhere there is no such driver swap (Linux reads the
// adapter through hidraw), so these find nothing.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct UsbDeviceInfo
{
    std::string path;      // opens the device (Usb_Open)
    std::string service;   // the device's driver ("WinUSB", "HidUsb", "libusbK", ...)
};

struct UsbDevice;

// Present devices with this vendor and product ID, whatever their driver (service says which;
// only "WinUSB" ones have a path Usb_Open can use)
std::vector<UsbDeviceInfo> Usb_Enumerate(uint16_t vendor, uint16_t product);
// Whether UsbDk is installed: with it libusb reaches a device whatever driver it has (ios/usb/libusb_utils.cpp asks for it)
bool Usb_HasUsbDk();
// Opens a WinUSB device's first interface (nullptr: another program holds it, or it's gone)
UsbDevice* Usb_Open(const std::string& path);
void Usb_Close(UsbDevice* dev);
// Sends data to the interface's interrupt OUT endpoint. false when the device is gone.
bool Usb_Write(UsbDevice* dev, const uint8_t* data, size_t len);
// Waits up to timeoutMs for data from its interrupt IN endpoint: its length, 0 on timeout,
// -1 when the device is gone.
int Usb_Read(UsbDevice* dev, uint8_t* data, size_t size, int timeoutMs);
