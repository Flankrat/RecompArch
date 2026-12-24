// SPDX-License-Identifier: GPL-3.0-or-later
// The Wii's USB modules (/dev/usb/hid, /dev/usb/ven, /dev/usb/oh0) and the emulated USB devices
// (Skylanders portal, Infinity base) are Dolphin's (Core/IOS/USB, GPL-2.0-or-later), kept close
// to Dolphin's code so fixes there can be carried over. Dolphin's IOS framework they expect
// (requests, replies, guest memory, logging, the kernel) is the one every IOS port shares
// (../device.h, ../dolphin_compat.h); this header adds what only the USB code uses (its settings,
// files). An EmulationDevice is opened as an IOSDevice through HleDeviceFile.
#pragma once

#include "../device.h"
#include "../dolphin_compat.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// ---- the settings the USB code reads (Dolphin's Config::Get of MainSettings), from config.h
namespace DolphinConfig
{
template <typename T> struct Info
{
    T (*get)(int);
    int index;
};
template <typename T> T Get(const Info<T>& i) { return i.get(i.index); }
extern const Info<std::string> MAIN_WII_SPEAK_MICROPHONE;
extern const Info<bool> MAIN_WII_SPEAK_MUTED;
extern const Info<s16> MAIN_WII_SPEAK_VOLUME_MODIFIER;
constexpr size_t EMULATED_LOGITECH_MIC_COUNT = 4;
extern const std::array<Info<std::string>, EMULATED_LOGITECH_MIC_COUNT> MAIN_LOGITECH_MIC_MICROPHONE;
extern const std::array<Info<bool>, EMULATED_LOGITECH_MIC_COUNT> MAIN_LOGITECH_MIC_MUTED;
extern const std::array<Info<s16>, EMULATED_LOGITECH_MIC_COUNT> MAIN_LOGITECH_MIC_VOLUME_MODIFIER;
extern const Info<bool> MAIN_USB_PASSTHROUGH_DISGUISE_PLAYSTATION_AS_WII;
}   // namespace DolphinConfig

// ---- files (Dolphin's File::IOFile), for the figures' files (usb_files.cpp)
namespace File
{
enum class SeekOrigin { Begin, Current, End };
class IOFile
{
public:
    IOFile() = default;
    IOFile(const std::string& path, const char* mode);
    ~IOFile();
    IOFile(IOFile&& o) noexcept : m_file(o.m_file) { o.m_file = nullptr; }
    IOFile& operator=(IOFile&& o) noexcept;
    IOFile(const IOFile&) = delete;
    IOFile& operator=(const IOFile&) = delete;
    bool IsOpen() const { return m_file != nullptr; }
    bool operator!() const { return m_file == nullptr; }
    explicit operator bool() const { return m_file != nullptr; }
    bool Close();
    bool ReadBytes(void* data, size_t n);
    bool WriteBytes(const void* data, size_t n);
    bool Seek(s64 off, SeekOrigin origin);
    bool Flush();
    u64 GetSize() const;

private:
    void* m_file = nullptr;   // (a FILE*)
};
}   // namespace File

namespace IOS::HLE
{
// (one open file of a USB device: the shared HleDeviceFile, ../device.h)
using UsbIosDevice = HleDeviceFile;

// The USB devices for a path, if it is one (nullptr: not a USB path, or not in this IOS):
// /dev/usb/hid (v4 before IOS57, v5 after), /dev/usb/ven (IOS57+), /dev/usb/oh0 and its
// /dev/usb/oh0/<vid>/<pid> devices (before IOS57)
std::shared_ptr<IOSDevice> OpenUsbDevice(const std::string& path, int32_t* err);
}   // namespace IOS::HLE
