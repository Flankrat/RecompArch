// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_ios_test: checks RecompArch's IOS request framework (runtime/ios/ios.cpp) and the
// devices behind it that no other test reaches (/dev/es, /dev/stm/*, the DI reply timing), with
// a made-up scheduler, IPC and guest memory, on a temporary NAND folder:
//  * the fd table: 32 fds, the next open answers FS_ENFILE (-107) after 5000 ticks, a close frees
//    a slot;
//  * the request framework answer by answer (RequestFrameworkTests, recorded in request_golden.inc): bad
//    commands and descriptors (answer and delay), read / write / seek / ioctl / ioctlv reaching a device
//    with the right arguments (ioctl fields, in/io vector split, a 32-bit vector count that wraps),
//    buffer checks on read, write and ioctl, the three reply words, and what opening /dev/ and
//    /dev/usb/ paths and a path outside /dev/ answers;
//  * which devices a Wii has, as Dolphin's IOS answers: both SD hosts open, and names only a changed
//    IOS has answer IPC_ENOENT (-6) after 3700 ticks;
//  * the buffer checks: an ioctlv with 65 vectors in all, or with a vector outside RAM, answers
//    IPC_EINVAL (-4) without reaching the device; so does one whose vector table lies outside
//    RAM or runs past the end of MEM1 or MEM2; a request block outside RAM is ignored;
//  * an IOS reload to IOS35: open NAND files written back, queued requests dropped, the version
//    word at 0x80003140 written after the boot delay, /tmp cleared, the second acknowledgement;
//    a reload to IOS 9 or to a title that isn't an IOS refused;
//  * STM's event hook across a reload: the old request is dropped unanswered, the next
//    registration is pending again and a release answers it;
//  * ES: ticket views are 0xd8 bytes, the TMD view size of a made-up TMD is Dolphin's, title and
//    ticket folders with names that aren't title IDs (or that the Windows code page can't hold)
//    are skipped;
//  * the DI backend schedules one reply event per due time, however often it is polled;
//  * an SD card (dev_sdio.cpp): what the game writes is in the card's file when it is answered, without a close, and
//    nothing is written any more once the program has begun to end (platform/save_gate.h).
// Usage: recomparch_ios_test (no arguments). Prints each failed check; exits non-zero if any failed.
#include "ios/device.h"
#include "ios/di_backend.h"
#include "ios/disc.h"
#include "ios/fs_filesystem.h"
#include "ios/ios.h"
#include "ios/version_info.h"

#include "hw/hw.h"
#include "cpu/cpu.h"
#include "kernel/memory.h"
#include "kernel/pause_gate.h"
#include "kernel/scheduler.h"
#include "kernel/threads.h"
#include "notices.h"
#include "platform/save_gate.h"
#include "platform/save_file.h"
#include "region.h"
#include "../test_harness/test_harness.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstdarg>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace fs = std::filesystem;

// ---- what the linked runtime files need from the rest of the program
[[noreturn]] void Fatal(const std::string& s)
{
    printf("fatal: %s\n", s.c_str());
    std::abort();
}
uint8_t* g_base = nullptr;
bool g_isGameCube = false;
GuestThread* g_curThread = nullptr;
static volatile uint32_t s_irqPending = 0;
extern "C" PPCGuestVars g_ppcGuest{&s_irqPending};   // (only its first pointer is used here)
void SaveBackup_Before(const fs::path&) {}
void Notice_Post(NoticeKind, const std::string&, const std::string&) {}
static GameRelease s_release{};
const GameRelease& Region_Current() { return s_release; }
bool Region_Selected() { return true; }
void Gamepad_StopRumble() {}
struct ProgramEnds { bool restarts; };
static bool s_mayEnd = false;
[[noreturn]] void Platform_ExitProcess(int code)
{
    if (s_mayEnd) throw ProgramEnds{ false };
    printf("FAILED: the program would end here (%d)\n", code);
    std::exit(1);
}
// (there: the hub is asked, and a minute of the console's time goes by before it ends the program)
static bool s_hub = false;
static int s_hubAsked = 0;
extern void (*s_whenAsked)();
bool HubLink_AskRestart()
{
    if (!s_hub) return false;
    s_hubAsked++;
    s_whenAsked();
    return true;
}
[[noreturn]] void Platform_Restart(bool, bool)
{
    if (s_mayEnd && !s_hubAsked) throw ProgramEnds{ true };   // (asked, the hub starts the game, and nobody else)
    printf("FAILED: the program would restart here\n");
    fflush(stdout);
    std::_Exit(1);   // (at once: other threads of the test are waiting, and exit would wait for them)
}
// devices other units make (not checked here). /dev/net/kd/request is a device that counts its
// ioctlv calls and answers 0, so a test can see whether the framework let a request through.
static int s_kdIoctlvCalls = 0;
static std::string s_probeLog;   // (what the recording device saw, for RequestFrameworkTests)
static void ProbeLog(const char* fmt, ...)
{
    char t[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    s_probeLog += t;
}
class CountingDevice : public IOSDevice
{
public:
    CountingDevice() : IOSDevice("/dev/net/kd/request") {}
    IOSReply Ioctlv(const IOSRequest& r) override
    {
        s_kdIoctlvCalls++;   // (reached the device)
        ProbeLog(" ioctlv n=%x fd=%u cmd=%u addr=%x in=%zu io=%zu", r.ioctl, r.fd, r.command, r.addr, r.in.size(), r.io.size());
        for (const IOVec& v : r.in) ProbeLog(" i%x/%x", v.addr, v.size);
        for (const IOVec& v : r.io) ProbeLog(" o%x/%x", v.addr, v.size);
        return {};
    }
    IOSReply Ioctl(const IOSRequest& r) override
    {
        ProbeLog(" ioctl n=%x in=%x/%x out=%x/%x fd=%u cmd=%u addr=%x", r.ioctl, r.inAddr, r.inSize, r.outAddr, r.outSize, r.fd,
                 r.command, r.addr);
        return {0x1234, false, 777};
    }
    IOSReply Read(uint32_t a, uint32_t n) override
    {
        ProbeLog(" read %x/%x", a, n);
        return {0x55, false, 333};
    }
    IOSReply Write(uint32_t a, uint32_t n) override
    {
        ProbeLog(" write %x/%x", a, n);
        return {0x66, false, 444};
    }
    IOSReply Seek(int32_t o, int32_t w) override
    {
        ProbeLog(" seek %d/%d", o, w);
        return {0x77, false, 555};
    }
    IOSReply Close() override
    {
        ProbeLog(" close");
        return {0, false, 999};
    }
};
std::shared_ptr<IOSDevice> MakeKDRequest() { return std::make_shared<CountingDevice>(); }
std::shared_ptr<IOSDevice> MakeKDTime() { return MakeStubDevice("/dev/net/kd/time"); }
namespace IOS::HLE
{
std::shared_ptr<IOSDevice> OpenUsbDevice(const std::string&, int32_t* err)
{
    *err = IPC_SUCCESS;   // (no device and no error: the framework itself must turn that into ENOENT)
    return nullptr;
}
}   // namespace IOS::HLE

// the disc (runtime/ios/disc.cpp): partition reads give 0x5A bytes
static const uint8_t s_header[0x440] = {};
const uint8_t* Disc_Header() { return s_header; }
static std::string s_dataDir;
const std::string& Disc_DataDir() { return s_dataDir; }
uint64_t Disc_PartitionOffset() { return 0xF800000; }
bool Disc_ReadPartition(uint64_t, uint32_t len, uint8_t* out)
{
    std::memset(out, 0x5A, len);
    return true;
}
bool Disc_ReadRaw(uint64_t, uint32_t len, uint8_t* out)
{
    std::memset(out, 0, len);
    return true;
}

// ---- a made-up timebase and scheduler: events run in time order when the test advances time
static uint64_t s_now = 1'000'000;
void (*s_whenAsked)() = [] { s_now += 60ull * TB_FREQ; };
uint64_t Timebase_Now() { return s_now; }
static std::atomic<uint32_t> s_speed{ 100 };
uint32_t Timebase_Speed() { return s_speed; }
void Timebase_SetSpeed(uint32_t percent) { s_speed = percent; }
struct SchedEvent
{
    const char* name;
    SchedCallback cb;
};
static std::vector<SchedEvent> s_events;
struct Scheduled
{
    uint64_t at, seq;
    int event;
    uint64_t userdata;
};
static std::vector<Scheduled> s_queue;
static uint64_t s_seq = 0;
static std::map<std::string, int> s_scheduleAtCalls;   // Sched_ScheduleAt calls by event name
static std::vector<void (*)()> s_pollHooks;
int Sched_RegisterEvent(const char* name, SchedCallback cb, bool)
{
    s_events.push_back({name, cb});
    return (int)s_events.size() - 1;
}
void Sched_ScheduleAt(int event, uint64_t tb, uint64_t userdata)
{
    s_scheduleAtCalls[s_events[event].name]++;
    s_queue.push_back({tb, s_seq++, event, userdata});
}
void Sched_ScheduleIn(int event, uint64_t ticks, uint64_t userdata) { s_queue.push_back({s_now + ticks, s_seq++, event, userdata}); }
void Sched_WakeIdle() {}
void Sched_AddPollHook(void (*fn)()) { s_pollHooks.push_back(fn); }
static void RunPollHooks()
{
    for (auto* fn : s_pollHooks) fn();
}
// advance time by `ticks`, running every event that comes due on the way, in order
static void RunFor(uint64_t ticks)
{
    const uint64_t end = s_now + ticks;
    for (;;)
    {
        auto next = std::min_element(s_queue.begin(), s_queue.end(), [](const Scheduled& a, const Scheduled& b) {
            return a.at != b.at ? a.at < b.at : a.seq < b.seq;
        });
        if (next == s_queue.end() || next->at > end) break;
        const Scheduled e = *next;
        s_queue.erase(next);
        if (e.at > s_now) s_now = e.at;
        s_events[e.event].cb(e.userdata, 0);
    }
    s_now = end;
}

// ---- a made-up IPC (hw/hollywood.cpp): replies delivered, acknowledgements counted
static bool s_ipcReady = true;
bool IPC_IsReady() { return s_ipcReady; }
void IPC_ClearX1() {}
static int s_acks = 0;
void IPC_GenerateAck() { s_acks++; }
struct Delivered
{
    uint32_t addr;
    uint64_t at;
};
static std::vector<Delivered> s_delivered;
void IPC_GenerateReply(uint32_t addr) { s_delivered.push_back({addr, s_now}); }

// ---- guest memory and request blocks (all addresses physical)
static void W32(uint32_t p, uint32_t v) { Write32(0x80000000 | p, v); }
static uint32_t R32(uint32_t p) { return Read32(0x80000000 | p); }
static void W64(uint32_t p, uint64_t v) { Write64(0x80000000 | p, v); }
static uint64_t R64(uint32_t p) { return Read64(0x80000000 | p); }
static void PutString(uint32_t p, std::string_view s)
{
    std::memcpy(PhysPtr(p), s.data(), s.size());
    *PhysPtr(p + (uint32_t)s.size()) = 0;
}
// a request block: 0x40 bytes cleared, then its command, fd and the words from +0x0C on
static void Block(uint32_t b, uint32_t cmd, uint32_t fd, std::initializer_list<uint32_t> args)
{
    std::memset(PhysPtr(b), 0, 0x40);
    W32(b, cmd);
    W32(b + 8, fd);
    uint32_t at = b + 0x0C;
    for (uint32_t a : args)
    {
        W32(at, a);
        at += 4;
    }
}
constexpr int32_t kNoReply = 0x7FFFFFFF;
// the reply to block b delivered since delivery number `since` (kNoReply if none)
static int32_t ReplyTo(uint32_t b, size_t since = 0)
{
    for (size_t i = since; i < s_delivered.size(); i++)
        if (s_delivered[i].addr == b) return (int32_t)R32(b + 4);
    return kNoReply;
}
// rings the doorbell for block b and gives it time to be answered
static int32_t Send(uint32_t b, uint64_t run = 100000)
{
    const size_t n = s_delivered.size();
    IOS_EnqueueRequest(b);
    RunFor(run);
    const int32_t r = ReplyTo(b, n);
    if (r != kNoReply) CHECK(R32(b) == 8 && R32(b + 8) != 8);   // (the reply command, the original command)
    return r;
}
// an open of `path` from block b (the path goes at b + 0x40)
static int32_t Open(uint32_t b, std::string_view path, uint32_t mode)
{
    PutString(b + 0x40, path);
    Block(b, 1, 0, {b + 0x40, mode});
    return Send(b);
}
// an ioctlv from block b with its vector table at `table`
static void IoctlvBlock(uint32_t b, uint32_t fd, uint32_t ioctl, uint32_t table, const std::vector<IOVec>& in,
                        const std::vector<IOVec>& io)
{
    Block(b, 7, fd, {ioctl, (uint32_t)in.size(), (uint32_t)io.size(), table});
    uint32_t at = table;
    for (const auto* list : {&in, &io})
        for (const IOVec& v : *list)
        {
            W32(at, v.addr);
            W32(at + 4, v.size);
            at += 8;
        }
}
static int32_t Ioctlv(uint32_t b, uint32_t fd, uint32_t ioctl, uint32_t table, const std::vector<IOVec>& in,
                      const std::vector<IOVec>& io)
{
    IoctlvBlock(b, fd, ioctl, table, in, io);
    return Send(b);
}

static fs::path U8(const char* s) { return fs::path(std::u8string((const char8_t*)s)); }
static std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// ---- (a) the fd table
static void FdTests()
{
    for (uint32_t i = 0; i < 32; i++) CHECK(Open(0x10000 + i * 0x100, "/dev/stm/immediate", 0) == (int32_t)i);
    // the 33rd open: FS_ENFILE, answered 5000 ticks after it was taken (500 after the doorbell)
    const uint32_t b = 0x12000;
    PutString(b + 0x40, "/dev/stm/immediate");
    Block(b, 1, 0, {b + 0x40, 0});
    const size_t n = s_delivered.size();
    const uint64_t t0 = s_now;
    IOS_EnqueueRequest(b);
    RunFor(100000);
    CHECK(ReplyTo(b, n) == FS_ENFILE);
    CHECK(s_delivered.size() == n + 1 && s_delivered.back().at == t0 + 500 + 5000);
    // a close frees a slot, and the next open gets it
    Block(b, 2, 7, {});
    CHECK(Send(b) == 0);
    CHECK(Open(b, "/dev/stm/immediate", 0) == 7);
    for (uint32_t fd = 0; fd < 32; fd++)
    {
        Block(b, 2, fd, {});
        CHECK(Send(b) == 0);
    }
    Block(b, 2, 3, {});
    CHECK(Send(b) == IPC_EINVAL);   // (no longer open)
}

// ---- (b) the buffer checks
// The ioctlv vector table itself (8 bytes per vector) must lie wholly in RAM, or the framework
// answers IPC_EINVAL before reading it; the device's ioctlv handler is never called. Only the
// request block is written for the bad tables (nothing is mapped behind them on Windows).
static void VectorTableTests(uint32_t b)
{
    const int32_t fd = Open(b, "/dev/net/kd/request", 0);
    CHECK(fd >= 0);
    const uint32_t ok = 0x30000, buf = 0x20000;
    // a good table reaches the device (so the counter does count)
    s_kdIoctlvCalls = 0;
    CHECK(Ioctlv(b, (uint32_t)fd, 1, ok, {{buf, 8}}, {}) == 0);
    CHECK(s_kdIoctlvCalls == 1);

    // tables wholly outside RAM: just past MEM1's end, further into MEM1's 32 MiB mapping, in the
    // hole between MEM1 and MEM2, and just past MEM2's end
    s_kdIoctlvCalls = 0;
    for (uint32_t table : {MEM1_SIZE, 0x01900000u, 0x08000000u, 0x0FFFFFF8u, 0x10000000u + MEM2_SIZE})
    {
        Block(b, 7, (uint32_t)fd, {1, 1, 0, table});
        CHECK(Send(b) == IPC_EINVAL);
    }
    CHECK(s_kdIoctlvCalls == 0);

    // tables that start in RAM but run past the end of their region: the last vector of MEM1 is
    // there (written), the second one would be past the end
    W32(MEM1_SIZE - 8, buf);
    W32(MEM1_SIZE - 4, 8);
    s_kdIoctlvCalls = 0;
    Block(b, 7, (uint32_t)fd, {1, 1, 0, MEM1_SIZE - 8});
    CHECK(Send(b) == 0 && s_kdIoctlvCalls == 1);   // (one vector: the table fits exactly)
    s_kdIoctlvCalls = 0;
    Block(b, 7, (uint32_t)fd, {1, 1, 1, MEM1_SIZE - 8});
    CHECK(Send(b) == IPC_EINVAL);
    Block(b, 7, (uint32_t)fd, {1, 0, 2, MEM1_SIZE - 4});   // (starts 4 bytes before the end)
    CHECK(Send(b) == IPC_EINVAL);
    CHECK(s_kdIoctlvCalls == 0);
    // the same at the end of MEM2
    const uint32_t mem2End = 0x10000000u + MEM2_SIZE;
    W32(mem2End - 8, buf);
    W32(mem2End - 4, 8);
    s_kdIoctlvCalls = 0;
    Block(b, 7, (uint32_t)fd, {1, 1, 0, mem2End - 8});
    CHECK(Send(b) == 0 && s_kdIoctlvCalls == 1);
    s_kdIoctlvCalls = 0;
    Block(b, 7, (uint32_t)fd, {1, 2, 0, mem2End - 8});
    CHECK(Send(b) == IPC_EINVAL);
    Block(b, 7, (uint32_t)fd, {1, 0, 64, mem2End - 0x100});   // (64 vectors: 0x200 bytes from 0x100 before the end)
    CHECK(Send(b) == IPC_EINVAL);
    CHECK(s_kdIoctlvCalls == 0);

    Block(b, 2, (uint32_t)fd, {});
    CHECK(Send(b) == 0);
}

static void BufferTests()
{
    const uint32_t b = 0x13000, out = 0x20000, table = 0x30000;
    const int32_t fd = Open(b, "/dev/es", 0);
    CHECK(fd >= 0);
    // ES GetTitleId (0x20, one io vector) reaches the device
    W64(out, 0);
    CHECK(Ioctlv(b, fd, 0x20, table, {}, {{out, 8}}) == 0 && R64(out) == s_release.titleId);
    // 64 vectors in all still reach it (ES refuses that count itself: ES_EINVAL, not IPC_EINVAL)
    CHECK(Ioctlv(b, fd, 0x20, table, {}, std::vector<IOVec>(64, IOVec{out, 8})) == ES_EINVAL);
    // 65 don't: IPC_EINVAL from the framework
    CHECK(Ioctlv(b, fd, 0x20, table, {}, std::vector<IOVec>(65, IOVec{out, 8})) == IPC_EINVAL);
    CHECK(Ioctlv(b, fd, 0x20, table, {{out, 8}}, std::vector<IOVec>(64, IOVec{out, 8})) == IPC_EINVAL);
    // a vector outside RAM (past MEM1, below MEM2): IPC_EINVAL, the device never writes there
    CHECK(Ioctlv(b, fd, 0x20, table, {}, {{0x01900000, 8}}) == IPC_EINVAL);
    CHECK(Ioctlv(b, fd, 0x20, table, {}, {{MEM1_SIZE - 4, 8}}) == IPC_EINVAL);   // (one that runs past the end)
    VectorTableTests(b);

    // a request block outside RAM: ignored, logged, never answered
    const size_t n = s_delivered.size();
    LogClear();
    IOS_EnqueueRequest(0x01900000);
    RunFor(100000);
    CHECK(s_delivered.size() == n);
    CHECK(LogContains("not in RAM"));
    Block(b, 2, fd, {});
    CHECK(Send(b) == 0);
}

// ---- (d) ES: ticket views, TMD view sizes, title and ticket folders
// A made-up TMD (ES/Formats.h TMDHeader, 0x1e4 bytes, then 36-byte Content records)
static std::string MakeTmd(uint64_t titleId, uint16_t contents)
{
    std::string t(0x1e4 + 36 * contents, '\0');
    for (int i = 0; i < 8; i++) t[0x18c + i] = (char)(titleId >> (56 - 8 * i));   // title_id
    t[0x1de] = (char)(contents >> 8);   // num_contents
    t[0x1df] = (char)contents;
    for (uint16_t c = 0; c < contents; c++) t[0x1e4 + 36 * c + 3] = (char)(c + 1);   // Content::id
    return t;
}
// Two made-up tickets (ES/Formats.h Ticket, 0x2a4 bytes each): ticket i has version 0x10 + i and
// the bytes from ticket_id (0x1d0) on set to 0x20 + i
static std::string MakeTickets()
{
    std::string t(2 * 0x2a4, '\0');
    for (int i = 0; i < 2; i++)
    {
        t[0x2a4 * i + 0x1bc] = (char)(0x10 + i);
        std::memset(&t[0x2a4 * i + 0x1d0], 0x20 + i, 0x2a4 - 0x1d0);
    }
    return t;
}

static void ESTests(const fs::path& nand)
{
    constexpr uint64_t kTitle = 0x0001000141424344;
    WriteHostFile(nand / "ticket" / "00010001" / "41424344.tik", MakeTickets());
    WriteHostFile(nand / "title" / "00010001" / "41424344" / "content" / "title.tmd", MakeTmd(kTitle, 3));
    // names that are not title IDs: skipped; "票" can't be held by the Windows code page
    WriteHostFile(nand / "ticket" / U8("\xe7\xa5\xa8") / "00000001.tik", MakeTickets());
    WriteHostFile(nand / "ticket" / "00010001" / U8("\xe7\xa5\xa8.tik"), MakeTickets());
    WriteHostFile(nand / "ticket" / "00010001" / "4142434.tik", MakeTickets());
    WriteHostFile(nand / "ticket" / "00010001" / "41424345.tak", MakeTickets());
    WriteHostFile(nand / "title" / U8("\xe7\xa5\xa8") / "00000001" / "content" / "title.tmd", MakeTmd(kTitle, 3));
    WriteHostFile(nand / "title" / "00010001" / U8("\xe7\xa5\xa8") / "content" / "title.tmd", MakeTmd(kTitle, 3));

    const uint32_t b = 0x14000, table = 0x30000, tid = 0x21000, cnt = 0x21010, max = 0x21020, views = 0x22000;
    const int32_t fd = Open(b, "/dev/es", 0);
    CHECK(fd >= 0);
    W64(tid, kTitle);

    // owned titles: the one ticket in the NAND (the running title has none); installed titles:
    // the one title.tmd and the running title
    W32(cnt, 99);
    CHECK(Ioctlv(b, fd, 0x0C, table, {}, {{cnt, 4}}) == 0 && R32(cnt) == 1);
    W32(cnt, 99);
    CHECK(Ioctlv(b, fd, 0x0E, table, {}, {{cnt, 4}}) == 0 && R32(cnt) == 2);

    // ticket views: two, 0xd8 bytes each (the version word, then the ticket from ticket_id on)
    W32(cnt, 99);
    CHECK(Ioctlv(b, fd, 0x12, table, {{tid, 8}}, {{cnt, 4}}) == 0 && R32(cnt) == 2);
    std::memset(PhysPtr(views), 0xEE, 0x400);
    W32(max, 2);
    CHECK(Ioctlv(b, fd, 0x13, table, {{tid, 8}, {max, 4}}, {{views, 2 * 0xd8}}) == 0);
    const uint8_t* v = PhysPtr(views);
    bool viewsOk = true;
    for (int i = 0; i < 2; i++)
    {
        const uint8_t* view = v + 0xd8 * i;
        viewsOk = viewsOk && view[0] == 0x10 + i && view[1] == 0 && view[2] == 0 && view[3] == 0;
        for (int k = 4; k < 0xd8; k++) viewsOk = viewsOk && view[k] == 0x20 + i;
    }
    CHECK(viewsOk);
    CHECK(v[2 * 0xd8] == 0xEE);   // nothing past the second view

    // the TMD view size: what Dolphin's ES computes (ES/Formats.cpp TMDReader::GetRawView): the
    // header from tmd_version (0x180) to access_rights (0x1d8), title_version and num_contents
    // (2 bytes each), and 16 bytes per content (Content without its hash)
    constexpr uint32_t kDolphinViewSize = (0x1d8 - 0x180) + 2 + 2 + 3 * 16;
    W32(cnt, 0);
    CHECK(Ioctlv(b, fd, 0x14, table, {{tid, 8}}, {{cnt, 4}}) == 0 && R32(cnt) == kDolphinViewSize);
    const std::string tmd = MakeTmd(kTitle, 3);
    std::memcpy(PhysPtr(0x23000), tmd.data(), tmd.size());
    W32(cnt, 0);
    CHECK(Ioctlv(b, fd, 0x19, table, {{0x23000, (uint32_t)tmd.size()}}, {{cnt, 4}}) == 0 && R32(cnt) == kDolphinViewSize);
    // a TMD missing a content record is invalid
    CHECK(Ioctlv(b, fd, 0x19, table, {{0x23000, (uint32_t)tmd.size() - 1}}, {{cnt, 4}}) == ES_EINVAL);

    Block(b, 2, fd, {});
    CHECK(Send(b) == 0);
}

// ---- (c) an IOS reload, and STM's event hook across it
static void ReloadTests(const fs::path& nand)
{
    WriteHostFile(nand / "shared2" / "x.bin", "old");
    const uint32_t bFile = 0x15000, bHook = 0x15100, hookOut1 = 0x15180, bEs = 0x15200, bLaunch = 0x15300,
                   bQueued = 0x15400, bHook2 = 0x15500, hookOut2 = 0x15580, bImm = 0x15600, table = 0x30000;

    // a NAND file opened and written (not on disk until it is closed)
    const int32_t fdFile = Open(bFile, "/shared2/x.bin", 3);
    CHECK(fdFile >= 0);
    PutString(bFile + 0x80, "newdata");
    Block(bFile, 4, fdFile, {bFile + 0x80, 7});
    CHECK(Send(bFile, 5'000'000) == 7);   // (Dolphin's FS times a write as a NAND cluster write)
    CHECK(ReadHostFile(nand / "shared2" / "x.bin") == "old");

    // STM's event hook registered (ioctl 0x1000: answered when a button is pressed)
    const int32_t fdHook = Open(bHook, "/dev/stm/eventhook", 0);
    CHECK(fdHook >= 0);
    W32(hookOut1, 0xCAFEBABE);
    Block(bHook, 6, fdHook, {0x1000, 0, 0, hookOut1, 4});
    CHECK(Send(bHook) == kNoReply);

    // ES Launch of IOS35, with another request queued behind it while IPC isn't ready
    const int32_t fdEs = Open(bEs, "/dev/es", 0);
    CHECK(fdEs >= 0);
    W64(bLaunch + 0x40, 0x0000000100000023);
    IoctlvBlock(bLaunch, fdEs, 0x08, table, {{bLaunch + 0x40, 8}, {0x24000, 0xd8}}, {});
    PutString(bQueued + 0x40, "/shared2/x.bin");
    Block(bQueued, 1, 0, {bQueued + 0x40, 1});
    W32(0x3140, 0x11111111);
    const size_t n = s_delivered.size();
    s_ipcReady = false;
    IOS_EnqueueRequest(bLaunch);
    IOS_EnqueueRequest(bQueued);
    RunFor(1000);   // (both taken in, neither run)
    s_ipcReady = true;
    LogClear();
    IOS_UpdateIPC();   // runs the launch: IOS reloads
    CHECK(LogContains("reloads IOS"));
    CHECK(ReadHostFile(nand / "shared2" / "x.bin") == "newdata");   // written back on close
    WriteHostFile(nand / "tmp" / "left.bin", "x");

    // the new IOS is up 2,600,000 ticks later: its version word, the second acknowledgement
    u32 version = 0;
    for (const IOS::HLE::MemoryValues& m : IOS::HLE::GetMemoryValues())
        if (m.ios_number == 35) version = m.ios_version;
    CHECK(version != 0);
    const int acks = s_acks;
    RunFor(2'600'000 - 1);
    CHECK(R32(0x3140) == 0x11111111);
    CHECK(s_acks == acks);
    RunFor(1);
    CHECK(R32(0x3140) == version);
    CHECK(s_acks == acks + 1);
    CHECK(fs::is_directory(nand / "tmp") && fs::is_empty(nand / "tmp"));   // /tmp cleared

    // neither the launch nor the queued open is ever answered, nor the old hook's request
    RunFor(1'000'000);
    CHECK(ReplyTo(bLaunch, n) == kNoReply && ReplyTo(bQueued, n) == kNoReply && ReplyTo(bHook, n) == kNoReply);
    CHECK(R32(bHook) == 6 && R32(hookOut1) == 0xCAFEBABE);   // (its block untouched)
    // the old fds are gone
    Block(bFile, 2, fdFile, {});
    CHECK(Send(bFile) == IPC_EINVAL);

    // the hook registered again is pending again (not "exists"); a release answers this one only
    const int32_t fdHook2 = Open(bHook2, "/dev/stm/eventhook", 0);
    CHECK(fdHook2 >= 0);
    W32(hookOut2, 0xCAFEBABE);
    Block(bHook2, 6, fdHook2, {0x1000, 0, 0, hookOut2, 4});
    const size_t n2 = s_delivered.size();
    CHECK(Send(bHook2) == kNoReply);
    const int32_t fdImm = Open(bImm, "/dev/stm/immediate", 0);
    CHECK(fdImm >= 0);
    Block(bImm, 6, fdImm, {0x3002, 0, 0, 0, 0});
    CHECK(Send(bImm) == 0);
    CHECK(ReplyTo(bHook2, n2) == 0 && R32(hookOut2) == 0);
    CHECK(ReplyTo(bHook, n) == kNoReply && R32(bHook) == 6 && R32(hookOut1) == 0xCAFEBABE);
    for (int32_t fd : {fdHook2, fdImm})
    {
        Block(bImm, 2, (uint32_t)fd, {});
        CHECK(Send(bImm) == 0);
    }

    // reloads that are refused: IOS 9 (older than IOS30), a title that isn't an IOS, the system
    // menu; IPC keeps going
    CHECK(!IOS_Reload(0x0000000100000009));
    CHECK(!IOS_Reload(0x0001000052534245));
    CHECK(!IOS_Reload(0x0000000100000002));
    const int32_t fd = Open(bImm, "/dev/stm/immediate", 0);
    CHECK(fd >= 0);
    Block(bImm, 2, (uint32_t)fd, {});
    CHECK(Send(bImm) == 0);
}

// ---- the DI backend: one reply event per due time, however often the game thread polls
static void DIBackendTests()
{
    const uint32_t b = 0x16000, dest = 0x16100;
    Block(b, 6, 0, {});
    std::memset(PhysPtr(dest), 0, 0x20);
    s_scheduleAtCalls.clear();
    const size_t n = s_delivered.size();
    DIBackend_QueuePartitionRead(b, 0x2440, 0x20, dest, 1);
    // (the I/O thread reads it; each poll before it is due must not schedule another event)
    for (int i = 0; i < 5000 && s_scheduleAtCalls["DIReply"] == 0; i++)
    {
        RunPollHooks();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(s_scheduleAtCalls["DIReply"] == 1);
    for (int i = 0; i < 20; i++) RunPollHooks();
    CHECK(s_scheduleAtCalls["DIReply"] == 1);
    CHECK(PhysPtr(dest)[0] == 0x5A && PhysPtr(dest)[0x1F] == 0x5A);
    CHECK(ReplyTo(b, n) == kNoReply);   // (not due yet)
    RunFor(DIBackend_ReadTicks(0x20) + 1000);
    CHECK(ReplyTo(b, n) == 1);
    // a second read later: its own event
    Block(b, 6, 0, {});
    const size_t n2 = s_delivered.size();
    DIBackend_QueuePartitionRead(b, 0x2440, 0x20, dest, 2);
    for (int i = 0; i < 5000 && s_scheduleAtCalls["DIReply"] == 1; i++)
    {
        RunPollHooks();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (int i = 0; i < 20; i++) RunPollHooks();
    CHECK(s_scheduleAtCalls["DIReply"] == 2);
    RunFor(DIBackend_ReadTicks(0x20) + 1000);
    CHECK(ReplyTo(b, n2) == 2);
}

// ---- the request framework, answer by answer
// RequestFrameworkTests sends the request blocks the other tests never send and records, one line each,
// the answer, the three reply words, the reply delay and what the recording device saw. The lines are
// compared with kRequestGolden (request_golden.inc), the output the framework had when the lines were
// first recorded (it equals the output of the program's framework from before its rewrite). Any change to
// an answer, a reply word, a delay or a device argument fails the test and the first differing line
// is printed. If the change is on purpose, record the new lines with
//   IOS_TEST_SAVE_GOLDEN=<file> recomparch_ios_test      and copy the file's text into request_golden.inc.
// (The reply delays are the framework's own tick constants, so changing one of those fails here too.)
static const char kRequestGolden[] =
#include "request_golden.inc"
    ;
static std::string s_probeOut;
static void ProbeSend(const char* label, uint32_t b)
{
    const size_t n = s_delivered.size();
    const uint64_t t0 = s_now;
    s_probeLog.clear();
    IOS_EnqueueRequest(b);
    RunFor(100000);
    long long delay = -1;
    for (size_t i = n; i < s_delivered.size(); i++)
        if (s_delivered[i].addr == b) delay = (long long)(s_delivered[i].at - t0);
    char t[512];
    snprintf(t, sizeof t, "PROBE %-22s value=%d w0=%x w4=%x w8=%x delay=%lld dev=[%s]\n", label, (int32_t)R32(b + 4), R32(b),
             R32(b + 4), R32(b + 8), delay, s_probeLog.c_str());
    s_probeOut += t;
}
static void RequestFrameworkTests()
{
    const uint32_t b = 0x14000, buf = 0x21000, table = 0x31000;
    for (uint32_t cmd : {0u, 8u, 9u, 0xFFFFFFFFu})
    {
        Block(b, cmd, 0, {buf, 4});
        char l[32];
        snprintf(l, sizeof l, "badcmd-%x", cmd);
        ProbeSend(l, b);
    }
    PutString(b + 0x40, "/dev/net/kd/request");
    Block(b, 1, 0, {b + 0x40, 0});
    ProbeSend("open-kd", b);
    const uint32_t fd = R32(b + 4);
    for (uint32_t badFd : {32u, 1000u, 0xFFFFFFFFu, 30u})
    {
        Block(b, 3, badFd, {buf, 4});
        char l[32];
        snprintf(l, sizeof l, "badfd-%x", badFd);
        ProbeSend(l, b);
    }
    W32(buf, 0x11223344);
    W32(buf + 4, 0x55667788);
    Block(b, 3, fd, {buf, 0x40});              ProbeSend("read", b);
    Block(b, 4, fd, {buf + 8, 0x10});          ProbeSend("write", b);
    Block(b, 3, fd, {0x01900000, 4});          ProbeSend("read-outside", b);
    Block(b, 4, fd, {MEM1_SIZE - 4, 8});       ProbeSend("write-past-end", b);
    Block(b, 3, fd, {0x01900000, 0});          ProbeSend("read-size0-outside", b);
    Block(b, 5, fd, {0xFFFFFFFBu, 2});         ProbeSend("seek", b);
    Block(b, 6, fd, {0x77, buf, 0x20, buf + 0x100, 0x10});        ProbeSend("ioctl", b);
    Block(b, 6, fd, {0x78, 0x01900000, 4, buf + 0x100, 0x10});    ProbeSend("ioctl-bad-in", b);
    Block(b, 6, fd, {0x79, buf, 4, 0x01900000, 0x10});            ProbeSend("ioctl-bad-out", b);
    Block(b, 6, fd, {0x7A, 0x01900000, 0, 0x01900000, 0});        ProbeSend("ioctl-size0", b);
    IoctlvBlock(b, fd, 0x99, table, {{buf, 4}, {buf + 0x10, 8}}, {{buf + 0x20, 0xC}});
    ProbeSend("ioctlv-2-1", b);
    IoctlvBlock(b, fd, 0x9A, table, {}, {{buf + 0x30, 4}, {buf + 0x40, 4}, {buf + 0x50, 4}});
    ProbeSend("ioctlv-0-3", b);
    Block(b, 7, fd, {0x9B, 0xFFFFFFFFu, 2, table});            ProbeSend("ioctlv-count-wrap", b);
    Block(b, 7, fd, {0x9C, 0, 0, 0x01900000});                 ProbeSend("ioctlv-empty-badtable", b);
    for (const char* path : {"/dev/nothing", "/dev/usb/probe", "/dev/", "/dev/stm", "/devx/file", "/dev/net/kd"})
    {
        PutString(b + 0x40, path);
        Block(b, 1, 0, {b + 0x40, 0});
        ProbeSend(path, b);
    }
    Block(b, 2, fd, {});                       ProbeSend("close-kd", b);
    Block(b, 3, fd, {buf, 4});                 ProbeSend("read-after-close", b);
    if (const char* save = std::getenv("IOS_TEST_SAVE_GOLDEN"))
    {
        std::ofstream f(save, std::ios::binary);
        f << s_probeOut;
    }
    CheckGoldenLines("request framework", kRequestGolden, s_probeOut);   // (one line per request, 32 in all)
}

// ---- which devices are there. The outside source is Dolphin's IOS.cpp (commit 44f6a70):
// AddStaticDevices (both SD hosts; the second one a DeviceStub, whose ioctls succeed) and
// OpenDevice (a name IOS doesn't have: IPC_ENOENT after 3700 ticks)
static void DeviceListTests()
{
    const uint32_t b = 0x15000, buf = 0x22000;
    for (const char* path : {"/dev/sdio/slot0", "/dev/sdio/slot1"})
    {
        const int32_t fd = Open(b, path, 0);
        CHECK(fd >= 0 && fd < 32);
        if (fd < 0) continue;
        Block(b, 6, (uint32_t)fd, {0x0B, buf, 0, buf + 0x20, 4});
        CHECK(Send(b) == IPC_SUCCESS);
        Block(b, 2, (uint32_t)fd, {});
        CHECK(Send(b) == IPC_SUCCESS);
    }
    for (const char* path : {"/dev/sdio/slot2", "/dev/sdio/sdhc", "/dev/mload", "/dev/usb2", "/dev/usb123", "/dev/flash"})
    {
        PutString(b + 0x40, path);
        Block(b, 1, 0, {b + 0x40, 0});
        const uint64_t sent = s_now;
        const size_t before = s_delivered.size();
        CHECK(Send(b) == IPC_ENOENT);
        CHECK(s_delivered.size() == before + 1);
        CHECK(s_delivered.back().at - sent == 500 + 3700);   // (500: until IOS takes the request)
    }
}

// ---- the program ends while a game saves (ios.cpp IOS_FinishNandSaves, the family's Stop): this
// thread is the game's, which is paused and slowed down; another one ends the program
static void FinishSavesTests(const fs::path& nand)
{
    using namespace IOS::HLE;
    const FS::Modes rw{ FS::Mode::ReadWrite, FS::Mode::ReadWrite, FS::Mode::ReadWrite };
    const std::shared_ptr<FS::FileSystem> game = EmulationKernel::Get().GetFS();
    const auto pass = [](uint64_t ms) {
        s_now += ms * (TB_FREQ / 1000);
        RunPollHooks();
    };
    pass(2000);
    // nothing to finish: at once, and the game stays paused
    s_speed = 25;
    CHECK(IOS_FinishNandSaves(60'000));
    CHECK(!g_pauseLifted && s_speed == 25);

    // a folder gets another name in several steps: none of them once the program has begun to end
    CHECK(game->CreateDirectory(0, 0, "/shared2/was", 0, rw) == FS::ResultCode::Success);
    CHECK(SaveGate_Close(g_saveGate));
    std::atomic<bool> renamed{ false };
    std::thread rename([&] { renamed = game->Rename(0, 0, "/shared2/was", "/shared2/is") == FS::ResultCode::Success; });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(!renamed && fs::exists(nand / "shared2" / "was") && !fs::exists(nand / "shared2" / "is"));
    SaveGate_Open(g_saveGate);
    rename.join();
    CHECK(renamed && fs::exists(nand / "shared2" / "is") && game->Delete(0, 0, "/shared2/is") == FS::ResultCode::Success);
    pass(5000);

    CHECK(game->CreateDirectory(0, 0, "/shared2/stop", 0, rw) == FS::ResultCode::Success);
    CHECK(game->CreateFile(0, 0, "/shared2/stop/save", 0, rw) == FS::ResultCode::Success);
    const FS::Fd fd = game->OpenFile(0, 0, "/shared2/stop/save", FS::Mode::Write)->Release();
    CHECK(game->WriteBytesToFile(fd, (const u8*)"half", 4).has_value());
    std::atomic<int> finished{ -1 };
    std::thread stop([&] { finished = IOS_FinishNandSaves(60'000); });
    while (!g_pauseLifted) std::this_thread::sleep_for(std::chrono::milliseconds(1));   // (now the game runs on)
    CHECK(s_speed == 100);
    pass(100);
    CHECK(finished == -1 && !fs::exists(nand / "shared2" / "stop" / "save"));
    CHECK(game->WriteBytesToFile(fd, (const u8*)" whole", 6).has_value() && game->Close(fd) == FS::ResultCode::Success);
    pass(299);
    CHECK(finished == -1);
    pass(1);
    stop.join();
    CHECK(finished == 1 && ReadHostFile(nand / "shared2" / "stop" / "save") == "half whole");

    // a file it keeps open is written once more, sooner than while it plays (nand_host.h BeginEnding)
    const FS::Fd open = game->OpenFile(0, 0, "/shared2/stop/save", FS::Mode::Write)->Release();
    CHECK(game->WriteBytesToFile(open, (const u8*)"HALF", 4).has_value());
    pass(1000);
    CHECK(ReadHostFile(nand / "shared2" / "stop" / "save") == "HALF whole");

    // the game itself exits, or resets: what it has done is on the PC first
    s_mayEnd = true;
    int ends = 0;
    for (const bool restarts : { false, true })
    {
        CHECK(game->WriteBytesToFile(open, restarts ? (const u8*)"?" : (const u8*)"!", 1).has_value());
        try
        {
            if (restarts) IOS_HotReset();
            else IOS_LeaveGame("a test");
        }
        catch (const ProgramEnds& e)
        {
            ends += e.restarts == restarts;
        }
        CHECK(ReadHostFile(nand / "shared2" / "stop" / "save") == (restarts ? "HALF!?hole" : "HALF!whole"));
    }
    // with a hub it is the hub that starts the game again, on Windows (Linux: this process becomes the new one)
    // Until the program is ended the game's thread goes on writing: here a file that another program blocks at the reset, and no longer
    // a minute after it
    CHECK(game->WriteBytesToFile(open, (const u8*)"+", 1).has_value());
    s_hub = true;
#ifdef _WIN32
    static fs::path s_save;
    static std::string s_atTheReset;
    s_save = nand / "shared2" / "stop" / "save";
    g_saveFileFailRename = [](const fs::path&, const fs::path& to) -> bool {
        if (to.filename() != "save") return false;
        if (s_hubAsked) throw ProgramEnds{ true };   // (the hub ends the program while it writes)
        return true;
    };
    const auto later = s_whenAsked;
    s_whenAsked = [] {
        s_atTheReset = ReadHostFile(s_save);
        s_now += 60ull * TB_FREQ;
    };
    std::atomic<bool> ended{ false };
    std::thread watch([&] {
        for (int i = 0; i < 6000 && !ended; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (ended) return;
        printf("FAILED: nothing is written while the game waits for its hub\n");
        fflush(stdout);
        std::_Exit(1);
    });
#endif
    try { IOS_HotReset(); }
    catch (const ProgramEnds& e) { ends += e.restarts; }
#ifdef _WIN32
    ended = true;
    watch.join();
    g_saveFileFailRename = nullptr;
    s_whenAsked = later;
    CHECK(s_hubAsked == 1 && s_atTheReset == "HALF!?hole");
    pass(1000);   // (the test goes on, and the file isn't blocked any more)
#else
    CHECK(s_hubAsked == 0);
#endif
    CHECK(ReadHostFile(nand / "shared2" / "stop" / "save") == "HALF!?+ole");
    s_hub = s_mayEnd = false;
    s_hubAsked = 0;
    CHECK(ends == 3 && game->Close(open) == FS::ResultCode::Success);

    // a game that hangs in the middle: given up after the limit, the old file stays
    CHECK(game->Delete(0, 0, "/shared2/stop/save") == FS::ResultCode::Success);
    CHECK(!IOS_FinishNandSaves(20));
    CHECK(ReadHostFile(nand / "shared2" / "stop" / "save") == "HALF!?+ole");
    CHECK(LogContains("still saving after 20 ms"));
}

// ---- an SD card. The program ends without closing the card's file, so a write that is answered must have left the program
static void SdCardTests(const fs::path& data)
{
    const fs::path file = data / "sd.raw";
    std::ofstream(file, std::ios::binary) << std::string(0x10000, '\0');
    const auto onDisk = [&](size_t at, size_t size) {
        std::ifstream f(file, std::ios::binary);
        std::string s(size, '?');
        f.seekg((std::streamoff)at);
        f.read(s.data(), (std::streamsize)size);
        return s;
    };
    const uint32_t b = 0x14000, table = 0x14200, command = 0x14300, out = 0x14400, data1 = 0x20000;
    const int32_t fd = Open(b, "/dev/sdio/slot0", 0);
    CHECK(fd >= 0);
    // SENDCMD (7) with command 25, "write blocks": the card's address, how many, their size, the address in memory
    const auto write = [&](uint32_t to, uint32_t blocks, char with) {
        std::memset(PhysPtr(data1), with, 512 * blocks);
        const uint32_t words[9] = { 25, 3, 1, to, blocks, 512, data1, 1, 0 };
        for (uint32_t i = 0; i < 9; i++) W32(command + 4 * i, words[i]);
        return Ioctlv(b, (uint32_t)fd, 7, table, { { command, 36 }, { data1, 512 * blocks } }, { { out, 16 } });
    };
    CHECK(write(0x200, 1, 'a') == 0);
    CHECK(onDisk(0x200, 512) == std::string(512, 'a') && onDisk(0, 512) == std::string(512, '\0'));
    CHECK(write(0x1000, 9, 'b') == 0);
    CHECK(onDisk(0x1000, 9 * 512) == std::string(9 * 512, 'b'));

    CHECK(SaveGate_Close(g_saveGate));
    std::atomic<bool> through{ false };
    std::thread late([&] { write(0x200, 1, 'c'); through = true; });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(!through && onDisk(0x200, 512) == std::string(512, 'a'));
    SaveGate_Open(g_saveGate);
    late.join();
    CHECK(onDisk(0x200, 512) == std::string(512, 'c'));
    Block(b, 2, (uint32_t)fd, {});
    CHECK(Send(b) == 0);
    std::error_code ec;
    fs::remove(file, ec);
}

int main()
{
#ifndef _WIN32
    // guest memory: 0x80000000-0x9FFFFFFF over a base, with nothing behind it but what is touched
    void* m = mmap(nullptr, 0x100000000ull, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED)
    {
        printf("cannot reserve guest memory\n");
        return 1;
    }
    g_base = (uint8_t*)m;
#else
    g_base = (uint8_t*)VirtualAlloc(nullptr, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS);
    VirtualAlloc(g_base + 0x80000000u, MEM1_SIZE, MEM_COMMIT, PAGE_READWRITE);
    // (and MEM2's last page, for the vector-table checks at its end)
    VirtualAlloc(g_base + 0x80000000u + 0x10000000u + MEM2_SIZE - 0x1000, 0x1000, MEM_COMMIT, PAGE_READWRITE);
#endif

    const fs::path base = FreshTestRoot("recomparch_ios_test");
    std::error_code ec;
    fs::create_directories(base / "nand");
    fs::create_directories(base / "data");
    s_dataDir = Utf8(base / "data");
    s_release.titleId = 0x0001000052534245;

    IOS_Init(Utf8(base / "nand"));
    FdTests();
    BufferTests();
    RequestFrameworkTests();
    DeviceListTests();
    ESTests(base / "nand");
    ReloadTests(base / "nand");
    DIBackendTests();
    SdCardTests(base / "data");
    FinishSavesTests(base / "nand");   // (last: it ends the program for the NAND)

    IOS::HLE::EmulationKernel::Get().SetFS(nullptr);
    fs::remove_all(base, ec);
    // The DI backend's reader thread runs for the program's life, waiting on its condition
    // variable. Returning from main would destroy that variable under the waiting thread (glibc
    // then blocks for ever), so end the process directly, as the program itself does
    // (Platform_ExitProcess): flush the output first, skip static destructors.
    const int result = TestSummary();
    std::fflush(stdout);
    std::_Exit(result);
}
