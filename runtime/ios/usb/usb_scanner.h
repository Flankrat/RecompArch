// SPDX-License-Identifier: GPL-3.0-or-later
// The USB devices plugged into the emulated Wii (Dolphin's USBScanner, Core/IOS/USB/USBScanner,
// GPL-2.0-or-later): the emulated ones the settings turn on (config.h usbSkylanderPortal /
// usbInfinityBase), each made once and kept, and the PC's own USB devices the settings hand to the
// game (passthrough, config.h usbPassthroughDevices: libusb_device.h; Windows and Linux), which a
// thread looks for every 50 ms as Dolphin's does. The game's thread puts the two together a few
// times a second (Poll) and tells the hosts (/dev/usb/hid, /dev/usb/ven, /dev/usb/oh0) of changes.
#pragma once

#include "usb_common.h"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>

namespace IOS::HLE
{
class USBHost;

class USBScanner final
{
public:
    using DeviceMap = std::map<u64, std::shared_ptr<USB::Device>>;
    bool AddClient(USBHost* client);
    bool RemoveClient(USBHost* client);
    void WaitForFirstScan();
    DeviceMap GetDevices();
    // looks at the settings again and tells the hosts what changed (the game's thread)
    void Poll();

private:
    bool UpdateDevices();
    void AddEmulatedDevices(DeviceMap* new_devices);
    // passthrough (Dolphin's AddNewDevices' libusb part): the whitelisted devices plugged in now,
    // into m_real (the scan thread, and once from WaitForFirstScan)
    void ScanRealDevices();
    void StartScanning();

    // the passthrough devices found, kept while they're plugged in (an open device keeps its
    // handle); the whitelist the game's thread last read from the settings, for the scan thread
    DeviceMap m_real;
    std::mutex m_real_mutex;
    std::mutex m_scan_mutex;
    std::string m_whitelist;
    std::thread m_thread;
    std::atomic<bool> m_thread_running{false};

    DeviceMap m_devices;
    bool m_scanned = false;
    std::mutex m_devices_mutex;
    std::set<USBHost*> m_clients;
    // the emulated devices, made once (their state lives on while they're plugged in)
    std::shared_ptr<USB::Device> m_skylander, m_infinity, m_wiiSpeak, m_logitech[4];
};
}   // namespace IOS::HLE
