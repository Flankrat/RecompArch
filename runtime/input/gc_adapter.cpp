// SPDX-License-Identifier: GPL-3.0-or-later
// GameCube Controller Adapter for Wii U (gc_adapter.h). The protocol is Dolphin's
// (Source/Core/InputCommon/GCAdapter.cpp): after the init command (0x13) the adapter sends a
// 37-byte input report (ID 0x21) about every 8 ms: per port 9 bytes, starting at 1 + 9 * port:
// a status byte (bit 4 wired controller, bit 5 wireless), two button bytes, then stick X, Y,
// C-stick X, Y, L, R. Rumble is report 0x11 with one byte per port (1 on, 0 off).
//
// Two ways to reach it on Windows, the same bytes either way: through the system's own HID
// driver (platform/hid.h: nothing to install), or through WinUSB (platform/usb.h) when the
// player gave it that driver with Zadig, as Dolphin's guide says to. Then it is no longer a
// HID device, so the HID route can't see it.
#include "gc_adapter.h"
#include "../notices.h"
#include "pad_status.h"
#include "../log.h"
#include "../platform/hid.h"
#include "../platform/platform.h"
#include "../platform/usb.h"

#include <atomic>
#include <cctype>
#include <cstring>
#include <mutex>
#include <thread>

namespace
{
constexpr uint16_t kVendor = 0x057E, kProduct = 0x0337;   // Nintendo, WUP-028
constexpr int kReportSize = 37;

std::mutex s_lock;
struct Port
{
    bool connected = false, wireless = false;
    GcAdapterPad now, origin;
};
Port s_port[4];
std::atomic<bool> s_open{ false };
std::atomic<uint32_t> s_rumbleWanted{ 0 };   // a bit per port

// One input report into the ports (Dolphin's ProcessInputPayload)
void Process(const uint8_t* data)
{
    std::lock_guard g(s_lock);
    for (int p = 0; p < 4; p++)
    {
        const uint8_t* c = data + 1 + 9 * p;
        bool wired = (c[0] & 0x10) != 0, wireless = (c[0] & 0x20) != 0;
        Port& port = s_port[p];
        if (!wired && !wireless)
        {
            if (port.connected) LOG_INFO("GC adapter: port {} unplugged", p + 1);
            port.connected = false;
            continue;
        }
        GcAdapterPad pad;
        uint8_t b1 = c[1], b2 = c[2];
        if (b1 & 0x01) pad.buttons |= GCPAD_A;
        if (b1 & 0x02) pad.buttons |= GCPAD_B;
        if (b1 & 0x04) pad.buttons |= GCPAD_X;
        if (b1 & 0x08) pad.buttons |= GCPAD_Y;
        if (b1 & 0x10) pad.buttons |= GCPAD_LEFT;
        if (b1 & 0x20) pad.buttons |= GCPAD_RIGHT;
        if (b1 & 0x40) pad.buttons |= GCPAD_DOWN;
        if (b1 & 0x80) pad.buttons |= GCPAD_UP;
        if (b2 & 0x01) pad.buttons |= GCPAD_START;
        if (b2 & 0x02) pad.buttons |= GCPAD_Z;
        if (b2 & 0x04) pad.buttons |= GCPAD_R;
        if (b2 & 0x08) pad.buttons |= GCPAD_L;
        pad.x = c[3];
        pad.y = c[4];
        pad.cx = c[5];
        pad.cy = c[6];
        pad.l = c[7];
        pad.r = c[8];
        // just plugged in: where it rests now is its origin (the console reads it the same way
        // when a controller is connected; the game measures the sticks from it)
        if (!port.connected)
        {
            port.origin = pad;
            port.origin.buttons = 0;
            LOG_INFO("GC adapter: {} controller in port {}", wireless && !wired ? "wireless" : "wired", p + 1);
        }
        port.connected = true;
        port.wireless = wireless && !wired;
        port.now = pad;
    }
}

// The open adapter, through whichever driver it has
struct Io
{
    HidDevice* hid = nullptr;
    UsbDevice* usb = nullptr;
    // (HID reports and WinUSB transfers carry the same bytes: the report ID is the first byte)
    bool Write(const uint8_t* d, size_t n) { return hid ? Hid_Write(hid, d, n) : Usb_Write(usb, d, n); }
    int Read(uint8_t* d, size_t n, int ms) { return hid ? Hid_Read(hid, d, n, ms) : Usb_Read(usb, d, n, ms); }
    void Close()
    {
        if (hid) Hid_Close(hid);
        if (usb) Usb_Close(usb);
        hid = nullptr;
        usb = nullptr;
    }
    explicit operator bool() const { return hid || usb; }
};

// Whether a driver lets RecompArch read the adapter: the system's HID one, or WinUSB
bool UsableDriver(const std::string& service)
{
    std::string u;
    for (char c : service) u += (char)toupper((unsigned char)c);
    return u == "HIDUSB" || u == "WINUSB";
}

void DisconnectAll()
{
    std::lock_guard g(s_lock);
    for (Port& p : s_port) p.connected = false;
}

void Thread()
{
    // what the search found last, so the log says it once rather than every two seconds:
    // 0 nothing yet, 1 no adapter plugged in, 2 an adapter it can't open, 3 one with a driver
    // it can't read, 4 WinUSB without an interface to open
    int said = 0;
    for (;;)
    {
        // look for an adapter every two seconds while there's none: as a HID device (the
        // system's driver), else as a WinUSB one (Zadig)
        std::vector<HidDeviceInfo> found = Hid_Enumerate(kVendor, kProduct);
        Io dev;
        for (const HidDeviceInfo& d : found)
            if ((dev.hid = Hid_Open(d.path))) break;
        std::vector<UsbDeviceInfo> usb;
        std::string otherDriver;   // a driver neither route reads (Zadig's libusbK or libusb-win32)
        bool winusbNoPath = false;  // WinUSB, but its driver package registered no interface to open
        if (!dev)
        {
            usb = Usb_Enumerate(kVendor, kProduct);
            for (const UsbDeviceInfo& u : usb)
            {
                if (!UsableDriver(u.service)) otherDriver = u.service.empty() ? "none" : u.service;
                else if (u.path.empty() && found.empty()) winusbNoPath = true;   // (HidUsb ones have no path here)
                else if (!u.path.empty() && (dev.usb = Usb_Open(u.path))) break;
            }
        }
        bool plugged = !found.empty() || !usb.empty();
        if (!dev)
        {
            if (!plugged && said != 1)
            {
                said = 1;
                LOG_INFO("GC adapter: none plugged in (looked for 057e:0337; looking again every 2 s)");
            }
            else if (!otherDriver.empty() && found.empty() && said != 3)
            {
                // Zadig offers several drivers; Dolphin's guide (and this) need WinUSB
                said = 3;
                LOG_WARN("GC adapter: plugged in, but it has the {} driver, which can't be read here (WinUSB or Windows' "
                         "own driver can)", otherDriver);
                Notice_Post(NoticeKind::Warning, "GameCube adapter driver",
                            "The GameCube Controller Adapter has the " + otherDriver +
                                " driver. RecompArch reads it with WinUSB (pick WinUSB in Zadig, as Dolphin's guide "
                                "says) or with Windows' own driver.");
            }
            else if (winusbNoPath && otherDriver.empty() && said != 4)
            {
                // the WinUSB driver, but no interface its package registered (installed without
                // one, or half removed): nothing to open, and no other program is involved
                said = 4;
                LOG_WARN("GC adapter: plugged in with the WinUSB driver, but its driver registered no interface to open "
                         "(reinstall WinUSB with Zadig, or go back to Windows' own driver)");
                Notice_Post(NoticeKind::Warning, "GameCube adapter driver",
                            "The GameCube Controller Adapter has the WinUSB driver, but it isn't set up completely. "
                            "Install WinUSB for it again with Zadig, or uninstall that driver so Windows uses its own.");
            }
            else if (plugged && otherDriver.empty() && !winusbNoPath && said != 2)
            {
                // plugged in, but the system won't let this program open it: another one holds
                // it (Steam's GameCube controller support, Dolphin while it runs)
                said = 2;
                LOG_WARN("GC adapter: plugged in, but it can't be opened: another program is using it (Steam with GameCube "
                         "controller support on, or Dolphin?)");
                Notice_Post(NoticeKind::Warning, "GameCube adapter in use",
                            "The GameCube Controller Adapter is plugged in, but another program is using it (Steam's GameCube "
                            "controller support, or Dolphin). Close it, or turn that support off, and the adapter is used here.");
            }
            Platform_SleepMs(2000);
            continue;
        }
        said = 0;
        // start the reports (Dolphin sends the same one byte)
        const uint8_t init[1] = { 0x13 };
        if (!dev.Write(init, sizeof(init)))
        {
            LOG_WARN("GC adapter: found, but it takes no commands (is another program using it?)");
            dev.Close();
            Platform_SleepMs(5000);
            continue;
        }
        LOG_INFO("GC adapter: connected ({})", dev.hid ? "Windows' HID driver" : "WinUSB driver");
        s_open = true;
        uint32_t rumbleSent = ~0u;
        int quiet = 0;
        for (;;)
        {
            uint8_t buf[64];
            int n = dev.Read(buf, sizeof(buf), 100);
            if (n < 0) break;   // unplugged
            if (n >= kReportSize && buf[0] == 0x21)
            {
                Process(buf);
                quiet = 0;
            }
            else if (n == 0 && ++quiet == 20)
            {
                // two seconds without a report: ask again (an adapter switched to PC mode
                // sends nothing in this format)
                dev.Write(init, sizeof(init));
            }
            // rumble, when the game changed it
            uint32_t want = s_rumbleWanted;
            if (want != rumbleSent)
            {
                uint8_t cmd[5] = { 0x11 };
                for (int p = 0; p < 4; p++) cmd[1 + p] = (want >> p) & 1;
                if (dev.Write(cmd, sizeof(cmd))) rumbleSent = want;
            }
        }
        LOG_INFO("GC adapter: disconnected");
        s_open = false;
        DisconnectAll();
        dev.Close();
        Platform_SleepMs(1000);
    }
}

// The search-and-read thread, once per process (only through GcAdapter_StartFor)
void StartThread()
{
    static std::once_flag once;
    std::call_once(once, [] { std::thread(Thread).detach(); });
}
}   // namespace

bool GcAdapter_WantedFor(const char* familyId, const int controllerType[4])
{
    // only the GameCube/Wii family's games have GameCube ports (family/gc_wii_family.cpp)
    if (!familyId || std::strcmp(familyId, "gc_wii") != 0 || !controllerType) return false;
    // a port that may read it: "auto" (0: the adapter's controller when one is plugged into
    // that port, input/pad_hle.cpp Gamepad_FromAdapter) or "gc_adapter" (5)
    for (int p = 0; p < 4; p++)
        if (controllerType[p] == 0 || controllerType[p] == 5) return true;
    return false;
}

bool GcAdapter_StartFor(const char* familyId, const int controllerType[4])
{
    if (!GcAdapter_WantedFor(familyId, controllerType))
    {
        LOG_INFO("GC adapter: not used by this game ({}), not opened", familyId ? familyId : "no family");
        return false;
    }
    StartThread();
    return true;
}

bool GcAdapter_Open() { return s_open; }

bool GcAdapter_PortConnected(int port, bool* wireless)
{
    if (port < 0 || port > 3) return false;
    std::lock_guard g(s_lock);
    if (wireless) *wireless = s_port[port].wireless;
    return s_port[port].connected;
}

bool GcAdapter_Read(int port, GcAdapterPad& now, GcAdapterPad& origin)
{
    if (port < 0 || port > 3) return false;
    std::lock_guard g(s_lock);
    if (!s_port[port].connected) return false;
    now = s_port[port].now;
    origin = s_port[port].origin;
    return true;
}

void GcAdapter_SetRumble(int port, bool on)
{
    if (port < 0 || port > 3) return;
    if (on) s_rumbleWanted |= 1u << port;
    else s_rumbleWanted &= ~(1u << port);
}

// (any driver: one RecompArch can't read is still plugged in, and the game's log says why)
bool GcAdapter_Plugged() { return !Hid_Enumerate(kVendor, kProduct).empty() || !Usb_Enumerate(kVendor, kProduct).empty(); }
