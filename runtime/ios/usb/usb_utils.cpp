// Copyright 2025 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// From Dolphin (Source/Core/Core/USBUtils.cpp), ported to RecompArch's IOS
// through usb_compat.h; kept close to Dolphin's.

#include "usb_utils.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cwchar>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <format>
#ifdef HAVE_LIBUDEV
#include <libudev.h>
#endif
#ifdef __LIBUSB__
#include <libusb.h>
#endif
#ifdef _WIN32
#include <windows.h>
#include <cfgmgr32.h>
// initguid.h must be included before usbiodef.h (and devpkey.h, whose keys it then defines
// here: Dolphin gets those from another file)
#include <initguid.h>
#include <devpkey.h>
#include <usbiodef.h>
#endif

#include "usb_compat.h"
#include "libusb_utils.h"

#ifdef _WIN32
// (Dolphin's Common/WindowsDevice.cpp helpers and WStringToUTF8, which only this uses here)
namespace Common
{
static std::optional<std::wstring> GetPropertyHelper(auto function, auto dev,
                                                     const DEVPROPKEY* requested_property,
                                                     DEVPROPTYPE expected_type)
{
  DEVPROPTYPE type{};
  ULONG buffer_size{};
  if (const auto result = function(dev, requested_property, &type, nullptr, &buffer_size, 0);
      result != CR_SUCCESS && result != CR_BUFFER_SMALL)
    return std::nullopt;
  if (type != expected_type || buffer_size < sizeof(WCHAR))
    return std::nullopt;
  std::optional<std::wstring> property;
  // (it's legal to write the null terminator at data()[size()] of a std::basic_string)
  property.emplace(buffer_size / sizeof(WCHAR) - 1, L'\0');
  if (function(dev, requested_property, &type, reinterpret_cast<BYTE*>(property->data()),
               &buffer_size, 0) != CR_SUCCESS)
    return std::nullopt;
  return property;
}

static std::optional<std::wstring> GetDevNodeStringProperty(DEVINST dev,
                                                            const DEVPROPKEY* requested_property)
{
  return GetPropertyHelper(CM_Get_DevNode_PropertyW, dev, requested_property, DEVPROP_TYPE_STRING);
}

static std::optional<std::wstring> GetDeviceInterfaceStringProperty(LPCWSTR iface,
                                                                    const DEVPROPKEY* requested_property)
{
  return GetPropertyHelper(CM_Get_Device_Interface_PropertyW, iface, requested_property,
                           DEVPROP_TYPE_STRING);
}

// the device interfaces of a class: Dolphin's NullTerminatedStringList, as a list of strings
static std::vector<std::wstring> GetDeviceInterfaceList(LPGUID iface_class_guid, DEVINSTID_W device_id,
                                                        ULONG flags)
{
  while (true)
  {
    ULONG list_size = 0;
    if (CM_Get_Device_Interface_List_SizeW(&list_size, iface_class_guid, device_id, flags) != CR_SUCCESS ||
        list_size == 0)
      list_size = 1;
    std::vector<WCHAR> buffer(list_size + 1, 0);
    const auto list_result =
        CM_Get_Device_Interface_ListW(iface_class_guid, device_id, buffer.data(), list_size, flags);
    // "A new device can be added to the system causing the size returned to no longer be valid."
    // Microsoft recommends trying again in a loop.
    if (list_result == CR_BUFFER_SMALL)
      continue;
    std::vector<std::wstring> list;
    if (list_result != CR_SUCCESS)
      return list;
    for (const WCHAR* p = buffer.data(); *p; p += wcslen(p) + 1)
      list.emplace_back(p);
    return list;
  }
}
}  // namespace Common

static std::string WStringToUTF8(const std::wstring& w)
{
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n > 0 ? n : 0, '\0');
  if (n > 0)
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
  return s;
}
#endif

// Device names for known Wii peripherals.
static const std::map<USBUtils::DeviceInfo, std::string> s_known_devices{{
    {{0x046d, 0x0a03}, "Logitech Microphone"},
    {{0x057e, 0x0308}, "Wii Speak"},
    {{0x057e, 0x0309}, "Nintendo USB Microphone"},
    {{0x057e, 0x030a}, "Ubisoft Motion Tracking Camera"},
    {{0x0e6f, 0x0129}, "Disney Infinity Reader (Portal Device)"},
    {{0x12ba, 0x0200}, "Harmonix Guitar for PlayStation 3"},
    {{0x12ba, 0x0210}, "Harmonix Drum Kit for PlayStation 3"},
    {{0x12ba, 0x0218}, "Harmonix Drum Kit for PlayStation 3"},
    {{0x12ba, 0x2330}, "Harmonix RB3 Keyboard for PlayStation 3"},
    {{0x12ba, 0x2338}, "Harmonix RB3 MIDI Keyboard Interface for PlayStation 3"},
    {{0x12ba, 0x2430}, "Harmonix RB3 Mustang Guitar for PlayStation 3"},
    {{0x12ba, 0x2438}, "Harmonix RB3 MIDI Guitar Interface for PlayStation 3"},
    {{0x12ba, 0x2530}, "Harmonix RB3 Squier Guitar for PlayStation 3"},
    {{0x12ba, 0x2538}, "Harmonix RB3 MIDI Guitar Interface for PlayStation 3"},
    {{0x1430, 0x0100}, "Tony Hawk Ride Skateboard"},
    {{0x1430, 0x0150}, "Skylanders Portal"},
    {{0x1bad, 0x0004}, "Harmonix Guitar Controller for Nintendo Wii"},
    {{0x1bad, 0x0005}, "Harmonix Drum Controller for Nintendo Wii"},
    {{0x1bad, 0x3010}, "Harmonix Guitar Controller for Nintendo Wii"},
    {{0x1bad, 0x3110}, "Harmonix Drum Controller for Nintendo Wii"},
    {{0x1bad, 0x3138}, "Harmonix Drum Controller for Nintendo Wii"},
    {{0x1bad, 0x3330}, "Harmonix RB3 Keyboard for Nintendo Wii"},
    {{0x1bad, 0x3338}, "Harmonix RB3 MIDI Keyboard Interface for Nintendo Wii"},
    {{0x1bad, 0x3430}, "Harmonix RB3 Mustang Guitar for Nintendo Wii"},
    {{0x1bad, 0x3438}, "Harmonix RB3 MIDI Guitar Interface for Nintendo Wii"},
    {{0x1bad, 0x3530}, "Harmonix RB3 Squier Guitar for Nintendo Wii"},
    {{0x1bad, 0x3538}, "Harmonix RB3 MIDI Guitar Interface for Nintendo Wii"},
    {{0x21a4, 0xac40}, "EA Active NFL"},
}};

namespace USBUtils
{
std::optional<DeviceInfo> DeviceInfo::FromString(const std::string& str)
{
  const size_t colon_index = str.find(':');
  if (colon_index == std::string::npos)
    return std::nullopt;

  auto parse_hex = [](std::string_view sv, u16& out) -> bool {
    auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), out, 16);
    return ec == std::errc();
  };

  DeviceInfo info;
  std::string_view vid_sv(str.data(), colon_index);
  std::string_view pid_sv(str.data() + colon_index + 1);

  if (!parse_hex(vid_sv, info.vid))
    return std::nullopt;
  if (!parse_hex(pid_sv, info.pid))
    return std::nullopt;

  return info;
}

std::string DeviceInfo::ToString() const
{
  return std::format("{:04x}:{:04x}", vid, pid);
}

std::string DeviceInfo::ToDisplayString() const
{
  const std::string name =
      // i18n: This replaces the name of a device if it cannot be found.
      GetDeviceNameFromVIDPID(vid, pid).value_or(std::string("Unknown Device"));
  return ToDisplayString(name);
}

std::string DeviceInfo::ToDisplayString(const std::string& name) const
{
  return std::format("{} ({:04x}:{:04x})", name, vid, pid);
}

static std::optional<std::string> GetDeviceNameUsingKnownDevices(u16 vid, u16 pid)
{
  const auto iter = s_known_devices.find(DeviceInfo{vid, pid});
  if (iter != s_known_devices.end())
    return iter->second;
  return std::nullopt;
}

#ifdef _WIN32
static std::optional<std::string> GetDeviceNameUsingCfgMgr32(u16 vid, u16 pid)
{
  auto class_guid = GUID_DEVINTERFACE_USB_DEVICE;
  const ULONG flags = CM_GET_DEVICE_INTERFACE_LIST_PRESENT;
  const std::wstring filter = std::format(L"VID_{:04X}&PID_{:04X}", vid, pid);

  for (const std::wstring& iface : Common::GetDeviceInterfaceList(&class_guid, nullptr, flags))
  {
    if (!std::wstring_view{iface}.contains(filter))
      continue;

    auto dev_inst_id =
        Common::GetDeviceInterfaceStringProperty(iface.c_str(), &DEVPKEY_Device_InstanceId);
    if (!dev_inst_id.has_value())
      return std::nullopt;

    DEVINST dev_inst{};
    if (CM_Locate_DevNodeW(&dev_inst, dev_inst_id->data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS)
    {
      ERROR_LOG_FMT(COMMON, "CM_Locate_DevNode");
      return std::nullopt;
    }

    // FYI: BusReportedDeviceDesc seems to be more of a friendly name
    //  while DeviceDesc tends to be something more like "USB Input Device".
    return Common::GetDevNodeStringProperty(dev_inst, &DEVPKEY_Device_BusReportedDeviceDesc)
        .or_else([&] { return Common::GetDevNodeStringProperty(dev_inst, &DEVPKEY_Device_DeviceDesc); })
        .transform(WStringToUTF8);
  }

  return std::nullopt;
}
#endif

#ifdef HAVE_LIBUDEV
static std::optional<std::string> GetDeviceNameUsingHWDB(u16 vid, u16 pid)
{
  std::optional<std::string> device_name;
  udev* udev = udev_new();
  if (!udev)
    return std::nullopt;

  Common::ScopeGuard udev_guard{[&] { udev_unref(udev); }};

  udev_hwdb* hwdb = udev_hwdb_new(udev);
  if (!hwdb)
    return std::nullopt;

  Common::ScopeGuard hwdb_guard{[&] { udev_hwdb_unref(hwdb); }};

  const std::string modalias = std::format("usb:v{:04X}p{:04X}*", vid, pid);
  udev_list_entry* entries = udev_hwdb_get_properties_list_entry(hwdb, modalias.c_str(), 0);
  if (!entries)
    return std::nullopt;

  udev_list_entry* device_name_entry =
      udev_list_entry_get_by_name(entries, "ID_MODEL_FROM_DATABASE");
  if (!device_name_entry)
    return std::nullopt;

  device_name = udev_list_entry_get_value(device_name_entry);

  return device_name;
}
#endif

// libusb can cause BSODs with certain bad OEM drivers on Windows when opening a device.
// All offending drivers are known to depend on the BthUsb.sys driver, which is a Miniport Driver
// for Bluetooth.
// Known offenders:
// - btfilter.sys from Qualcomm Atheros Communications
// - ibtusb.sys from Intel Corporation
#if defined(__LIBUSB__) && !defined(_WIN32)
static std::optional<std::string> GetDeviceNameUsingLibUSB(u16 vid, u16 pid)
{
  std::optional<std::string> device_name;
  LibusbUtils::Context context;

  if (!context.IsValid())
    return std::nullopt;

  context.GetDeviceList([&device_name, vid, pid](libusb_device* device) {
    libusb_device_descriptor desc{};

    if (libusb_get_device_descriptor(device, &desc) != LIBUSB_SUCCESS)
      return true;

    if (desc.idVendor != vid || desc.idProduct != pid)
      return true;

    if (!desc.iProduct)
      return false;

    libusb_device_handle* handle;
    if (libusb_open(device, &handle) != LIBUSB_SUCCESS)
      return false;

    device_name = LibusbUtils::GetStringDescriptor(handle, desc.iProduct);
    libusb_close(handle);
    return false;
  });
  return device_name;
}
#endif

std::optional<std::string> GetDeviceNameFromVIDPID(u16 vid, u16 pid)
{
  using LookupFn = std::optional<std::string> (*)(u16, u16);

  // Try name lookup backends in priority order:
  // 1. Known Devices - Known, hard‑coded devices (fast, most reliable)
  // 2. HWDB          - libudev’s hardware database (fast, OS‑specific)
  // 3. Setup API     - Vendor/Product registry on Windows (moderately fast, OS‑specific)
  // 4. libusb        - Fallback to querying the USB device (slowest)
  static constexpr auto backends = std::to_array<LookupFn>({
      &GetDeviceNameUsingKnownDevices,
#ifdef HAVE_LIBUDEV
      &GetDeviceNameUsingHWDB,
#endif
#ifdef _WIN32
      &GetDeviceNameUsingCfgMgr32,
#endif
#if defined(__LIBUSB__) && !defined(_WIN32)
      &GetDeviceNameUsingLibUSB,
#endif
  });

  for (const auto& backend : backends)
  {
    if (auto name = backend(vid, pid))
      return name;
  }
  return std::nullopt;
}

#ifdef __LIBUSB__
std::vector<DeviceInfo>
ListDevices(const std::function<bool(const libusb_device_descriptor&)>& filter)
{
  std::vector<DeviceInfo> device_list;
  LibusbUtils::Context context;
  if (!context.IsValid())
    return {};

  const int ret = context.GetDeviceList([&device_list, &filter](libusb_device* device) {
    libusb_device_descriptor desc;

    if (libusb_get_device_descriptor(device, &desc) != LIBUSB_SUCCESS)
      return true;

    if (filter(desc))
    {
      device_list.push_back({desc.idVendor, desc.idProduct});
    }

    return true;
  });

  if (ret != LIBUSB_SUCCESS)
    WARN_LOG_FMT(CORE, "Failed to get device list: {}", LibusbUtils::ErrorWrap(ret));

  return device_list;
}

std::vector<DeviceInfo> ListDevices(const std::function<bool(const DeviceInfo&)>& filter)
{
  return ListDevices([&filter](const libusb_device_descriptor& desc) {
    const DeviceInfo info{desc.idVendor, desc.idProduct};
    return filter(info);
  });
}
#endif

bool IsSantrollerChosen(const std::set<DeviceInfo>& whitelist)
{
  return std::ranges::any_of(whitelist, [](const DeviceInfo& d) { return d == SANTROLLER || d.vid == 0x1bad; });
}
}  // namespace USBUtils

namespace DolphinConfig
{
std::set<USBUtils::DeviceInfo> LoadUSBWhitelistFromString(const std::string& devices_string)
{
  std::set<USBUtils::DeviceInfo> devices;
  // (Dolphin's SplitString(devices_string, ','))
  size_t start = 0;
  while (start <= devices_string.size())
  {
    size_t end = devices_string.find(',', start);
    if (end == std::string::npos)
      end = devices_string.size();
    // (spaces around a pair are allowed: the file may be edited by hand)
    std::string pair = devices_string.substr(start, end - start);
    pair.erase(0, pair.find_first_not_of(" \t"));
    pair.erase(pair.find_last_not_of(" \t") + 1);
    auto device = USBUtils::DeviceInfo::FromString(pair);
    if (device)
      devices.emplace(*device);
    start = end + 1;
  }
  return devices;
}

std::string SaveUSBWhitelistToString(const std::set<USBUtils::DeviceInfo>& devices)
{
  std::string devices_string;
  for (const auto& device : devices)
    devices_string += device.ToString() + ',';
  if (!devices_string.empty())
    devices_string.pop_back();
  return devices_string;
}
}  // namespace DolphinConfig
