// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// RecompArch's IOS request framework (ios.h). The request handling follows Dolphin
// (https://github.com/dolphin-emu/dolphin) at commit 44f6a70, GPL-2.0-or-later,
// Source/Core/Core/IOS/IOS.cpp: EmulationKernel::EnqueueIPCRequest (the 500-tick acknowledgement
// delay), EnqueueIPCReply (what a reply writes into the request block), HandleIPCEvent and
// UpdateIPC (one queued request, else one queued reply, while IPC is ready and no IOS reload
// runs), ExecuteIPCCommand (replies kept in order), HandleIPCCommand and OpenDevice (the fd table,
// the reply times of their errors), BootIOS / FinishIOSBoot / GetIOSBootTicks (an IOS reload).
// RecompArch changes:
// - RecompArch's devices are ios.h IOSDevices, one object per open fd; the Dolphin-style devices
//   are reached through device.h HleDeviceFile;
// - 32 fds; with none free, an open answers FS_ENFILE (-107) (Dolphin: 24 fds and IPC_EMAX);
// - every guest buffer a device will touch is checked once here (read/write buffer, ioctl buffers,
//   the ioctlv vector table and its vectors, at most 64 vectors): one outside RAM answers
//   IPC_EINVAL without calling the device; a request block outside RAM is ignored;
// - opens are routed by name (/dev/di, /dev/es, /dev/fs, /dev/stm/*, /dev/net/kd/*,
//   /dev/sdio/slot0, /dev/usb/*); another /dev/ name does not exist; any other path is a NAND
//   file opened through /dev/fs;
// - an IOS reload is only for IOSes this program can run (version_info.cpp, IOS30 and newer);
//   it closes every fd, drops STM's pending event hook unanswered, drops the queued requests,
//   and when the new IOS is up writes its version to 0x80003140, starts /dev/fs (/tmp cleared)
//   and /dev/di afresh, and sends the second acknowledgement;
// - leaving the game (ES launching another title, STM power off) ends the program, a hot reset
//   restarts it;
// - IOS_Init leaves the state Dolphin's emulated Wii boot leaves (Source/Core/Core/Boot/
//   Boot_BS2Emu.cpp, EmulatedBS2_Wii): /dev/di with the disc's data partition open;
// - RECOMP_IOS_TRACE logs every request and reply; all log text is RecompArch's own.
#include "ios.h"

#include "device.h"
#include "di_backend.h"
#include "disc.h"
#include "nand_host.h"
#include "version_info.h"

#include "../cpu/cpu.h"
#include "../hw/hw.h"
#include "../input/gamepad.h"
#include "../kernel/memory.h"
#include "../kernel/scheduler.h"
#include "../kernel/threads.h"
#include "../log.h"
#include "../platform/platform.h"

#include <array>
#include <cstdlib>
#include <deque>
#include <format>

// hw/hollywood.cpp
bool IPC_IsReady();
void IPC_ClearX1();

namespace IOS::HLE
{
std::shared_ptr<IOSDevice> OpenUsbDevice(const std::string& path, int32_t* err);
}

namespace
{
constexpr size_t kMaxFds = 32;
// timebase ticks (IOS.cpp)
constexpr uint64_t kAckTicks = 500;             // a request is taken this long after the doorbell
constexpr uint64_t kBadCommandTicks = 978;      // an unknown command
constexpr uint64_t kBadFdTicks = 550;           // a command for an fd that isn't open
constexpr uint64_t kNoFreeFdTicks = 5000;       // an open with every fd in use
constexpr uint64_t kNoDeviceTicks = 3700;       // an open of a device that doesn't exist

std::string s_nandRoot;
int s_evtRequest = -1, s_evtReply = -1, s_evtBoot = -1;
std::deque<uint32_t> s_requests;   // ppc -> arm
std::deque<uint32_t> s_replies;    // arm -> ppc
uint64_t s_lastReplyTime = 0;
bool s_ipcPaused = false;
std::array<std::shared_ptr<IOSDevice>, kMaxFds> s_fds;

bool Trace()
{
    static const bool on = std::getenv("RECOMP_IOS_TRACE") != nullptr;
    return on;
}

const char* CommandName(uint32_t c)
{
    static const char* const names[] = {"?", "open", "close", "read", "write", "seek", "ioctl", "ioctlv", "reply"};
    return c < 9 ? names[c] : "?";
}

uint32_t GuestLR()
{
    return g_curThread ? g_curThread->ctx.lr : 0;
}

void OnRequest(uint64_t addr, int64_t)
{
    s_requests.push_back((uint32_t)addr);
    IOS_UpdateIPC();
}

void OnReply(uint64_t addr, int64_t)
{
    s_replies.push_back((uint32_t)addr);
    IOS_UpdateIPC();
}

// ---- opening (IOS.cpp OpenDevice)
std::shared_ptr<IOSDevice> MakeDevice(const std::string& path, uint32_t mode, int32_t* err)
{
    *err = IPC_SUCCESS;
    if (path == "/dev/di") return MakeDIDevice();
    if (path == "/dev/es") return MakeESDevice();
    if (path == "/dev/fs") return MakeFSDevice();
    if (path == "/dev/stm/immediate") return MakeSTMImmediate();
    if (path == "/dev/stm/eventhook") return MakeSTMEventHook();
    if (path == "/dev/net/kd/request") return MakeKDRequest();
    if (path == "/dev/net/kd/time") return MakeKDTime();
    if (path == "/dev/sdio/slot0") return MakeSDIODevice();
    if (path.rfind("/dev/usb/", 0) == 0)
    {
        auto dev = IOS::HLE::OpenUsbDevice(path, err);
        if (!dev) *err = IPC_ENOENT;
        return dev;
    }
    if (path.rfind("/dev/", 0) == 0)
    {
        LOG_INFO("IOS: no device {} on this console", path);
        *err = IPC_ENOENT;
        return nullptr;
    }
    return MakeNandFile(path, mode, err);
}

IOSReply Open(const std::string& path, uint32_t mode)
{
    size_t fd = 0;
    while (fd < kMaxFds && s_fds[fd]) fd++;
    if (fd == kMaxFds)
    {
        LOG_WARN("IOS: every fd is in use; {} not opened", path);
        return {FS_ENFILE, false, kNoFreeFdTicks};
    }
    int32_t err = IPC_SUCCESS;
    std::shared_ptr<IOSDevice> dev = MakeDevice(path, mode, &err);
    if (!dev)
    {
        if (Trace()) LOG_INFO("IOS: open {} (mode {}) -> {}", path, mode, err);
        return {err, false, err == IPC_ENOENT ? kNoDeviceTicks : IOSReply{}.delayTicks};
    }
    IOSReply r = dev->Open(path, mode);
    if (!r.pending && r.value >= IPC_SUCCESS)
    {
        s_fds[fd] = dev;
        r.value = (int32_t)fd;
        LOG_INFO("IOS: {} opened (mode {}) as fd {}", path, mode, fd);
    }
    else if (Trace())
    {
        LOG_INFO("IOS: open {} (mode {}) -> {}", path, mode, r.value);
    }
    return r;
}

// a guest buffer a device may touch: in RAM (an empty one always passes)
bool BufferOk(uint32_t addr, uint32_t size)
{
    return size == 0 || PhysRangeOk(addr, size);
}

// ---- one request (IOS.cpp HandleIPCCommand)
IOSReply Handle(uint32_t addr, std::shared_ptr<IOSDevice>& devOut)
{
    const uint32_t a = 0x80000000 | addr;
    IOSRequest r;
    r.addr = addr;
    r.command = Read32(a);
    r.fd = Read32(a + 8);
    if (r.command < 1 || r.command > 7) return {IPC_EINVAL, false, kBadCommandTicks};

    if (r.command == 1)
        return Open(ReadGuestString(Read32(a + 0x0C)), Read32(a + 0x10));

    if (r.fd >= kMaxFds || !s_fds[r.fd]) return {IPC_EINVAL, false, kBadFdTicks};
    std::shared_ptr<IOSDevice> dev = s_fds[r.fd];
    devOut = dev;

    switch (r.command)
    {
    case 2:   // close
        s_fds[r.fd].reset();
        return dev->Close();
    case 3:   // read
    case 4:   // write
    {
        const uint32_t buf = Read32(a + 0x0C), size = Read32(a + 0x10);
        if (!BufferOk(buf, size)) return {IPC_EINVAL};
        if (Trace())
        {
            const uint32_t w0 = size >= 4 && BufferOk(buf, 4) ? Read32(0x80000000 | buf) : 0;
            const uint32_t w1 = size >= 8 && BufferOk(buf + 4, 4) ? Read32(0x80000000 | (buf + 4)) : 0;
            LOG_INFO("IOS: {} fd {} ({}): {:#x} bytes at {:08x} [{:08x} {:08x}], LR {:08x}, calls {}", CommandName(r.command),
                     r.fd, dev->Name(), size, buf, w0, w1, GuestLR(), IOS_GuestCallChain());
        }
        return r.command == 3 ? dev->Read(buf, size) : dev->Write(buf, size);
    }
    case 5:   // seek
        return dev->Seek((int32_t)Read32(a + 0x0C), (int32_t)Read32(a + 0x10));
    case 6:   // ioctl
        r.ioctl = Read32(a + 0x0C);
        r.inAddr = Read32(a + 0x10);
        r.inSize = Read32(a + 0x14);
        r.outAddr = Read32(a + 0x18);
        r.outSize = Read32(a + 0x1C);
        if (!BufferOk(r.inAddr, r.inSize) || !BufferOk(r.outAddr, r.outSize)) return {IPC_EINVAL};
        return dev->Ioctl(r);
    default:  // ioctlv
    {
        r.ioctl = Read32(a + 0x0C);
        const uint32_t nIn = Read32(a + 0x10), nIo = Read32(a + 0x14), table = Read32(a + 0x18);
        if ((uint64_t)nIn + nIo > 64) return {IPC_EINVAL};
        if (!BufferOk(table, 8 * (nIn + nIo))) return {IPC_EINVAL};
        for (uint32_t i = 0; i < nIn + nIo; i++)
        {
            const IOVec v{Read32(0x80000000 | (table + 8 * i)), Read32(0x80000000 | (table + 8 * i + 4))};
            if (!BufferOk(v.addr, v.size)) return {IPC_EINVAL};
            (i < nIn ? r.in : r.io).push_back(v);
        }
        return dev->Ioctlv(r);
    }
    }
}

// (IOS.cpp ExecuteIPCCommand)
void Execute(uint32_t addr)
{
    IOS::HLE::EmulationKernel::Get().BindGuestThread();
    if (!PhysRangeOk(addr, 0x40))
    {
        LOG_ERROR("IOS: request block {:08x} is not in RAM; ignored", addr);
        return;
    }
    std::shared_ptr<IOSDevice> dev;
    const uint32_t command = Read32(0x80000000 | addr);
    IOSReply r = Handle(addr, dev);
    if (Trace() && command != 1)
    {
        const uint32_t a = 0x80000000 | addr;
        const std::string what = command == 6 || command == 7 ? std::format("ioctl {:#x}", Read32(a + 0x0C))
                                 : command == 3 || command == 4 ? std::format("{:#x} bytes", Read32(a + 0x10))
                                                                : std::string();
        LOG_INFO("IOS: {} fd {} ({}) {} -> {}", CommandName(command), Read32(a + 8), dev ? dev->Name() : "none", what,
                 r.pending ? std::string("answered later") : std::to_string(r.value));
    }
    if (r.pending) return;

    // Ensure replies happen in order
    const uint64_t now = Timebase_Now();
    uint64_t delay = r.delayTicks;
    if (s_lastReplyTime > now) delay += s_lastReplyTime - now;
    s_lastReplyTime = now + delay;
    IOS_SendDelayedReply(addr, r.value, delay);
}

// The new IOS is up (IOS.cpp FinishIOSBoot)
void OnBoot(uint64_t version, int64_t)
{
    Write32(0x80003140, (uint32_t)version);
    LOG_INFO("IOS: IOS{} is running", (uint32_t)version >> 16);
    IOS::HLE::EmulationKernel::Get().ResetFSCore();   // (/dev/fs starts again: /tmp cleared)
    IOS::HLE::ResetDIDevice();
    s_ipcPaused = false;
    IPC_GenerateAck();   // (the new IOS's acknowledgement)
    IOS_UpdateIPC();
}
}   // namespace

// ---------------------------------------------------------------- ios.h

std::shared_ptr<IOSDevice> MakeStubDevice(const std::string& name)
{
    using namespace IOS::HLE;
    return std::make_shared<HleDeviceFile>(std::make_shared<DeviceStub>(EmulationKernel::Get(), name), name);
}

void IOS_Init(const std::string& nandRoot)
{
    s_nandRoot = nandRoot;
    if (s_evtRequest < 0)
    {
        s_evtRequest = Sched_RegisterEvent("IOSRequest", OnRequest);
        s_evtReply = Sched_RegisterEvent("IOSReply", OnReply);
        s_evtBoot = Sched_RegisterEvent("IOSBoot", OnBoot);
    }
    DIBackend_Init();
    // (Boot_BS2Emu.cpp EmulatedBS2_Wii) a Wii game starts with its disc's data partition open in
    // /dev/di; main.cpp opened the disc before this
    if (!g_isGameCube) IOS::HLE::BootDIWithPartition(Disc_PartitionOffset());
    // (the NAND is only read or changed from the first request on; nothing on disk changes here)
    IOS::HLE::EmulationKernel::Get().SetFS(std::make_shared<IOS::HLE::FS::NandHostFileSystem>(nandRoot));
}

const std::string& IOS_NandRoot() { return s_nandRoot; }

// (IOS.cpp EnqueueIPCRequest) IOS takes between 5 and 10 us to acknowledge a request
void IOS_EnqueueRequest(uint32_t addr)
{
    if (Trace()) LOG_INFO("IOS: request {:08x} queued at {}", addr, Timebase_Now());
    Sched_ScheduleIn(s_evtRequest, kAckTicks, addr);
}

// (IOS.cpp UpdateIPC)
void IOS_UpdateIPC()
{
    if (s_ipcPaused || !IPC_IsReady()) return;

    if (!s_requests.empty())
    {
        IPC_ClearX1();
        IPC_GenerateAck();
        const uint32_t addr = s_requests.front();
        s_requests.pop_front();
        Execute(addr);
        return;
    }

    if (!s_replies.empty())
    {
        if (Trace()) LOG_INFO("IOS: reply to {:08x} delivered at {}", s_replies.front(), Timebase_Now());
        IPC_GenerateReply(s_replies.front());
        s_replies.pop_front();
    }
}

// (IOS.cpp EnqueueIPCReply)
void IOS_SendDelayedReply(uint32_t addr, int32_t value, uint64_t delay)
{
    if (!PhysRangeOk(addr, 0x40))
    {
        LOG_ERROR("IOS: reply to request block {:08x}, which is not in RAM; dropped", addr);
        return;
    }
    const uint32_t a = 0x80000000 | addr;
    const uint32_t command = Read32(a);
    Write32(a + 4, (uint32_t)value);
    // IOS writes back the command that was responded to in the FD field.
    Write32(a + 8, command);
    // IOS also overwrites the command type with the reply type.
    Write32(a, 8);
    Sched_ScheduleIn(s_evtReply, delay, addr);
}

// (IOS.cpp BootIOS, GetIOSBootTicks; VersionInfo.cpp)
bool IOS_Reload(uint64_t titleId)
{
    if ((titleId >> 32) != 1) return false;
    const uint32_t number = (uint32_t)titleId;
    uint32_t version = 0;
    for (const IOS::HLE::MemoryValues& v : IOS::HLE::GetMemoryValues())
        if (v.ios_number == number && number >= 30) version = v.ios_version;
    if (!version) return false;

    LOG_INFO("IOS: the game reloads IOS, now IOS{}", number);
    for (std::shared_ptr<IOSDevice>& dev : s_fds)
    {
        if (dev) dev->Close();
        dev.reset();
    }
    // (the old IOS's devices are gone: STM's pending event hook is dropped, never answered)
    IOS::HLE::ResetSTMDevices();
    s_requests.clear();
    // IOS suspends regular PPC<->ARM IPC before loading a new IOS.
    s_ipcPaused = true;
    Sched_ScheduleIn(s_evtBoot, 2'600'000, version);
    return true;
}

std::string IOS_GuestCallChain(int depth)
{
    if (!g_curThread) return {};
    std::string out;
    auto inRange = [](uint32_t a) { return a >= 0x80000000 && a <= 0x935FFFFF - 8; };
    uint32_t frame = g_curThread->ctx.r[1];
    if (!inRange(frame)) return {};
    frame = Read32(frame);   // (the caller's frame: where this function saved its LR)
    for (int i = 0; i < depth && inRange(frame); i++)
    {
        out += std::format("{:08x} ", Read32(frame + 4));
        frame = Read32(frame);
    }
    return out;
}

std::string ReadGuestString(uint32_t addr, uint32_t limit)
{
    std::string s;
    for (uint32_t i = 0; i < limit && PhysRangeOk(addr + i, 1); i++)
    {
        const char c = (char)*PhysPtr(addr + i);
        if (!c) break;
        s += c;
    }
    return s;
}

// ---------------------------------------------------------------- leaving the game

void IOS::HLE::IOS_LeaveGame(const std::string& what)
{
    LOG_INFO("IOS: the game asked to exit ({}); LR {:08x}, calls {}", what, GuestLR(), IOS_GuestCallChain());
    Gamepad_StopRumble();
    Platform_ExitProcess(0);
}

void IOS::HLE::IOS_HotReset()
{
    LOG_INFO("IOS: the game asked for a reset; starting it again");
    Platform_Restart(false, false);
}
