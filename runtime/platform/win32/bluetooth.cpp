// SPDX-License-Identifier: GPL-3.0-or-later
// Wii Remote connections with the Windows Bluetooth API (platform/bluetooth.h), as
// Dolphin's Source/Core/Core/HW/WiimoteReal/IOWin.cpp (ProcessWiimotes, ForgetWiimote,
// AttachWiimote). Pairing for good with the red sync button follows WiiBrew's
// "Wiimote/Pairing": the PIN is the PC adapter's address, its six bytes in order.
#include "../bluetooth.h"
#include "../../log.h"

#include <windows.h>
#include <bluetoothapis.h>

#include <chrono>
#include <cwchar>
#include <format>
#include <thread>


namespace
{
// The Bluetooth HID service ({00001124-0000-1000-8000-00805F9B34FB}, bthdef.h's
// HumanInterfaceDeviceServiceClass_UUID, spelled out so no initguid.h is needed)
const GUID kHidService = { 0x00001124, 0x0000, 0x1000, { 0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB } };

// Wii Remotes call themselves "Nintendo RVL-CNT-01" (the -TR ones "Nintendo RVL-CNT-01-TR")
bool IsWiimote(const WCHAR* name) { return wcsncmp(name, L"Nintendo RVL-CNT-01", 19) == 0; }

// Calls fn(radio, radioInfo, device) for each Wii Remote that every adapter knows of or (inquiry)
// finds in pairing mode now. false: no Bluetooth adapter.
// What a scan saw, for the log when it changes: every Bluetooth device each adapter knows of
// or found, with its state (c connected, r remembered, a paired for good). A remote that never
// shows up while another device is connected (a DualSense over Bluetooth on the same adapter)
// is then visible in a report: was it seen at all, and in what state.
std::string DeviceState(const BLUETOOTH_DEVICE_INFO& di)
{
    // (only game controllers by name: other devices' names can be personal, "Alex's earbuds",
    // and this goes into reports; they show as their kind from the device class)
    char n[256] = {};
    WideCharToMultiByte(CP_UTF8, 0, di.szName, -1, n, sizeof(n) - 1, nullptr, nullptr);
    std::string name = n;
    const bool controller = IsWiimote(di.szName) || name.find("Controller") != std::string::npos ||
                            name.find("DualSense") != std::string::npos || name.find("Joy-Con") != std::string::npos;
    if (!controller)
    {
        static const char* kMajor[] = { "misc", "computer", "phone", "network", "audio", "peripheral", "imaging", "wearable", "toy" };
        uint32_t major = (di.ulClassofDevice >> 8) & 0x1F;
        name = std::string(major < 9 ? kMajor[major] : "other") + " device";
    }
    return std::format("{} ({}{}{})", name, di.fConnected ? "c" : "", di.fRemembered ? "r" : "", di.fAuthenticated ? "a" : "");
}
void LogSeen(bool inquiry, const std::string& seen)
{
    static std::string last[2];
    if (seen == last[inquiry ? 1 : 0]) return;
    last[inquiry ? 1 : 0] = seen;
    LOG_INFO("Bluetooth: {} {}", inquiry ? "found looking now:" : "known to Windows:", seen.empty() ? "nothing" : seen);
}

template <typename Fn>
bool ForEachWiimote(bool inquiry, Fn fn)
{
    std::string seen;
    BLUETOOTH_FIND_RADIO_PARAMS rp{ sizeof(rp) };
    HANDLE radio = nullptr;
    HBLUETOOTH_RADIO_FIND rf = BluetoothFindFirstRadio(&rp, &radio);
    if (!rf) return false;
    do
    {
        BLUETOOTH_RADIO_INFO ri{ sizeof(ri) };
        if (BluetoothGetRadioInfo(radio, &ri) == ERROR_SUCCESS)
        {
            BLUETOOTH_DEVICE_SEARCH_PARAMS sp{ sizeof(sp) };
            sp.fReturnAuthenticated = sp.fReturnRemembered = sp.fReturnUnknown = sp.fReturnConnected = TRUE;
            sp.fIssueInquiry = inquiry;
            sp.cTimeoutMultiplier = 3;   // 3 x 1.28 s of inquiry
            sp.hRadio = radio;
            BLUETOOTH_DEVICE_INFO di{ sizeof(di) };
            if (HBLUETOOTH_DEVICE_FIND df = BluetoothFindFirstDevice(&sp, &di))
            {
                do
                {
                    seen += (seen.empty() ? "" : ", ") + DeviceState(di);
                    if (IsWiimote(di.szName)) fn(radio, ri, di);
                    di.dwSize = sizeof(di);
                } while (BluetoothFindNextDevice(df, &di));
                BluetoothFindDeviceClose(df);
            }
            else if (DWORD e = GetLastError(); e != ERROR_NO_MORE_ITEMS)
                seen += std::format("(the search failed: error {})", e);
        }
        CloseHandle(radio);
    } while (BluetoothFindNextRadio(rf, &radio));
    BluetoothFindRadioClose(rf);
    LogSeen(inquiry, seen);
    return true;
}
}   // namespace

bool Bt_CanPairForGood() { return true; }

BtScanResult Bt_ScanWiimotes(bool pair)
{
    BtScanResult res;
    // Windows remembers a remote it once connected; while it is remembered but not connected
    // (switched off, or connected without pairing and then dropped) it can't connect again, so
    // such entries are removed first, as Dolphin's ForgetWiimote. Remotes paired for good
    // (authenticated) stay: they reconnect by themselves when a button is pressed.
    bool forgot = false;
    bool adapter = ForEachWiimote(false, [&](HANDLE, const BLUETOOTH_RADIO_INFO&, BLUETOOTH_DEVICE_INFO& di) {
        if (!di.fConnected && di.fRemembered && !di.fAuthenticated)
        {
            BluetoothRemoveDevice(&di.Address);
            forgot = true;
        }
    });
    if (!adapter)
    {
        res.error = "No Bluetooth adapter found (or Bluetooth is off)";
        return res;
    }
    if (forgot) std::this_thread::sleep_for(std::chrono::milliseconds(200));
    // the remotes in pairing mode now: connect each (turn its HID service on), as Dolphin's
    // AttachWiimote; Windows then adds the remote as a HID device
    // (Pair Up looks up to three times while it finds nothing, as Dolphin's
    // FindAndAuthenticateWiimotes: a remote put in sync mode during the first look is missed)
    for (int round = 0; round < (pair ? 3 : 1) && res.found == 0; round++)
    ForEachWiimote(true, [&](HANDLE radio, const BLUETOOTH_RADIO_INFO& ri, BLUETOOTH_DEVICE_INFO& di) {
        res.found++;
        if (di.fConnected) return;
        // (a remote paired for good, by this program's or Dolphin's Pair Up or by Windows, is
        // connected below too, as Dolphin's DiscoverAndPairWiimotes does: skipping it, as
        // before, left a remote Dolphin had paired unconnectable here. Only pairing is skipped.)
        auto& a = di.Address.rgBytes;
        std::string addr = std::format("{:02X}:{:02X}:{:02X}:{:02X}:{:02X}:{:02X}", a[5], a[4], a[3], a[2], a[1], a[0]);
        if (pair && !di.fAuthenticated)
        {
            // pairing for good, for a remote put in pairing mode with the red sync button: the
            // PIN is the PC adapter's address bytes (a remote in 1+2 mode refuses it; it still
            // connects below, until it is switched off)
            WCHAR pin[6];
            for (int i = 0; i < 6; i++) pin[i] = (WCHAR)ri.address.rgBytes[i];
#pragma warning(suppress : 4996)
            DWORD e = BluetoothAuthenticateDevice(nullptr, radio, &di, pin, 6);
            if (e == ERROR_SUCCESS)
            {
                res.paired++;
                LOG_INFO("Bluetooth: Wii Remote {} paired", addr);
            }
            else
                LOG_INFO("Bluetooth: Wii Remote {} not paired for good (error {}); connecting it for now", addr, e);
        }
        DWORD e = BluetoothSetServiceState(radio, &di, &kHidService, BLUETOOTH_SERVICE_ENABLE);
        if (e == ERROR_SUCCESS)
        {
            res.connected++;
            LOG_INFO("Bluetooth: Wii Remote {} connected", addr);
        }
        else
            LOG_WARN("Bluetooth: Wii Remote {} didn't connect (error {})", addr, e);
    });
    return res;
}
