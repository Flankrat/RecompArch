// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_figures_test: a player's own figure files on the emulated Skylanders portal and Disney
// Infinity base (runtime/ios/usb/figures.h), with made-up files: they go on with the hub's commands, the
// game reads them as they are, only what the game writes changes them, and they come off again. The
// game's side is the portal's and base's own answers to its block requests, without its USB transfers.
// Then the player's own names for Infinity figures (figure_names.h), and a real portal or base in place of
// the emulated one (real_portal.h), with a made-up one plugged in.
//
// Usage: recomparch_figures_test (no arguments; it starts itself with --write-until-killed). Prints each failed check; exits non-zero if any failed.
#include "cpu/cpu.h"
#include "ios/usb/emulated/infinity.h"
#include "ios/usb/emulated/skylander.h"
#include "ios/usb/figure_names.h"
#include "ios/usb/figures.h"
#include "ios/usb/libusb_device.h"
#include "ios/usb/real_portal.h"
#include "ios/usb/usb_compat.h"
#include "ios/usb/usb_utils.h"

#include "kernel/pause_gate.h"
#include "notices.h"
#include "platform/platform.h"
#include "platform/usb.h"
#include "made_up_libusb.h"
#include "../test_harness/test_harness.h"
#include <libusb.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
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
static std::vector<std::string> s_notices;   // what the player was told over the game
void Notice_Post(NoticeKind, const std::string& title, const std::string& text) { s_notices.push_back(title + ": " + text); }
static std::vector<UsbDeviceInfo> s_usb;  // Windows: the made-up devices, and the IDs last asked for
static std::pair<uint16_t, uint16_t> s_usbAsked;
std::vector<UsbDeviceInfo> Usb_Enumerate(uint16_t vendor, uint16_t product)
{
    s_usbAsked = { vendor, product };
    return s_usb;
}
static bool s_usbDk = false;
bool Usb_HasUsbDk() { return s_usbDk; }
namespace DolphinConfig
{
const Info<bool> MAIN_USB_PASSTHROUGH_DISGUISE_PLAYSTATION_AS_WII{ [](int) { return true; }, 0 };
}

std::atomic<bool> g_pauseRequested{ false };
static std::atomic<uint32_t> s_speed{ 100 };   // the game's speed in percent
uint32_t Timebase_Speed() { return s_speed; }
void Timebase_SetSpeed(uint32_t percent) { s_speed = percent; }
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
// Bytes that mean nothing
static Bytes Noise(size_t size, uint32_t seed)
{
    std::mt19937 rng(seed);
    Bytes b(size);
    for (uint8_t& x : b) x = (uint8_t)rng();
    return b;
}
// A figure's bytes: meaningless too, but laid out as a tag's are, with the access bits that end each sector
static Bytes Tag(size_t size, uint32_t seed)
{
    Bytes b = Noise(size, seed);
    for (size_t at = 0x36; at < 0x400 && at + 3 <= size; at += 0x40) b[at] = 0x7F, b[at + 1] = 0x0F, b[at + 2] = 0x08;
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
    Bytes b = Tag(size, seed);
    b[0x10] = (uint8_t)id, b[0x11] = (uint8_t)(id >> 8);   // (which Skylander: written plainly in a file)
    b[0x1C] = (uint8_t)var, b[0x1D] = (uint8_t)(var >> 8);
    return b;
}
// The portal tells of figures that came and went one step at a time, each time it is asked
static void SkySettle() { for (int i = 0; i < 16; i++) Core::System::GetInstance().GetSkylanderPortal().GetStatus(); }
// What the game reads of the figure in the portal's own slot: all 64 blocks (empty: no figure there)
static Bytes SkyRead(uint8_t slot)
{
    auto& portal = Core::System::GetInstance().GetSkylanderPortal();
    SkySettle();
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
    SkySettle();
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
    CHECK(Said() == "@@hub figure skylander 0 !can't open the file for reading and writing");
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
    const Bytes data = Tag(kInf, 11);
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
        const Bytes b = Tag(kInf + 50, 13);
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
    CHECK(Said() == "@@hub figure infinity 0 !can't open the file for reading and writing");
    CHECK(!fs::exists(s_dir / "none.bin"));
}

// ---- one file, one slot; and a figure that comes off only writes what the game changed
static void Give(const std::string& kind, int slot, const fs::path& file) { Figures_Command(kind + "-load " + std::to_string(slot) + " " + U8(file)); }
static void Take(const std::string& kind, int slot) { Figures_Command(kind + "-clear " + std::to_string(slot)); }
static bool SaidThat(const char* part)
{
    const std::string s = Said();
    if (s.find(part) != std::string::npos) return true;
    std::printf("said: \"%s\"\n", s.c_str());
    return false;
}

static void InfSettle()
{
    uint8_t n;
    bool went;
    while (InfChange(n, went)) {}
}

static void OneFileOneSlotTests()
{
    InfSettle();
    Bytes want = SkyFile(4, 0, 31);
    const fs::path file = Make("twice.sky", want);
    Give("skylander", 0, file);
    s_sent.clear();
    // under every name it has
    std::vector<fs::path> names = { file, s_dir / "." / "twice.sky" };
    std::error_code ec;
    fs::create_hard_link(file, s_dir / "hard.sky", ec);
    if (!ec) names.push_back(s_dir / "hard.sky");
    fs::create_symlink(file, s_dir / "soft.sky", ec);   // (Windows: only with a right most players don't have)
    if (!ec) names.push_back(s_dir / "soft.sky");
    for (const fs::path& name : names)
    {
        Give("skylander", 1, name);
        CHECK(SaidThat("skylander 1 !this file is already on another slot"));
    }
    CHECK(SkyRead(1).empty());
    const Bytes progress = Noise(16, 32);
    Put(want, 9, progress);
    CHECK(SkyWrite(0, 9, progress));
    Take("skylander", 0), Take("skylander", 1);
    CHECK(ReadAll(file) == want);          // (the second slot's copy, without the progress, went over it before)
    s_sent.clear();
    // off the portal, it may go anywhere
    Give("skylander", 1, file);
    CHECK(SaidThat("skylander 1 Bash"));
    Take("skylander", 1);
    // the same figure in another file is the player's business
    const fs::path copy = Make("copy.sky", want);
    Give("skylander", 0, file), Give("skylander", 1, copy);
    CHECK(s_sent.size() >= 2 && s_sent.back() == "@@hub figure skylander 1 Bash");
    Take("skylander", 0), Take("skylander", 1);
    s_sent.clear();

    uint8_t n = 0xFF, m = 0xFF;
    bool went = true;
    Bytes inf = Tag(kInf, 33);
    const fs::path figure = Make("twice.bin", inf);
    Give("infinity", 3, figure);
    CHECK(InfChange(n, went) && !went);
    s_sent.clear();
    Give("infinity", 6, figure);
    CHECK(SaidThat("infinity 6 !this file is already on another slot"));
    CHECK(!InfChange(m, went));
    Put(inf, kInfBlocks[2], progress);
    InfWrite(n, 2, progress);
    Take("infinity", 3), Take("infinity", 6);
    CHECK(ReadAll(figure) == inf);
    InfSettle();
    s_sent.clear();

    // a backup put back while the figure is on, and the game writes nothing more: it stays
    const Bytes backup = SkyFile(4, 0, 34), infBackup = Tag(kInf, 35);
    Give("skylander", 0, file), Give("infinity", 3, figure);
    CHECK(InfChange(n, went) && !went);
    CHECK(SkyWrite(0, 9, Noise(16, 36)));
    InfWrite(n, 2, Noise(16, 37));
    Make("twice.sky", backup), Make("twice.bin", infBackup);
    Take("skylander", 0), Take("infinity", 3);
    CHECK(ReadAll(file) == backup && ReadAll(figure) == infBackup);
    InfSettle();
    s_sent.clear();
}

// ---- files that are no figure: refused, and never written
static void NoFigureTests()
{
    std::string line = "This is a shopping list and no figure at all.\r\n", text;
    while (text.size() < 40000) text += line;
    const Bytes noise = Noise(kSky, 41);
    const std::pair<const char*, Bytes> files[] = {
        { "list.txt", Bytes(text.begin(), text.end()) }, { "short list.txt", Bytes(text.begin(), text.begin() + 1500) },
        { "noise.bin", noise }, { "zeros.bin", Bytes(kSky) }, { "ones.bin", Bytes(kSky, 0xFF) }, { "big.bin", Tag(5000, 42) } };
    for (const auto& [name, data] : files)
        for (const char* kind : { "skylander", "infinity" })
        {
            const fs::path file = Make(name, data);
            Give(kind, 0, file);
            CHECK(SaidThat("0 !this doesn't look like a figure file"));
            SkyWrite(0, 9, Noise(16, 43));
            Take(kind, 0);
            s_sent.clear();
            CHECK(ReadAll(file) == data);
        }
    // other access bits than Tag's, three different groups of them: also a figure. One bit wrong: none
    for (uint8_t last : { 0x42, 0x43 })
    {
        Bytes b = SkyFile(4, 0, 45);
        for (size_t at = 0x36; at < kSky; at += 0x40) b[at] = 0xDE, b[at + 1] = 0x1B, b[at + 2] = last;
        const fs::path file = Make("access.sky", b);
        Give("skylander", 0, file);
        CHECK(SaidThat(last == 0x42 ? "skylander 0 Bash" : "0 !this doesn't look like a figure file"));
        Take("skylander", 0);
        s_sent.clear();
        CHECK(ReadAll(file) == b);
    }
    // a tag's dump whose sector ends weren't read (all 0 or all FF there) is one
    for (uint8_t blank : { 0x00, 0xFF })
    {
        Bytes b = SkyFile(4, 0, 44);
        for (size_t at = 0x30; at < kSky; at += 0x40) std::fill(b.begin() + at, b.begin() + at + 16, blank);
        Give("skylander", 0, Make("unread.sky", b));
        CHECK(SaidThat("skylander 0 Bash"));
        Take("skylander", 0);
        s_sent.clear();
    }
}

// ---- a write that fails: said, the old file stays whole, and the progress isn't given up
static bool HubTold(const char* part)
{
    return std::any_of(s_sent.begin(), s_sent.end(), [&](const std::string& s) { return s.find(part) != std::string::npos; });
}
static void FailedWriteTests()
{
    const Bytes data = SkyFile(4, 0, 51);
    Bytes want = data;
    const fs::path file = Make("full.sky", data), beside = s_dir / "full.sky.tmp";
#ifndef _WIN32
    fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read);
    const fs::perms perms = fs::status(file).permissions();
#endif
    Give("skylander", 2, file);
    s_sent.clear(), s_notices.clear();
    fs::create_directory(beside);           // (nothing can be written beside the file: as with a full disk)
    for (uint8_t block : { 9, 10 })
    {
        const Bytes progress = Noise(16, 52u + block);
        Put(want, block, progress);
        CHECK(SkyWrite(0, block, progress));
        CHECK(ReadAll(file) == data);       // whole, as it was
    }
    CHECK(s_notices.size() == 1 && s_notices[0].find("couldn't be saved") != std::string::npos);   // (once, not for each block)
    CHECK(s_notices.size() == 1 && s_notices[0].find("full.sky") == std::string::npos);            // (a notice goes to the log)
    CHECK(HubTold("figure skylander 2 !"));
    CHECK(SkyRead(0) == want);              // the game goes on with it
    s_sent.clear();
    Take("skylander", 2);                   // not taken off without a word
    CHECK(HubTold("figure skylander 2 !") && !HubTold("figure skylander 2 -"));
    CHECK(Figures_Shown(true)[2] == "Bash" && SkyRead(0) == want);
    CHECK(fs::is_directory(beside) && fs::remove(beside));   // (the folder wasn't touched)
    s_sent.clear();
    Take("skylander", 2);                   // room again: the progress goes into the file
    CHECK(HubTold("figure skylander 2 -") && ReadAll(file) == want && !fs::exists(beside));
#ifndef _WIN32
    CHECK(fs::status(file).permissions() == perms);
#endif

    // still no room, and the player takes it off all the same: the file as it was
    uint8_t n = 0xFF;
    bool went = true;
    const Bytes inf = Tag(kInf, 55);
    const fs::path figure = Make("full.bin", inf);
    Give("infinity", 3, figure);
    CHECK(InfChange(n, went) && !went);
    s_notices.clear();
    fs::create_directory(s_dir / "full.bin.tmp");
    InfWrite(n, 2, Noise(16, 56));
    CHECK(s_notices.size() == 1);
    s_sent.clear();
    Take("infinity", 3);
    CHECK(!InfChange(n, went) && !HubTold("infinity 3 -"));
    Take("infinity", 3);
    CHECK(HubTold("infinity 3 -") && InfChange(n, went) && went);
    CHECK(ReadAll(figure) == inf);
    fs::remove(s_dir / "full.bin.tmp");
    CHECK(s_notices.size() == 2);          // (the failed write, and that it stays on)
    s_sent.clear();

    // a write that works again is told too, and one the game repeats changes nothing on the disk
    const fs::path again = Make("again.sky", data);
    Give("skylander", 0, again);
    s_notices.clear();
    fs::create_directory(s_dir / "again.sky.tmp");
    CHECK(SkyWrite(0, 9, Noise(16, 59)));
    fs::remove(s_dir / "again.sky.tmp");
    CHECK(SkyWrite(0, 10, Noise(16, 60)));
    CHECK(s_notices.size() == 2 && s_notices[1].find("is saved now") != std::string::npos);
    CHECK(!s_sent.empty() && s_sent.back() == "@@hub figure skylander 0 !");   // (the hub's window takes the problem away)
    Bytes both = data;
    Put(both, 9, Noise(16, 59)), Put(both, 10, Noise(16, 60));
    CHECK(ReadAll(again) == both);
    Make("again.sky", data);
    CHECK(SkyWrite(0, 10, Noise(16, 60)));
    CHECK(ReadAll(again) == data);
    Take("skylander", 0);
    s_sent.clear();

    // a figure that came off may still be read for a moment, but no late write reaches the file
    Give("skylander", 0, again);
    Core::System::GetInstance().GetSkylanderPortal().GetStatus();
    Take("skylander", 0);
    uint8_t late[64] = {};
    int taken = 0;
    for (int i = 0; i < 8; i++)            // (at every step the portal goes through)
    {
        Core::System::GetInstance().GetSkylanderPortal().GetStatus();
        Core::System::GetInstance().GetSkylanderPortal().WriteBlock(0, 9, Noise(16, 65).data(), late);
        taken += late[1] == 0x10;
    }
    CHECK(taken > 0);                      // (it still answers for the figure)
    CHECK(ReadAll(again) == data);
    s_sent.clear();

    // on and off twice while the game doesn't ask (it is paused): the portal is empty then
    SkySettle();
    for (int i = 0; i < 2; i++) Give("skylander", 0, again), Take("skylander", 0);
    CHECK(SkyRead(0).empty() && SkyRead(1).empty());
    s_sent.clear();

    // more behind the figure's bytes stays there
    Bytes tail = SkyFile(4, 0, 57, kSky + 100);
    const fs::path longer = Make("longer.sky", tail);
    Give("skylander", 0, longer);
    Put(tail, 9, Noise(16, 58));
    CHECK(SkyWrite(0, 9, Noise(16, 58)));
    Take("skylander", 0);
    CHECK(ReadAll(longer) == tail);
    s_sent.clear();
}

// ---- the game is stopped (Figures_FinishSaves): a save on its way gets through, and one that failed is tried again
static int64_t FinishMs(uint32_t limit)
{
    const auto start = std::chrono::steady_clock::now();
    Figures_FinishSaves(limit);
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
}
static void StopTests()
{
    using namespace std::chrono_literals;
    const Bytes data = SkyFile(4, 0, 81);
    Bytes want = data;
    const fs::path file = Make("stopped.sky", data);
    Give("skylander", 0, file);
    SkySettle();
    CHECK(FinishMs(5000) < 1000);           // nothing was written: nothing to wait for

    // the program ends right after it returns, so the file is looked at then: all of the save's blocks are in it
    std::atomic<int> written = 0;
    std::thread game([&] {
        for (int block : { 8, 9, 10, 12, 13, 14, 16, 17, 18, 20, 21, 22 })
        {
            Core::System::GetInstance().GetSkylanderPortal().GetStatus();
            uint8_t reply[64] = {};
            Core::System::GetInstance().GetSkylanderPortal().WriteBlock(0, (uint8_t)block, Noise(16, 82u + block).data(), reply);
            written++;
            std::this_thread::sleep_for(20ms);
        }
    });
    while (!written) std::this_thread::sleep_for(1ms);
    Figures_FinishSaves(20000);
    const Bytes left = ReadAll(file);
    game.join();
    for (int block : { 8, 9, 10, 12, 13, 14, 16, 17, 18, 20, 21, 22 }) Put(want, block, Noise(16, 82u + block));
    CHECK(left == want);

    // a game that never stops writing doesn't hold it up for longer than the limit
    std::atomic<bool> stop = false;
    written = 0;
    std::thread hangs([&] {
        const auto end = std::chrono::steady_clock::now() + 8s;
        for (uint8_t round = 0; !stop && std::chrono::steady_clock::now() < end; round++)
        {
            uint8_t reply[64] = {};
            Core::System::GetInstance().GetSkylanderPortal().WriteBlock(0, 9, Bytes(16, round).data(), reply);
            written++;
            std::this_thread::sleep_for(5ms);
        }
    });
    while (!written) std::this_thread::sleep_for(1ms);
    const int64_t took = FinishMs(400);
    stop = true;
    hangs.join();
    CHECK(took >= 400 && took < 4000);
    Take("skylander", 0);

    // the last write failed (a full disk), there is room again, and the game writes no more
    const Bytes inf = Tag(kInf, 83), progress = Noise(16, 84);
    const fs::path figure = Make("stopped.bin", inf);
    uint8_t n = 0xFF;
    bool went = true;
    InfSettle();
    Give("infinity", 3, figure);
    CHECK(InfChange(n, went) && !went);
    fs::create_directory(s_dir / "stopped.bin.tmp");
    InfWrite(n, 2, progress);
    CHECK(ReadAll(figure) == inf);
    fs::remove(s_dir / "stopped.bin.tmp");
    Figures_FinishSaves(1500);
    Bytes saved = inf;
    Put(saved, kInfBlocks[2], progress);
    CHECK(ReadAll(figure) == saved);
    Take("infinity", 3);
    InfSettle();
    s_sent.clear();
}

// ---- the same, with the game paused in the middle of a save, or slowed down so far that a block takes 0.4 s
static void StopHeldTests()
{
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    const int blocks[] = { 8, 9, 10, 12, 13, 14, 16, 17, 18, 20, 21, 22 };
    for (const bool paused : { true, false })
    {
        const Bytes data = SkyFile(4, 0, 91);
        const fs::path file = Make("held.sky", data);
        Give("skylander", 0, file);
        SkySettle();
        g_pauseRequested = g_pauseLifted = false;
        s_speed = paused ? 100 : 5;
        std::atomic<int> written = 0;
        std::atomic<bool> stop = false;
        std::thread game([&] {
            // a block every 20 ms of the game's time, which stands still or goes slowly as it is told
            double time = 0;
            auto last = Clock::now();
            while (!stop && written < 12)
            {
                // (nothing is written while it is paused, also when a block is due: a game that stands still doesn't. Without
                // this the block after the pause could still come, and the test could pass with the pause left in place)
                if (!Pause_Holds() && time >= written * 20.0)
                {
                    const int block = blocks[written];
                    uint8_t reply[64] = {};
                    Core::System::GetInstance().GetSkylanderPortal().WriteBlock(0, (uint8_t)block, Noise(16, 92u + block).data(), reply);
                    written++;
                }
                std::this_thread::sleep_for(2ms);
                const auto now = Clock::now();
                if (!Pause_Holds()) time += std::chrono::duration<double, std::milli>(now - last).count() * s_speed / 100;
                last = now;
            }
        });
        while (written < (paused ? 5 : 2)) std::this_thread::sleep_for(1ms);
        g_pauseRequested = paused;
        if (paused) std::this_thread::sleep_for(500ms);   // (longer than a game is quiet within a save)
        Figures_FinishSaves(20000);
        const Bytes left = ReadAll(file);
        stop = true;
        game.join();
        Bytes want = data;
        for (int block : blocks) Put(want, block, Noise(16, 92u + block));
        CHECK(left == want);
        Take("skylander", 0);
        s_sent.clear();
    }
    // a game that has written to no figure stays paused, and slow
    g_pauseLifted = false;
    g_pauseRequested = true;
    s_speed = 5;
    Give("skylander", 0, Make("held.sky", SkyFile(4, 0, 91)));
    Figures_FinishSaves(1500);
    CHECK(Pause_Holds() && s_speed == 5);
    Take("skylander", 0);
    g_pauseRequested = false;
    s_speed = 100;
    s_sent.clear();
}

// ---- a game that saves all the time and is killed at any moment: the file is whole, old or new
// The one that is killed: it writes the round's number into two blocks, one after the other, until it goes
static int Writer(const fs::path& file, int ms)
{
    Give("skylander", 0, file);
    SkySettle();
    std::thread([ms] {
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
#ifdef _WIN32
        TerminateProcess(GetCurrentProcess(), 9);
#else
        raise(SIGKILL);
#endif
    }).detach();
    for (uint8_t round = 1;; round++)
        for (uint8_t block : { 9, 10 })
            if (!SkyWrite(0, block, Bytes(16, round))) return 1;
}
static void KillTests(const std::string& self)
{
    const Bytes data = SkyFile(4, 0, 71);
    int moved = 0;
    for (int i = 0; i < 24; i++)
    {
        const fs::path file = Make("killed.sky", data);
        std::string run = "\"" + self + "\" --write-until-killed \"" + U8(file) + "\" " + std::to_string(20 + i * 7);
#ifdef _WIN32
        run = "\"" + run + " > nul\"";
#else
        run += " > /dev/null";
#endif
        CHECK(std::system(run.c_str()) != 0);
        const Bytes now = ReadAll(file);
        CHECK(now.size() == data.size());
        if (now.size() != data.size()) continue;
        const uint8_t a = now[9 * 16], b = now[10 * 16];
        Bytes want = data;
        if (now != data)
        {
            moved++;
            Put(want, 9, Bytes(16, a));
            if (now[10 * 16 + 1] == b) Put(want, 10, Bytes(16, b));
            CHECK(now == want && (a == b || (uint8_t)(b + 1) == a || a == 1));
        }
        Give("skylander", 0, file);         // and it goes on the portal again
        CHECK(SaidThat("skylander 0 Bash"));
        Take("skylander", 0);
        s_sent.clear();
        fs::remove(s_dir / "killed.sky.tmp");
    }
    CHECK(moved >= 12);                     // (the kills came while it was writing)
}

// ---- the hub's thread puts figures on and off while the game's thread asks (the thread checker looks at this one)
static void ThreadTests()
{
    const fs::path a = Make("a.bin", Tag(kInf, 61)), b = Make("b.sky", SkyFile(4, 0, 62));
    std::thread hub([&] {
        for (int i = 0; i < 100; i++) Give("infinity", i % 9, a), Give("skylander", i % 16, b), Take("infinity", i % 9), Take("skylander", i % 16);
    });
    int came = 0, gone = 0;
    for (int i = 0; i < 20000; i++)
    {
        uint8_t n;
        bool went;
        if (InfChange(n, went)) (went ? gone : came)++;
        std::array<uint8_t, 32> reply = {};
        auto& base = Core::System::GetInstance().GetInfinityBase();
        base.GetPresentFigures(1, reply);
        uint8_t sky[64] = {};
        auto& portal = Core::System::GetInstance().GetSkylanderPortal();
        portal.GetStatus();
        portal.QueryBlock(0, 8, sky);
        if (came) base.QueryBlock(n, 1, reply, 1);
    }
    hub.join();
    uint8_t n;
    bool went;
    while (InfChange(n, went)) (went ? gone : came)++;
    CHECK(came == 100 && gone == 100);
    s_sent.clear();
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
    // (the drivers libusb can use; UsbDk works beside any)
    s_usb = { { "", "libusbK" } };
    CHECK(Look(Toy::Skylanders).ready);
    s_usb = { { "", "HidUsb" } };
    s_usbDk = true;
    CHECK(Look(Toy::Skylanders).ready && Advice(Toy::Skylanders, Look(Toy::Skylanders)).empty());
    s_usbDk = false;
    CHECK(!Look(Toy::Skylanders).ready);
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

    // the game's side: a device is opened when the game asks for it. The first failure of each toy is told, once
    s_notices.clear();
    auto device = [](uint16_t vendor, uint16_t product) {
        g_usb.vendor = vendor, g_usb.product = product;
        g_usb.calls.clear();
        libusb_device_descriptor d;
        libusb_get_device_descriptor(MadeUpUsb_Device(), &d);
        return std::make_unique<LibusbDevice>(MadeUpUsb_Device(), d);
    };
    // what was asked of libusb. (On a Mac the system's driver is never taken off, libusb_device.cpp ClaimAllInterfaces, so none is given back)
    const auto called = [](std::vector<std::string> want) {
#ifdef __APPLE__
        std::erase_if(want, [](const std::string& c) { return c.starts_with("detach") || c.starts_with("attach"); });
#endif
        return g_usb.calls == want;
    };
    g_usb.openFails = LIBUSB_ERROR_ACCESS;
    CHECK(!device(0x057e, 0x0308)->Attach());
    CHECK(s_notices.empty());              // (nothing about other devices)
    CHECK(!device(0x1430, 0x0150)->Attach());
    CHECK(s_notices.size() == 1 && Has(s_notices[0], "Skylanders portal") && Has(s_notices[0], says) && Has(s_notices[0], kGuide));
    CHECK(!device(0x1430, 0x0150)->Attach());
    CHECK(s_notices.size() == 1);
    g_usb.openFails = 0;
#ifdef _WIN32
    s_usb = { { "path", "WinUSB" } };
#endif
    g_usb.claimFails = LIBUSB_ERROR_BUSY;  // (opened, but another program has it: ready, so another reason)
    CHECK(!device(0x0e6f, 0x0129)->Attach());
    CHECK(s_notices.size() == 2 && Has(s_notices[1], "Disney Infinity base couldn't be opened. Close other programs"));
    CHECK(called({ "open", "detach 0", "attach 0", "close" }));   // (and it is given back)
    g_usb.claimFails = 0;

    // opened, and given back when nobody holds it any more: the system's driver after the claims are gone
    g_usb.interfaces = 2;
    {
        auto d = device(0x1430, 0x0150);
        CHECK(g_usb.calls.empty());        // (found, not opened)
        CHECK(d->Attach() && d->Attach());
        CHECK(called({ "open", "detach 0", "claim 0", "detach 1", "claim 1" }));
        g_usb.calls.clear();
    }
    CHECK(called({ "release 0", "release 1", "attach 0", "attach 1", "close" }));
    // no driver was on it: none is put on
    g_usb.systemDriver = false;
    {
        auto d = device(0x1430, 0x0150);
        CHECK(d->Attach());
        g_usb.calls.clear();
    }
    CHECK(called({ "release 0", "release 1", "close" }));
    g_usb.systemDriver = true;
#ifdef __linux__
    // Stop ends the program without closing anything: the last thing it does gives the device back
    {
        auto d = device(0x1430, 0x0150);
        CHECK(d->Attach());
        g_usb.calls.clear();
        void (*last)() = g_platformAtEnd.exchange(nullptr);
        CHECK(last != nullptr);
        if (last) last();
        CHECK(called({ "release 0", "attach 0", "release 1", "attach 1" }));
    }
    LibusbDevice::GiveAllBack();           // (nothing is open: nothing to do)
#endif

    // a Santroller is only touched when it, or a Wii instrument it turns into, was chosen
    CHECK(!USBUtils::IsSantrollerChosen({}) && !USBUtils::IsSantrollerChosen({ { 0x1430, 0x0150 }, { 0x057e, 0x0308 } }));
    CHECK(USBUtils::IsSantrollerChosen({ { 0x1209, 0x2882 } }) && USBUtils::IsSantrollerChosen({ { 0x1bad, 0x3010 } }));
}

int main(int argc, char** argv)
{
    if (argc == 4 && std::string(argv[1]) == "--write-until-killed")
    {
        const std::string file = argv[2];
        return Writer(fs::path(std::u8string(file.begin(), file.end())), atoi(argv[3]));
    }
    // (a folder of its own each run: two runs at once don't meet)
    std::random_device rd;
    s_dir = FreshTestRoot("recomparch_figures_test_" + std::to_string(rd()) + std::to_string(rd()));
    CHECK(fs::is_directory(s_dir));
    SkylanderTests();
    InfinityTests();
    OneFileOneSlotTests();
    NoFigureTests();
    FailedWriteTests();
    StopTests();
    StopHeldTests();
    KillTests(argv[0]);
    ThreadTests();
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
