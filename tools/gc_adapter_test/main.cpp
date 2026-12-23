// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_gc_adapter_test: which games may open the GameCube Controller Adapter
// (runtime/input/gc_adapter.cpp GcAdapter_WantedFor / GcAdapter_StartFor). The real
// gc_adapter.cpp is built with a made-up USB/HID layer (below) that counts every look for the
// adapter and every notice: a Saturn, PlayStation, Xbox or small-console game, and the hub with
// no game, must never look for it nor post its "driver" / "in use" notices; a GameCube/Wii game
// with a port on Auto or the adapter must (the made-up adapter is plugged in but can't be
// opened, so the "in use" notice comes). No device, no window. Exit code 0: every check passed.
#include "input/gc_adapter.h"
#include "notices.h"
#include "platform/hid.h"
#include "platform/usb.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// ---- the made-up layer under gc_adapter.cpp
namespace
{
std::atomic<int> s_looks{ 0 };      // Hid_Enumerate / Usb_Enumerate calls (the adapter's search)
std::atomic<int> s_opens{ 0 };      // Hid_Open / Usb_Open calls
std::atomic<bool> s_park{ false };  // the test is over: the adapter's thread sleeps for good
std::mutex s_noticeLock;
std::vector<std::string> s_notices; // titles of the notices posted
}   // namespace

std::vector<HidDeviceInfo> Hid_Enumerate(uint16_t, uint16_t)
{
    s_looks++;
    HidDeviceInfo d;
    d.path = "fake-hid-adapter";   // plugged in...
    return { d };
}
HidDevice* Hid_Open(const std::string&)
{
    s_opens++;
    return nullptr;                // ...but another program holds it
}
void Hid_Close(HidDevice*) {}
bool Hid_Write(HidDevice*, const uint8_t*, size_t) { return false; }
int Hid_Read(HidDevice*, uint8_t*, size_t, int) { return -1; }
std::vector<UsbDeviceInfo> Usb_Enumerate(uint16_t, uint16_t)
{
    s_looks++;
    return {};
}
UsbDevice* Usb_Open(const std::string&)
{
    s_opens++;
    return nullptr;
}
void Usb_Close(UsbDevice*) {}
bool Usb_Write(UsbDevice*, const uint8_t*, size_t) { return false; }
int Usb_Read(UsbDevice*, uint8_t*, size_t, int) { return -1; }
void Notice_Post(NoticeKind, const std::string& title, const std::string&)
{
    std::lock_guard g(s_noticeLock);
    s_notices.push_back(title);
}
void Log_Write(int, const std::string&) {}
void Platform_SleepMs(uint32_t)
{
    // (short, so the search runs again soon; parked once the test is over)
    do std::this_thread::sleep_for(std::chrono::milliseconds(10));
    while (s_park);
}

namespace
{
int s_failures = 0;
void Check(bool ok, const char* what)
{
    std::printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) s_failures++;
}
size_t NoticeCount()
{
    std::lock_guard g(s_noticeLock);
    return s_notices.size();
}
// gives a thread that was (wrongly) started time to look for the adapter
void Settle() { std::this_thread::sleep_for(std::chrono::milliseconds(200)); }

// config controllerN values (config.cpp kControllerTypes)
constexpr int kAuto = 0, kGameCube = 1, kWiiRemote = 2, kRealWiiRemote = 3, kNone = 4, kAdapter = 5, kGba = 6, kGbaEmu = 7;
}   // namespace

int main()
{
    const int allAuto[4] = { kAuto, kAuto, kAuto, kAuto };   // the default
    const int noAdapter[4] = { kGameCube, kNone, kGba, kGbaEmu };
    const int wiiOnly[4] = { kWiiRemote, kRealWiiRemote, kNone, kNone };
    const int port3Adapter[4] = { kGameCube, kNone, kAdapter, kNone };
    const int port4Auto[4] = { kNone, kNone, kNone, kAuto };

    // ---- the rule
    Check(GcAdapter_WantedFor("gc_wii", allAuto), "GameCube/Wii game, ports on Auto: wanted");
    Check(GcAdapter_WantedFor("gc_wii", port3Adapter), "GameCube/Wii game, port 3 on the adapter: wanted");
    Check(GcAdapter_WantedFor("gc_wii", port4Auto), "GameCube/Wii game, port 4 on Auto: wanted");
    Check(!GcAdapter_WantedFor("gc_wii", noAdapter), "GameCube/Wii game, no port on Auto or the adapter: not wanted");
    Check(!GcAdapter_WantedFor("gc_wii", wiiOnly), "GameCube/Wii game, Wii Remotes only: not wanted");
    Check(!GcAdapter_WantedFor("gc_wii", nullptr), "no port settings: not wanted");
    const char* others[] = { "saturn", "ps1", "ps2", "psp", "xbox", "x360", "dreamcast", "n64", "snes", "nes",
                             "gameboy", "nds", "genesis", "gc_wii_x", "GC_WII", "" };
    for (const char* id : others)
    {
        const std::string what = std::string("family '") + id + "' with ports on Auto / the adapter: not wanted";
        Check(!GcAdapter_WantedFor(id, allAuto) && !GcAdapter_WantedFor(id, port3Adapter), what.c_str());
    }
    Check(!GcAdapter_WantedFor(nullptr, allAuto), "no family (the hub without a game): not wanted");

    // ---- starting other families: the adapter is never looked for, no notice
    Check(!GcAdapter_StartFor("saturn", allAuto), "Saturn game (NiGHTS' case): not started");
    Check(!GcAdapter_StartFor("ps2", port3Adapter), "PlayStation 2 game, port 3 on the adapter: not started");
    Check(!GcAdapter_StartFor("x360", allAuto), "Xbox 360 game: not started");
    Check(!GcAdapter_StartFor(nullptr, allAuto), "hub without a game: not started");
    Check(!GcAdapter_StartFor("gc_wii", noAdapter), "GameCube/Wii game with no adapter port: not started");
    Settle();
    Check(s_looks == 0, "no search for the adapter before a GameCube/Wii game wants it");
    Check(s_opens == 0, "the adapter was never opened before a GameCube/Wii game wants it");
    Check(NoticeCount() == 0, "no adapter notice before a GameCube/Wii game wants it");

    // ---- a GameCube/Wii game with ports on Auto: searched, and the "in use" notice once
    Check(GcAdapter_StartFor("gc_wii", allAuto), "GameCube/Wii game, ports on Auto: started");
    for (int i = 0; i < 300 && NoticeCount() == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    Settle();   // (several more searches: the notice must still come only once)
    Check(s_looks > 0, "GameCube/Wii game: the adapter is looked for");
    Check(s_opens > 0, "GameCube/Wii game: the adapter is tried");
    {
        std::lock_guard g(s_noticeLock);
        Check(s_notices.size() == 1, "GameCube/Wii game: one adapter notice, not one per search");
        Check(!s_notices.empty() && s_notices[0] == "GameCube adapter in use", "GameCube/Wii game: the 'in use' notice");
    }

    s_park = true;   // (the adapter's thread is detached: it sleeps from here to the end)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    std::printf("%s (%d failed)\n", s_failures ? "FAILED" : "all passed", s_failures);
    return s_failures ? 1 : 0;
}
