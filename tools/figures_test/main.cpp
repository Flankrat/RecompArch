// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_figures_test: a player's own figure files on the emulated Skylanders portal and Disney
// Infinity base (runtime/ios/usb/figures.h), with made-up files: they go on with the hub's commands, the
// game reads them as they are, only what the game writes changes them, and they come off again. The
// game's side is the portal's and base's own answers to its block requests, without its USB transfers.
// Then the player's own names for Infinity figures (figure_names.h), and a real portal or base in place of
// the emulated one (real_portal.h), with a made-up one plugged in.
//
// Usage: recomparch_figures_test (no arguments). Prints each failed check; exits non-zero if any failed.
#include "ios/usb/emulated/infinity.h"
#include "ios/usb/emulated/skylander.h"
#include "ios/usb/figure_names.h"
#include "ios/usb/figures.h"
#include "ios/usb/real_portal.h"
#include "ios/usb/usb_compat.h"
#include "notices.h"
#include "platform/usb.h"
#include "../test_harness/test_harness.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace IOS::HLE::USB;
using Bytes = std::vector<uint8_t>;

// ---- what the linked runtime files need from the rest of the program
static std::vector<std::string> s_sent;   // what the game told the hub
void Platform_ParentSend(const std::string& line) { s_sent.push_back(line); }
static fs::path s_dir;                    // this run's own folder
fs::path Platform_UserDir() { return s_dir; }
void AudioOut_PushPortal(const int16_t*, uint32_t, uint32_t) {}
static std::vector<std::string> s_notices;
void Notice_Post(NoticeKind, const std::string& title, const std::string& text) { s_notices.push_back(title + ": " + text); }
static std::vector<UsbDeviceInfo> s_usb;  // Windows: the made-up devices, and the IDs last asked for
static std::pair<uint16_t, uint16_t> s_usbAsked;
std::vector<UsbDeviceInfo> Usb_Enumerate(uint16_t vendor, uint16_t product)
{
    s_usbAsked = { vendor, product };
    return s_usb;
}
uint8_t* g_base = nullptr;                // (guest memory: only the USB transfers use it)
void IOS::HLE::EmulationKernel::EnqueueIPCReply(const Request&, s32, s64, CoreTiming::FromThread) {}
u32 SystemTimers::SystemTimersManager::GetTicksPerSecond() const { return 1; }
Core::System& Core::System::GetInstance()
{
    static Core::System s;
    return s;
}
SkylanderPortal& Core::System::GetSkylanderPortal()
{
    static SkylanderPortal p;
    return p;
}
InfinityBase& Core::System::GetInfinityBase()
{
    static InfinityBase b;
    return b;
}

// ---- made-up files
static std::string U8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
static Bytes ReadAll(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(f), {});
}
static fs::path Make(const fs::path& name, const Bytes& data)
{
    const fs::path p = s_dir / name;
    std::ofstream f(p, std::ios::binary);
    f.write((const char*)data.data(), (std::streamsize)data.size());
    return p;
}
// Bytes that mean nothing: neither device looks into a file beyond what the checks below set
static Bytes Noise(size_t size, uint32_t seed)
{
    std::mt19937 rng(seed);
    Bytes b(size);
    for (uint8_t& x : b) x = (uint8_t)rng();
    return b;
}
// What the game said since the last call, when that was one thing ("" otherwise)
static std::string Said()
{
    const std::string s = s_sent.size() == 1 ? s_sent[0] : "";
    s_sent.clear();
    return s;
}
static void Put(Bytes& file, size_t block, const Bytes& data) { std::copy(data.begin(), data.end(), file.begin() + block * 16); }

// ---- Skylanders
constexpr size_t kSky = 0x400;

static Bytes SkyFile(uint16_t id, uint16_t var, uint32_t seed, size_t size = kSky)
{
    Bytes b = Noise(size, seed);
    b[0x10] = (uint8_t)id, b[0x11] = (uint8_t)(id >> 8);   // (which Skylander: written plainly in a file)
    b[0x1C] = (uint8_t)var, b[0x1D] = (uint8_t)(var >> 8);
    return b;
}
// What the game reads of the figure in the portal's own slot: all 64 blocks (empty: no figure there)
static Bytes SkyRead(uint8_t slot)
{
    auto& portal = Core::System::GetInstance().GetSkylanderPortal();
    for (int i = 0; i < 4; i++) portal.GetStatus();   // (a figure is "added" for a moment, then "ready")
    Bytes all;
    for (int b = 0; b < 64; b++)
    {
        uint8_t reply[64] = {};
        portal.QueryBlock(slot, (uint8_t)b, reply);
        if (reply[0] != 'Q' || reply[1] != (0x10 | slot) || reply[2] != b) return {};
        all.insert(all.end(), reply + 3, reply + 19);
    }
    return all;
}
static bool SkyWrite(uint8_t slot, uint8_t block, const Bytes& data)
{
    uint8_t reply[64] = {};
    Core::System::GetInstance().GetSkylanderPortal().WriteBlock(slot, block, data.data(), reply);
    return reply[0] == 'W' && reply[1] == (0x10 | slot);
}

static void SkylanderTests()
{
    const Bytes data = SkyFile(4, 0, 1);
    const fs::path file = Make("one.sky", data);
    CHECK(Figures_Command("skylander-load 3 " + U8(file)));
    CHECK(Said() == "@@hub figure skylander 3 Bash");
    CHECK(Figures_Shown(true)[3] == "Bash");
    CHECK(SkyRead(0) == data);            // (the portal's first free slot)
    CHECK(ReadAll(file) == data);         // going on the portal changes nothing

    // the game saves its progress: that block, at once, and nothing else (one near the start, one near the end)
    Bytes want = data;
    for (uint8_t block : { 9, 62 })
    {
        const Bytes progress = Noise(16, 100u + block);
        Put(want, block, progress);
        CHECK(SkyWrite(0, block, progress));
        CHECK(ReadAll(file) == want);
    }
    CHECK(SkyRead(0) == want);

    // the same file put on again, without Clear: with the progress, not as it was before
    CHECK(Figures_Command("skylander-load 3 " + U8(file)));
    CHECK(Said() == "@@hub figure skylander 3 Bash");
    CHECK(SkyRead(0) == want);

    CHECK(Figures_Command("skylander-clear 3"));
    CHECK(Said() == "@@hub figure skylander 3 -");
    CHECK(SkyRead(0).empty());
    CHECK(!SkyWrite(0, 9, Noise(16, 5)));  // nothing there: no write goes to the file
    CHECK(ReadAll(file) == want);
    CHECK(fs::remove(file));               // (Windows: only a closed file can be removed)

    // on and off without a word from the game: byte for byte the same, also a file with more behind the figure
    for (size_t size : { kSky, kSky + 100 })
    {
        const Bytes b = SkyFile(0xFFFF, 0x1234, 3, size);
        const fs::path p = Make("other.dump", b);
        CHECK(Figures_Command("skylander-load 0 " + U8(p)));
        CHECK(Said() == "@@hub figure skylander 0 Unknown (Id:65535 Var:4660)");
        CHECK(Figures_Command("skylander-clear 0"));
        s_sent.clear();
        CHECK(ReadAll(p) == b);
    }

    // refused files stay as they are, and none is made
    const Bytes small = Noise(kSky - 1, 4);
    const fs::path cut = Make("small.sky", small);
    CHECK(Figures_Command("skylander-load 0 " + U8(cut)));
    CHECK(Said() == "@@hub figure skylander 0 !the file is too small");
    CHECK(ReadAll(cut) == small);
    CHECK(Figures_Command("skylander-load 0 " + U8(s_dir / "none.sky")));
    CHECK(Said() == "@@hub figure skylander 0 !can't open the file (it may already be on the portal)");
    CHECK(!fs::exists(s_dir / "none.sky"));
}

// ---- Disney Infinity
constexpr size_t kInf = 0x140;
constexpr int kInfBlocks[5] = { 1, 4, 8, 12, 16 };   // the blocks of a file the game can ask for, as 0 to 4

// Whether the game reads this file's blocks of the figure with the number the base gave it
static bool InfReads(uint8_t figure, const Bytes& file)
{
    for (int b = 0; b < 5; b++)
    {
        std::array<uint8_t, 32> reply = {};
        Core::System::GetInstance().GetInfinityBase().QueryBlock(figure, (uint8_t)b, reply, 7);
        if (reply[0] != 0xAA || reply[1] != 0x12 || reply[2] != 7) return false;
        if (!std::equal(&reply[4], &reply[20], file.begin() + kInfBlocks[b] * 16)) return false;
    }
    return true;
}
static void InfWrite(uint8_t figure, uint8_t block, const Bytes& data)
{
    std::array<uint8_t, 32> reply = {};
    Core::System::GetInstance().GetInfinityBase().WriteBlock(figure, block, data.data(), reply, 7);
}
// The base tells the game of a change: which figure (its number), and whether it came or went
static bool InfChange(uint8_t& figure, bool& went)
{
    auto& base = Core::System::GetInstance().GetInfinityBase();
    if (!base.HasFigureBeenAddedRemoved()) return false;
    const std::array<uint8_t, 32> r = base.PopAddedRemovedResponse();
    figure = r[4], went = r[5] == 1;
    return r[0] == 0xAB;
}

static void InfinityTests()
{
    uint8_t n = 0xFF;
    bool went = true;
    const Bytes data = Noise(kInf, 11);
    const fs::path file = Make(fs::path(u8"my f\u00EFgure.bin"), data);
    CHECK(Figures_Command("infinity-load 3 " + U8(file)));
    CHECK(Said() == "@@hub figure infinity 3 my f\xC3\xAFgure.bin");   // the file's name: what is in it isn't looked at
    CHECK(Figures_Shown(false)[3] == "my f\xC3\xAFgure.bin");
    CHECK(LogContains("Infinity base") && !LogContains("gure.bin"));   // (the log never has the file's name)
    CHECK(InfChange(n, went) && !went);
    CHECK(InfReads(n, data));
    CHECK(ReadAll(file) == data);

    Bytes want = data;
    for (uint8_t block : { 0, 2, 4 })
    {
        const Bytes progress = Noise(16, 200u + block);
        Put(want, kInfBlocks[block], progress);
        InfWrite(n, block, progress);
        CHECK(ReadAll(file) == want);
    }
    CHECK(InfReads(n, want));

    // the same file put on again, without Clear: with the progress, and it stays in the file
    CHECK(Figures_Command("infinity-load 3 " + U8(file)));
    s_sent.clear();
    CHECK(InfChange(n, went) && went);
    CHECK(InfChange(n, went) && !went);
    CHECK(InfReads(n, want));

    CHECK(Figures_Command("infinity-clear 3"));
    CHECK(Said() == "@@hub figure infinity 3 -");
    CHECK(InfChange(n, went) && went);
    InfWrite(n, 2, Noise(16, 15));         // nothing there
    CHECK(ReadAll(file) == want);
    CHECK(fs::remove(file));

    // on and off without a word from the game; also names that would read as something else in a report
    for (const std::string name : { "plain", "!odd.bin", "-" })
    {
        const Bytes b = Noise(kInf + 50, 13);
        const fs::path p = Make(name, b);
        CHECK(Figures_Command("infinity-load 0 " + U8(p)));
        CHECK(Said() == "@@hub figure infinity 0 " + (name == "plain" ? name : "\"" + name + "\""));
        CHECK(Figures_Command("infinity-clear 0"));
        s_sent.clear();
        CHECK(ReadAll(p) == b);
    }

    const Bytes small = Noise(kInf - 1, 14);
    const fs::path cut = Make("small.bin", small);
    CHECK(Figures_Command("infinity-load 0 " + U8(cut)));
    CHECK(Said() == "@@hub figure infinity 0 !the file is too small");
    CHECK(ReadAll(cut) == small);
    CHECK(Figures_Command("infinity-load 0 " + U8(s_dir / "none.bin")));
    CHECK(Said() == "@@hub figure infinity 0 !can't open the file (it may already be on the base)");
    CHECK(!fs::exists(s_dir / "none.bin"));
}

static void NameTests()
{
    const Bytes data = Noise(kInf, 21);
    const fs::path file = Make("figure.bin", data);
    const std::string id = FigureNames_Id(file);
    CHECK(id.size() == 14);
    CHECK(FigureNames_Get(id).empty());
    CHECK(!fs::exists(s_dir / "infinity_names.txt"));   // (asking makes no file)
    CHECK(FigureNames_Set(id, "Gro\xC3\x9F  one"));
    CHECK(FigureNames_Get(id) == "Gro\xC3\x9F  one");
    CHECK(ReadAll(file) == data);                        // never in the figure's file

    // it follows the figure: another file name, and what the game wrote since
    Bytes played = data;
    Put(played, 8, Noise(16, 22));
    fs::remove(file);
    const fs::path moved = Make("renamed.bin", played);
    CHECK(FigureNames_Id(moved) == id && FigureNames_Get(FigureNames_Id(moved)) == "Gro\xC3\x9F  one");
    // another figure, one byte of the ID different, has its own
    Bytes other = data;
    other[6] ^= 1;
    const std::string id2 = FigureNames_Id(Make("other.bin", other));
    CHECK(id2 != id && FigureNames_Get(id2).empty());
    CHECK(FigureNames_Set(id2, "two\nlines\r"));
    CHECK(FigureNames_Get(id2) == "twolines" && FigureNames_Get(id) == "Gro\xC3\x9F  one");

    // no ID: nothing to keep a name for
    CHECK(FigureNames_Id(Make("zeros.bin", Bytes(kInf))).empty());
    CHECK(FigureNames_Id(Make("short.bin", Bytes(6, 1))).empty());
    CHECK(FigureNames_Id(s_dir / "none.bin").empty());
    CHECK(!FigureNames_Set("", "x") && !FigureNames_Set("not an ID at", "x") && !FigureNames_Set(id + "00", "x"));

    // a file edited by hand: other line ends and lines that say nothing
    WriteHostFile(s_dir / "infinity_names.txt", "\r\n" + id + " by hand\r\n" + id2 + "\nrubbish\n" + id2 + " \n");
    CHECK(FigureNames_Get(id) == "by hand" && FigureNames_Get(id2).empty());
    CHECK(FigureNames_Set(id, ""));                      // forgotten: the file's name shows again
    CHECK(FigureNames_Get(id).empty());
    CHECK(!LogContains("by hand") && !LogContains("Gro"));
}

// ---- a real portal or base (real_portal.h)
static bool Has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
static void Attribute(const fs::path& device, const char* name, const char* text) { WriteHostFile(device / name, std::string(text) + "\n"); }

static void RealPortalTests()
{
    using namespace RealPortal;
    CHECK(FromIds(0x1430, 0x0150) == Toy::Skylanders && FromIds(0x0e6f, 0x0129) == Toy::Infinity);
    CHECK(!FromIds(0x1430, 0x1f17) && !FromIds(0x0e6f, 0x0150));   // (an Xbox 360 portal, and the two mixed up)

    // using it: on the list, and the emulated one goes off; the other toy and other devices stay as they are
    std::string devices = "057e:0308";
    bool sky = true, inf = true;
    SetReal(Toy::Skylanders, true, devices, sky);
    CHECK(devices == "057e:0308,1430:0150" && !sky && inf);
    CHECK(InUse(Toy::Skylanders, devices) && !InUse(Toy::Infinity, devices));
    SetReal(Toy::Infinity, true, devices, inf);
    CHECK(!inf && InUse(Toy::Infinity, devices) && InUse(Toy::Skylanders, devices));
    // letting it go turns nothing else on
    SetReal(Toy::Skylanders, false, devices, sky);
    CHECK(!sky && !InUse(Toy::Skylanders, devices) && InUse(Toy::Infinity, devices) && Has(devices, "057e:0308"));
    // the emulated one on: the real one is let go; off: a real one in use stays
    SetEmulated(Toy::Infinity, true, devices, inf);
    CHECK(inf && devices == "057e:0308");
    SetReal(Toy::Skylanders, true, devices, sky);
    SetEmulated(Toy::Skylanders, false, devices, sky);
    CHECK(!sky && InUse(Toy::Skylanders, devices));
    // a list written by hand is only rewritten when it has to change
    devices = "057E:0308 , 1430:0150";
    sky = true;
    SetReal(Toy::Skylanders, true, devices, sky);
    CHECK(devices == "057E:0308 , 1430:0150" && !sky);

    // what the player reads: nothing when none is there or it is ready
    CHECK(Advice(Toy::Skylanders, {}).empty());
    CHECK(Advice(Toy::Skylanders, { true, true, "WinUSB" }).empty());
#ifdef _WIN32
    s_usb = { { "", "HidUsb" } };
    Found f = Look(Toy::Skylanders);
    CHECK(f.plugged && !f.ready && f.driver == "HidUsb");
    CHECK(s_usbAsked == std::make_pair(uint16_t(0x1430), uint16_t(0x0150)));
    CHECK(Has(Advice(Toy::Skylanders, f), "has the HidUsb driver") && Has(Advice(Toy::Skylanders, f), "isn't tested with RecompArch"));
    s_usb = { { "", "HidUsb" }, { "path", "WINUSB" } };
    f = Look(Toy::Infinity);
    CHECK(f.plugged && f.ready && s_usbAsked == std::make_pair(uint16_t(0x0e6f), uint16_t(0x0129)));
    s_usb = { { "", "" } };
    CHECK(Has(Advice(Toy::Infinity, Look(Toy::Infinity)), "Disney Infinity base has no driver"));
    s_usb.clear();
    CHECK(!Look(Toy::Skylanders).plugged);
    s_usb = { { "", "HidUsb" } };   // (for the notices below)
    const char* says = "WinUSB";
#else
    // the system's folders, made up: a mouse, a hub's interface without IDs, and a portal as the 12th device of bus 3
    const fs::path sys = s_dir / "usb" / "devices", nodes = s_dir / "usb" / "nodes";
    CHECK(!LookIn(Toy::Skylanders, sys, nodes).plugged);   // (no such folder)
    Attribute(sys / "1-1", "idVendor", "046d"), Attribute(sys / "1-1", "idProduct", "0150");
    fs::create_directories(sys / "1-0:1.0");
    CHECK(!LookIn(Toy::Skylanders, sys, nodes).plugged);
    Attribute(sys / "3-2", "idVendor", "1430"), Attribute(sys / "3-2", "idProduct", "0150");
    Attribute(sys / "3-2", "busnum", "3"), Attribute(sys / "3-2", "devnum", "12");
    CHECK(LookIn(Toy::Skylanders, sys, nodes).plugged && !LookIn(Toy::Skylanders, sys, nodes).ready);   // (no node to open)
    CHECK(Has(Advice(Toy::Skylanders, LookIn(Toy::Skylanders, sys, nodes)), "udev rule"));
    WriteHostFile(nodes / "003" / "012", "");
    CHECK(LookIn(Toy::Skylanders, sys, nodes).ready);
    CHECK(!LookIn(Toy::Infinity, sys, nodes).plugged);
    if (geteuid() != 0)   // (root may open everything)
    {
        fs::permissions(nodes / "003" / "012", fs::perms::owner_read);
        CHECK(LookIn(Toy::Skylanders, sys, nodes).plugged && !LookIn(Toy::Skylanders, sys, nodes).ready);
    }
    fs::remove(nodes / "003" / "012");
    setenv("RECOMP_USB_FOLDER", (s_dir / "usb").c_str(), 1);   // (never the computer's own devices)
    const char* says = "udev rule";
#endif

    // the game couldn't open it: said once each, and nothing about other devices
    OpenFailed(0x057e, 0x0308);
    CHECK(s_notices.empty());
    OpenFailed(0x1430, 0x0150), OpenFailed(0x1430, 0x0150);
    CHECK(s_notices.size() == 1 && Has(s_notices[0], "Skylanders portal") && Has(s_notices[0], says));
#ifdef _WIN32
    s_usb = { { "path", "WinUSB" } };
#endif
    OpenFailed(0x0e6f, 0x0129);   // (ready, or none there any more: another reason)
    CHECK(s_notices.size() == 2 && Has(s_notices[1], "Disney Infinity base couldn't be opened. Close other programs"));
}

int main()
{
    // (a folder of its own each run: two runs at once don't meet)
    std::random_device rd;
    s_dir = FreshTestRoot("recomparch_figures_test_" + std::to_string(rd()) + std::to_string(rd()));
    CHECK(fs::is_directory(s_dir));
    SkylanderTests();
    InfinityTests();
    NameTests();
    RealPortalTests();
    CHECK(!Figures_Command("skylander-create 0 x"));   // (only on and off)
    // what the log has of a command: no name or folder of a file
    CHECK(Figures_ForLog("skylander-load 12 C:\\my toys\\a b.sky") == "skylander-load 12 <file>");
    CHECK(Figures_ForLog("infinity-load 3 /home/me/x.bin") == "infinity-load 3 <file>");
    CHECK(Figures_ForLog("infinity-clear 3") == "infinity-clear 3" && Figures_ForLog("pause") == "pause");
    std::error_code ec;
    fs::remove_all(s_dir, ec);
    return TestSummary();
}
