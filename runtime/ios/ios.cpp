// SPDX-License-Identifier: GPL-2.0-only
// IOS kernel HLE: IPC request queue and device dispatch.
#include "ios.h"
#include "../hw/hw.h"
#include "../kernel/memory.h"
#include "../kernel/scheduler.h"
#include "../log.h"
#include "../kernel/threads.h"
#include "usb/usb_compat.h"
#include "../cpu/cpu.h"

#include <deque>
#include <format>
#include <map>

static std::string s_nandRoot;
static std::shared_ptr<IOSDevice> s_fds[32];
static std::deque<uint32_t> s_requestQueue;
static std::deque<uint32_t> s_replyQueue;
static int s_evtEnqueue = -1;
static int s_evtReply = -1;
static int s_evtReloadDone = -1;
static bool s_reloading = false;   // (IOS_Reload: no requests taken until the new IOS is up)

bool IPC_IsReady();
void IPC_ClearX1();

const std::string& IOS_NandRoot() { return s_nandRoot; }

std::string ReadGuestString(uint32_t phys, uint32_t maxLen)
{
    const char* p = (const char*)PhysPtr(phys);
    size_t n = strnlen(p, maxLen);
    return std::string(p, n);
}

IOSReply IOSDevice::Ioctl(const IOSRequest& r)
{
    LOG_WARN("IOS: {} unhandled ioctl {:x} (in {:x}/{:x} out {:x}/{:x})", m_name, r.ioctl, r.inAddr, r.inSize, r.outAddr, r.outSize);
    return { IPC_EINVAL };
}

IOSReply IOSDevice::Ioctlv(const IOSRequest& r)
{
    LOG_WARN("IOS: {} unhandled ioctlv {:x} ({} in, {} io)", m_name, r.ioctl, r.in.size(), r.io.size());
    return { IPC_EINVAL };
}

// ------------------------------------------------------------------ stub device
class StubDevice : public IOSDevice
{
public:
    using IOSDevice::IOSDevice;
    IOSReply Ioctl(const IOSRequest& r) override
    {
        LOG_INFO("IOS: stub {} ioctl {:x}", m_name, r.ioctl);
        return { IPC_SUCCESS };
    }
    IOSReply Ioctlv(const IOSRequest& r) override
    {
        LOG_INFO("IOS: stub {} ioctlv {:x}", m_name, r.ioctl);
        return { IPC_SUCCESS };
    }
};
std::shared_ptr<IOSDevice> MakeStubDevice(const std::string& name) { return std::make_shared<StubDevice>(name); }

// ------------------------------------------------------------------ open
static std::shared_ptr<IOSDevice> OpenDevice(const std::string& path, uint32_t mode, int32_t* err)
{
    *err = IPC_SUCCESS;
    if (path == "/dev/di") return MakeDIDevice();
    if (path == "/dev/es") return MakeESDevice();
    if (path == "/dev/fs") return MakeFSDevice();
    if (path == "/dev/stm/immediate") return MakeSTMImmediate();
    if (path == "/dev/stm/eventhook") return MakeSTMEventHook();
    if (path == "/dev/net/kd/request") return MakeKDRequest();
    if (path == "/dev/net/kd/time") return MakeKDTime();
    if (path == "/dev/sdio/slot0")
    {
        // the SD card slot: a card image in the game's data folder, else empty (dev_sdio.cpp)
        std::shared_ptr<IOSDevice> MakeSDIODevice();
        return MakeSDIODevice();
    }
    if (path.rfind("/dev/usb/", 0) == 0)
    {
        // USB (ios/usb/: Dolphin's /dev/usb/hid, /dev/usb/ven, /dev/usb/oh0 and the emulated
        // devices plugged into them); absent when this IOS hasn't the module
        if (auto d = IOS::HLE::OpenUsbDevice(path, err)) return d;
        LOG_INFO("IOS: open {} -> ENOENT", path);
        return nullptr;
    }
    if (path.rfind("/dev/", 0) == 0)
    {
        // Devices we do not provide (Bluetooth, the rest of the network...): report absent.
        LOG_INFO("IOS: open {} -> ENOENT", path);
        *err = IPC_ENOENT;
        return nullptr;
    }
    // NAND file
    return MakeNandFile(path, mode, err);
}

// ------------------------------------------------------------------ request handling
// A buffer the game hands a device: in RAM, or empty. The devices copy to and from it with
// the game's address and size as they are; one outside RAM would read or write past the
// game's memory on the PC (a crash, or worse). Checked here once for every device.
static bool BufferOk(uint32_t addr, uint32_t size) { return size == 0 || PhysRangeOk(addr, size); }

static void ExecuteRequest(uint32_t addr)
{
    // (the request block itself: in RAM, or there is nothing to read or answer)
    if (!PhysRangeOk(addr, 0x40))
    {
        LOG_ERROR("IOS: request at {:08x} is outside RAM; ignored", addr);
        return;
    }
    IOSRequest r{};
    r.addr = addr;
    r.cmd = Read32(0x80000000 | addr);
    r.fd = (int32_t)Read32(0x80000000 | (addr + 8));
    uint32_t a = 0x80000000 | addr;
    IOSReply reply;
    std::shared_ptr<IOSDevice> dev = (r.fd >= 0 && r.fd < 32) ? s_fds[r.fd] : nullptr;

    switch (r.cmd)
    {
    case IPC_CMD_OPEN:
    {
        std::string path = ReadGuestString(Read32(a + 0x0C));
        uint32_t mode = Read32(a + 0x10);
        int fd = -1;
        for (int i = 0; i < 32; i++)
            if (!s_fds[i]) { fd = i; break; }
        if (fd < 0) { reply.value = FS_ENFILE; break; }
        int32_t err;
        auto d = OpenDevice(path, mode, &err);
        if (!d) { reply.value = err; LOG_INFO("IOS: open {} failed ({})", path, err); break; }
        IOSReply o = d->Open(path, mode);
        if (o.value < 0) { reply = o; break; }
        s_fds[fd] = d;
        reply.value = fd;
        LOG_INFO("IOS: open {} (mode {}) -> fd {}", path, mode, fd);
        break;
    }
    case IPC_CMD_CLOSE:
        if (!dev) { reply.value = IPC_EINVAL; break; }
        reply = dev->Close();
        s_fds[r.fd].reset();
        break;
    case IPC_CMD_READ:
        if (!dev || !BufferOk(Read32(a + 0x0C), Read32(a + 0x10))) { reply.value = IPC_EINVAL; break; }
        reply = dev->Read(Read32(a + 0x0C), Read32(a + 0x10));
        break;
    case IPC_CMD_WRITE:
        if (!dev || !BufferOk(Read32(a + 0x0C), Read32(a + 0x10))) { reply.value = IPC_EINVAL; break; }
        reply = dev->Write(Read32(a + 0x0C), Read32(a + 0x10));
        break;
    case IPC_CMD_SEEK:
        if (!dev) { reply.value = IPC_EINVAL; break; }
        reply = dev->Seek((int32_t)Read32(a + 0x0C), Read32(a + 0x10));
        break;
    case IPC_CMD_IOCTL:
        if (!dev) { reply.value = IPC_EINVAL; break; }
        r.ioctl = Read32(a + 0x0C);
        r.inAddr = Read32(a + 0x10);
        r.inSize = Read32(a + 0x14);
        r.outAddr = Read32(a + 0x18);
        r.outSize = Read32(a + 0x1C);
        if (!BufferOk(r.inAddr, r.inSize) || !BufferOk(r.outAddr, r.outSize)) { reply.value = IPC_EINVAL; break; }
        reply = dev->Ioctl(r);
        break;
    case IPC_CMD_IOCTLV:
    {
        if (!dev) { reply.value = IPC_EINVAL; break; }
        r.ioctl = Read32(a + 0x0C);
        uint32_t nIn = Read32(a + 0x10);
        uint32_t nIo = Read32(a + 0x14);
        uint32_t vec = Read32(a + 0x18);
        // (the game's counts: real requests have a few vectors; billions would run out of
        // memory building the list)
        if ((uint64_t)nIn + nIo > 64 || !BufferOk(vec, 8 * (nIn + nIo))) { reply.value = IPC_EINVAL; break; }
        bool ok = true;
        for (uint32_t i = 0; i < nIn + nIo; i++)
        {
            IOVec v{ Read32(0x80000000 | (vec + 8 * i)), Read32(0x80000000 | (vec + 8 * i + 4)) };
            ok &= BufferOk(v.addr, v.size);
            (i < nIn ? r.in : r.io).push_back(v);
        }
        if (!ok) { reply.value = IPC_EINVAL; break; }
        reply = dev->Ioctlv(r);
        break;
    }
    default:
        LOG_ERROR("IOS: unknown IPC command {} at {:08x}", r.cmd, addr);
        reply.value = IPC_EINVAL;
        break;
    }
    // RECOMP_IOS_TRACE=1: every request and its answer (which call of a game's save code fails)
    static const bool trace = getenv("RECOMP_IOS_TRACE") != nullptr;
    if (trace && r.cmd != IPC_CMD_OPEN)
    {
        static const char* kCmd[] = { "?", "open", "close", "read", "write", "seek", "ioctl", "ioctlv" };
        LOG_INFO("IOS trace: {:08x} {} {} ({}) {:x} -> {}{}", addr, r.cmd < 8 ? kCmd[r.cmd] : "?", r.fd, dev ? dev->Name() : std::string("-"),
                 r.cmd == IPC_CMD_IOCTL || r.cmd == IPC_CMD_IOCTLV ? r.ioctl : (r.cmd == IPC_CMD_READ || r.cmd == IPC_CMD_WRITE ? Read32(a + 0x10) : 0),
                 reply.value, reply.pending ? " (later)" : "");
        if (r.cmd == IPC_CMD_READ || r.cmd == IPC_CMD_WRITE)   // (the buffer: where, and how it starts)
            LOG_INFO("IOS trace:   buffer {:08x}: {:08x} {:08x}; lr {:08x}, chain: {}", Read32(a + 0x0C), Read32(0x80000000 | Read32(a + 0x0C)),
                     Read32(0x80000000 | (Read32(a + 0x0C) + 4)), g_curThread ? g_curThread->ctx.lr : 0, IOS_GuestCallChain());
    }
    if (!reply.pending)
        IOS_SendDelayedReply(addr, reply.value, reply.delayTicks);
}

std::string IOS_GuestCallChain(int depth)
{
    std::string bt;
    if (!g_curThread) return bt;
    uint32_t fp = g_curThread->ctx.r[1];
    for (int i = 0; i < depth && fp >= 0x80000000 && fp < 0x93600000; i++)
    {
        uint32_t nx = Read32(fp);   // the back chain: the caller's frame
        if (nx < 0x80000000 || nx >= 0x93600000) break;
        bt += std::format("{:08x} ", Read32(nx + 4));   // its saved LR: where the call returns to
        fp = nx;
    }
    return bt;
}

void IOS_SendDelayedReply(uint32_t addr, int32_t value, uint64_t delayTicks)
{
    uint32_t a = 0x80000000 | addr;
    uint32_t cmd = Read32(a);
    Write32(a + 4, (uint32_t)value);
    Write32(a + 8, cmd);
    Write32(a, IPC_REPLY);
    Sched_ScheduleIn(s_evtReply, delayTicks, addr);
}

static void OnEnqueue(uint64_t addr, int64_t)
{
    s_requestQueue.push_back((uint32_t)addr);
    IOS_UpdateIPC();
}

static void OnReply(uint64_t addr, int64_t)
{
    s_replyQueue.push_back((uint32_t)addr);
    IOS_UpdateIPC();
}

void IOS_EnqueueRequest(uint32_t addr)
{
    static const bool trace = getenv("RECOMP_IOS_TRACE") != nullptr;
    if (trace) LOG_INFO("IOS trace: request {:08x} at tb {}", addr, Timebase_Now());
    Sched_ScheduleIn(s_evtEnqueue, 500, addr);
}

void IOS_UpdateIPC()
{
    if (s_reloading || !IPC_IsReady())
        return;
    if (!s_requestQueue.empty())
    {
        uint32_t addr = s_requestQueue.front();
        s_requestQueue.pop_front();
        IPC_ClearX1();
        IPC_GenerateAck();
        ExecuteRequest(addr);
        return;
    }
    if (!s_replyQueue.empty())
    {
        uint32_t addr = s_replyQueue.front();
        s_replyQueue.pop_front();
        static const bool trace = getenv("RECOMP_IOS_TRACE") != nullptr;
        if (trace) LOG_INFO("IOS trace: reply to {:08x} ({}) at tb {}", addr, (int32_t)Read32(0x80000000 | (addr + 4)), Timebase_Now());
        IPC_GenerateReply(addr);
    }
}

// IOS reload, as Dolphin (IOS/ES/ES.cpp ESDevice::Launch -> LaunchIOS, IOS/IOS.cpp BootIOS and
// FinishIOSBoot): the request that asked for it gets no reply (IOS restarts), only the
// acknowledgement it already had and, once the new IOS is up (2.6 million timebase ticks for
// IOS28 and newer, GetIOSBootTicks), a second one; the new IOS writes its version to 0x3140
// (SetupMemory, MemorySetupType::IOSReload; the memory ranges of IOS30 and newer are the same as
// the IOS55 ones boot.cpp writes). Versions from Dolphin's IOS/VersionInfo.cpp.
static uint32_t IOSVersionWord(uint16_t ios)
{
    static const std::pair<uint16_t, uint32_t> kVersions[] = {
        { 30, 0x1e0a10 }, { 31, 0x1f0e18 }, { 33, 0x210e18 }, { 34, 0x220e18 }, { 35, 0x230e18 },
        { 36, 0x240e18 }, { 37, 0x25161f }, { 38, 0x26101c }, { 40, 0x280911 }, { 41, 0x290e17 },
        { 43, 0x2b0e17 }, { 45, 0x2d0e17 }, { 46, 0x2e0e17 }, { 48, 0x30101c }, { 50, 0x321319 },
        { 51, 0x331219 }, { 52, 0x34161d }, { 53, 0x35161f }, { 55, 0x37161f }, { 56, 0x38161e },
        { 57, 0x39171f }, { 58, 0x3a1820 }, { 59, 0x3b2421 }, { 60, 0x3c181e }, { 61, 0x3d161e },
        { 62, 0x3e191e }, { 70, 0x461a1f }, { 80, 0x501b20 },
    };
    for (auto& [n, v] : kVersions)
        if (n == ios) return v;
    return 0;
}

static void OnReloadDone(uint64_t titleId, int64_t)
{
    Write32(0x80003140, IOSVersionWord((uint16_t)titleId));
    s_reloading = false;
    LOG_INFO("IOS: IOS{} is up", (uint32_t)titleId & 0xFFFF);
    IPC_GenerateAck();
    IOS_UpdateIPC();
}

bool IOS_Reload(uint64_t iosTitleId)
{
    uint16_t ios = (uint16_t)iosTitleId;
    if ((iosTitleId >> 32) != 1 || !IOSVersionWord(ios))
        return false;
    LOG_INFO("IOS: reloading to IOS{} (the game asked for it)", ios);
    for (auto& f : s_fds) f.reset();   // (the new IOS has none of the old one's files open)
    s_requestQueue.clear();
    s_reloading = true;
    Sched_ScheduleIn(s_evtReloadDone, 2'600'000, iosTitleId);
    return true;
}

void IOS_Init(const std::string& nandRoot)
{
    s_nandRoot = nandRoot;
    s_evtEnqueue = Sched_RegisterEvent("IOSEnqueue", OnEnqueue);
    s_evtReply = Sched_RegisterEvent("IOSReply", OnReply);
    s_evtReloadDone = Sched_RegisterEvent("IOSReloadDone", OnReloadDone);
}
