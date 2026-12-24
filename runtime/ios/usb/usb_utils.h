// Copyright 2025 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// From Dolphin (Source/Core/Core/USBUtils.h), ported to RecompArch's IOS
// through usb_compat.h; kept close to Dolphin's.

#pragma once

#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "usb_compat.h"

struct libusb_device_descriptor;

namespace USBUtils
{

struct DeviceInfo
{
  u16 vid;
  u16 pid;

  constexpr auto operator<=>(const DeviceInfo& other) const = default;

  // Extracts DeviceInfo from a string in the format "VID:PID"
  static std::optional<DeviceInfo> FromString(const std::string& str);
  std::string ToString() const;
  std::string ToDisplayString() const;
  std::string ToDisplayString(const std::string& name) const;
};

std::optional<std::string> GetDeviceNameFromVIDPID(u16 vid, u16 pid);

std::vector<DeviceInfo>
ListDevices(const std::function<bool(const struct libusb_device_descriptor&)>& filter =
                [](const struct libusb_device_descriptor&) { return true; });
std::vector<DeviceInfo> ListDevices(const std::function<bool(const DeviceInfo&)>& filter =
                                        [](const DeviceInfo&) { return true; });

// (RecompArch) A Santroller is an instrument that turns into a Wii one when it is told to. Whether the player chose it:
// it is on the list itself, or one of the Wii instruments it can turn into is.
constexpr DeviceInfo SANTROLLER{0x1209, 0x2882};
bool IsSantrollerChosen(const std::set<DeviceInfo>& whitelist);

}  // namespace USBUtils

// The passthrough whitelist (Dolphin's Config::Get/SetUSBDeviceWhitelist, MainSettings.cpp): the
// setting (config.h usbPassthroughDevices) is "vid:pid" pairs in hex, comma-separated
namespace DolphinConfig
{
std::set<USBUtils::DeviceInfo> LoadUSBWhitelistFromString(const std::string& devices_string);
std::string SaveUSBWhitelistToString(const std::set<USBUtils::DeviceInfo>& devices);
}  // namespace DolphinConfig
