// SPDX-License-Identifier: GPL-2.0-only
// The USB devices plugged into the emulated Wii (Dolphin's USBScanner, Core/IOS/USB/USBScanner,
// GPL-2.0-or-later): the emulated ones the settings turn on (config.h usbSkylanderPortal /
// usbInfinityBase), each made once and kept. Dolphin also scans the PC's own USB devices on a
// thread every 50 ms (passthrough); here the list is looked at again by the game's thread a few
// times a second (Poll), and the hosts (/dev/usb/hid, /dev/usb/ven, /dev/usb/oh0) told of changes.
#pragma once

#include "usb_common.h"

#include <map>
#include <memory>
#include <mutex>
#include <set>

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

    DeviceMap m_devices;
    bool m_scanned = false;
    std::mutex m_devices_mutex;
    std::set<USBHost*> m_clients;
    // the emulated devices, made once (their state lives on while they're plugged in)
    std::shared_ptr<USB::Device> m_skylander, m_infinity, m_wiiSpeak, m_logitech[4];
};
}   // namespace IOS::HLE
