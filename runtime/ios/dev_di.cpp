// SPDX-License-Identifier: GPL-2.0-only
// /dev/di : disc drive interface
#include "ios.h"
#include "disc.h"
#include "../kernel/memory.h"
#include "../log.h"
#include "../kernel/scheduler.h"
#include "../cpu/ppc_context.h"
#include "../cpu/cpu.h"
#include <algorithm>
#include <thread>
#include <mutex>
#include <deque>
#include <condition_variable>
#include <atomic>

#include <vector>

enum DIResult : int32_t
{
    DI_SUCCESS = 1,
    DI_DRIVE_ERROR = 2,
    DI_COVER_CLOSED = 4,
    DI_SECURITY_ERROR = 32,
    DI_BAD_ARGUMENT = 128,
};

static bool s_partitionOpen = true;
// what DVDLowGetLength answers (Dolphin's IOS DI m_last_length): the last DMA command's length,
// or after a decrypting read its offset ("an actual mistake in IOS")
static uint32_t s_lastLength = 0;
static uint32_t s_lastError = 0;   // the system menu opened it before launching us

static uint64_t ReadTicks(uint32_t len)
{
    // ~10 MB/s plus fixed latency: keeps loading sequences in a realistic order
    return 6000 + (uint64_t)len * 6;
}

// Disc reads run on an I/O thread so the game thread never blocks on host file I/O
// (synchronous reads stalled it for milliseconds while streamed sounds refilled,
// delaying audio interrupts: stutter). Completions are handed back to the game thread
// and replied after the same modelled drive latency as before. A single worker keeps
// reads in order.
namespace
{
struct ReadJob { uint32_t replyAddr; uint64_t pos; uint32_t len; uint32_t outAddr; bool raw; uint64_t readyTb; };
struct ReadDone { uint32_t replyAddr; uint64_t readyTb; };
std::mutex s_jobMutex;
std::condition_variable s_jobCv;
std::deque<ReadJob> s_jobs;
std::mutex s_doneMutex;
std::deque<ReadDone> s_done;
std::atomic<bool> s_doneAvail{ false };
bool s_workerStarted = false;

void ReadWorker()
{
    for (;;)
    {
        ReadJob j;
        {
            std::unique_lock lk(s_jobMutex);
            s_jobCv.wait(lk, [] { return !s_jobs.empty(); });
            j = s_jobs.front();
            s_jobs.pop_front();
        }
        if (j.raw) Disc_ReadRaw(j.pos, j.len, PhysPtr(j.outAddr));
        else Disc_ReadPartition(j.pos, j.len, PhysPtr(j.outAddr));
        {
            std::lock_guard lk(s_doneMutex);
            s_done.push_back({ j.replyAddr, j.readyTb });
        }
        s_doneAvail = true;
        g_ppcIrqPending = 1;
        Sched_WakeIdle();
    }
}

// Replies in the order the commands came, as /dev/di answers them: IOS runs one DI command
// at a time and queues the next until it is done (Dolphin's IOS DI m_commands_to_execute).
// Before, a command answered at once overtook a disc read still on its way, and the old SDK's
// DVD layer (dvd_broadway: its contexts are handed out and freed in order) took the early reply
// for the read's context: "(doTransactionCallback) Error - context mangled!", then
// "(newContext) ERROR: freeDvdContext.inUse (#0) is true", spinning in DVDLowClearCoverInterrupt
// (LEGO Indiana Jones, RECOMPARCH-K/M). Game thread only (Ioctl and the poll hook).
struct OrderedReply { uint32_t addr; int32_t value; bool done; uint64_t readyTb; };
std::deque<OrderedReply> s_ordered;
uint64_t s_lastReplyTb = 0;   // when the last reply sent is due

void SendInOrder(uint32_t addr, int32_t value, uint64_t readyTb)
{
    uint64_t now = Timebase_Now();
    uint64_t tb = std::max(readyTb, s_lastReplyTb + 1);
    s_lastReplyTb = tb;
    IOS_SendDelayedReply(addr, value, tb > now ? tb - now : 1);
}

// sends the replies at the front of the queue that are ready (everything before them is sent)
void FlushOrdered()
{
    while (!s_ordered.empty() && s_ordered.front().done)
    {
        OrderedReply o = s_ordered.front();
        s_ordered.pop_front();
        static const bool trace = getenv("RECOMP_IOS_TRACE") != nullptr;
        if (trace) LOG_INFO("DI trace: reply to request block {:08x} ({}), due tb {}", (unsigned)o.addr, o.value, o.readyTb);
        SendInOrder(o.addr, o.value, o.readyTb);
    }
}

// game thread (scheduler poll hook)
void DeliverReadCompletions()
{
    if (!s_doneAvail.exchange(false)) return;
    std::deque<ReadDone> done;
    {
        std::lock_guard lk(s_doneMutex);
        done.swap(s_done);
    }
    for (auto& d : done)
        for (OrderedReply& o : s_ordered)
            if (o.addr == d.replyAddr && !o.done)
            {
                o.done = true;
                o.value = DI_SUCCESS;
                o.readyTb = d.readyTb;
                break;
            }
    FlushOrdered();
}

// A reply the handler gave at once (not a read): in order after any still on their way
IOSReply Ordered(const IOSRequest& r, IOSReply rep)
{
    if (rep.pending) return rep;   // (a read: QueueRead put it in the queue)
    uint64_t readyTb = Timebase_Now() + rep.delayTicks;
    if (!s_ordered.empty())
    {
        s_ordered.push_back({ r.addr, rep.value, true, readyTb });
        IOSReply later;
        later.pending = true;
        return later;
    }
    // nothing waiting: the IOS layer sends it, no earlier than the last reply
    uint64_t tb = std::max(readyTb, s_lastReplyTb + 1);
    s_lastReplyTb = tb;
    rep.delayTicks = tb - Timebase_Now();
    return rep;
}

IOSReply QueueRead(const IOSRequest& r, uint64_t pos, uint32_t len, bool raw)
{
    if (!s_workerStarted)
    {
        s_workerStarted = true;
        Sched_AddPollHook(DeliverReadCompletions);
        std::thread(ReadWorker).detach();
    }
    uint64_t readyTb = Timebase_Now() + ReadTicks(len);
    {
        std::lock_guard lk(s_jobMutex);
        s_jobs.push_back({ r.addr, pos, len, r.outAddr, raw, readyTb });
    }
    s_ordered.push_back({ r.addr, DI_SUCCESS, false, 0 });
    static const bool trace = getenv("RECOMP_IOS_TRACE") != nullptr;
    if (trace)
        LOG_INFO("DI trace: read {} bytes at {:x} to {:x} (request block {:08x}, reply due tb {}, {} waiting)", len, pos,
                 r.outAddr, (unsigned)r.addr, readyTb, s_ordered.size());
    s_jobCv.notify_one();
    IOSReply rep;
    rep.pending = true;
    return rep;
}
}   // namespace

class DIDevice : public IOSDevice
{
public:
    DIDevice() : IOSDevice("/dev/di") {}

    IOSReply Ioctl(const IOSRequest& r) override { return Ordered(r, IoctlNow(r)); }
    IOSReply Ioctlv(const IOSRequest& r) override { return Ordered(r, IoctlvNow(r)); }

    IOSReply IoctlNow(const IOSRequest& r)
    {
        uint32_t cmd = Read32(0x80000000 | r.inAddr) >> 24;
        uint32_t in = 0x80000000 | r.inAddr;
        LOG_DEBUG("DI ioctl {:02x} in[{:08x} {:08x} {:08x}] out {:x}", cmd, Read32(in), Read32(in + 4), Read32(in + 8), r.outSize);
        switch (cmd)
        {
        case 0x12:   // inquiry
            memset(PhysPtr(r.outAddr), 0, r.outSize);
            if (r.outSize >= 8) { Write32(0x80000000 | r.outAddr, 0x00000002); Write32(0x80000000 | (r.outAddr + 4), 0x20060526); }
            return { DI_SUCCESS };
        case 0x70:   // read disk id
            memcpy(PhysPtr(r.outAddr), Disc_Header(), std::min<uint32_t>(r.outSize, 0x20));
            return { DI_SUCCESS };
        case 0x71:   // read (decrypted, partition-relative, offset >> 2)
        {
            uint32_t len = Read32(in + 4);
            uint64_t pos = (uint64_t)Read32(in + 8) << 2;
            if (!s_partitionOpen) return { DI_SECURITY_ERROR };
            if (r.outSize < len) return { DI_SECURITY_ERROR };
            s_lastLength = (uint32_t)pos;
            LOG_DEBUG("DI read disc {:x} len {:x} -> {:08x}", pos, len, r.outAddr);
            return QueueRead(r, pos, len, false);
        }
        case 0x79:   // wait for cover close
            return { DI_COVER_CLOSED };
        case 0x7A:   // get cover register
            if (r.outSize >= 4) Write32(0x80000000 | r.outAddr, 0);
            return { DI_SUCCESS };
        case 0x7E:   // notify reset
            return { DI_SUCCESS };
        case 0x7F:   // set spin-up flag: not a valid command (Dolphin rejects it)
            return { DI_BAD_ARGUMENT };
        case 0x83:   // get length
            if (r.outSize >= 4) Write32(0x80000000 | r.outAddr, s_lastLength);
            return { DI_SUCCESS };
        case 0x84:   // get the immediate buffer
            if (r.outSize >= 4) Write32(0x80000000 | r.outAddr, 0);
            return { DI_SUCCESS };
        case 0x85: case 0x86: case 0x87: case 0x89:
            return { DI_SUCCESS };
        case 0x88:   // get cover status: disc inserted
            if (r.outSize >= 4) Write32(0x80000000 | r.outAddr, 2);
            return { DI_SUCCESS };
        case 0x8A:   // reset
            return { DI_SUCCESS };
        case 0x8C:   // close partition
            s_partitionOpen = false;
            return { DI_SUCCESS };
        case 0x8D:   // unencrypted read (raw disc)
        {
            uint32_t len = Read32(in + 4);
            uint32_t pos32 = Read32(in + 8);
            // IOS allows the system area and two small ranges past the end of a single-layer and
            // a dual-layer disc, which games read to check how the drive answers ("error #001",
            // an anti-modchip check); anything else is refused (Dolphin's DVDLowUnencryptedRead)
            uint32_t end = pos32 + (len >> 2);
            auto within = [&](uint32_t a, uint32_t b) { return a <= pos32 && pos32 <= b && a <= end && end <= b; };
            if (!within(0, 0x14000) && !within(0x460A0000, 0x460A0008) && !within(0x7ED40000, 0x7ED40008))
            {
                LOG_WARN("DI: unencrypted read of {:08x} outside what IOS allows: security error", pos32);
                return { DI_SECURITY_ERROR };
            }
            if (pos32 >= 0x14000)
            {
                // the probes past the end: the drive fails them with "logical block address
                // out of range", as it does on a single-layer disc
                s_lastError = 0x00052100;
                return { DI_DRIVE_ERROR, false, 20000 };
            }
            uint64_t pos = (uint64_t)pos32 << 2;
            s_lastLength = len;
            return QueueRead(r, pos, len, true);
        }
        case 0x8E:   // enable DVD video: rejected (as Dolphin)
            return { DI_SECURITY_ERROR };
        case 0x8B: case 0x90: case 0x91: case 0x92: case 0x93: case 0x94:
            // the partition commands as an ioctl, not an ioctlv: rejected, as Dolphin does
            // (its GameQuirk UsesDifferentPartitionCommand)
            LOG_WARN("DI: partition command {:02x} as an ioctl: rejected", cmd);
            return { DI_SECURITY_ERROR };
        case 0x95: case 0x96:   // status / control register
            if (r.outSize >= 4) Write32(0x80000000 | r.outAddr, 0);
            return { DI_SUCCESS };
        case 0xA4:   // report key: rejected by retail drives (used as a hardware check)
            s_lastError = 0x00052000;
            return { DI_DRIVE_ERROR };
        case 0xAB:   // seek
            return { DI_SUCCESS };
        case 0xD0: case 0xD1:   // read DVD / DVD config: not a Wii disc command (Dolphin: invalid command)
            s_lastError = 0x00052000;
            return { DI_DRIVE_ERROR };
        case 0xDA:   // read the disc's BCA (DVDLowReadDiskBca)
            // Dolphin's answer (HW/DVD/DVDInterface.cpp, DICommand::ReadBCA): 0x33 zero bytes,
            // then a 1. New Super Mario Bros. Wii checks exactly that (most other discs have
            // 0x34 zeros and never read it); a drive error here was its "An error has
            // occurred" screen at boot.
            s_lastLength = 0x40;
            if (r.outSize)
            {
                memset(PhysPtr(r.outAddr), 0, std::min<uint32_t>(r.outSize, 0x40));
                if (r.outSize > 0x33) Write8(0x80000000 | (r.outAddr + 0x33), 1);
            }
            return { DI_SUCCESS };
        case 0xD2:   // stop laser
        case 0xD9:   // offset
        case 0xDB:   // request disc status
        case 0xDC:   // request retry number
        case 0xDD:   // set maximum rotation
        case 0xDF:   // ser meas control
            // drive commands a retail Wii drive answers as invalid: a drive error with "invalid
            // command" for DVDLowRequestError (Dolphin's DVDInterface ExecuteCommand; its
            // GameQuirks UsesDVDLowStopLaser, Offset, RequestDiscStatus, RequestRetryNumber,
            // SerMeasControl, which it logs as errors)
            LOG_INFO("DI: drive command {:02x}: invalid command (as a retail drive)", cmd);
            s_lastError = 0x00052000;
            return { DI_DRIVE_ERROR };
        case 0xE0:   // request error
            if (r.outSize >= 4) Write32(0x80000000 | r.outAddr, s_lastError);
            s_lastError = 0;
            return { DI_SUCCESS };
        case 0xE3:   // stop motor
            return { DI_SUCCESS };
        case 0xE4:   // audio buffer config
            return { DI_SUCCESS };
        default:
            // (Dolphin: "Unknown ioctl", a security error)
            LOG_WARN("DI: unknown ioctl command {:02x}: security error", cmd);
            return { DI_SECURITY_ERROR };
        }
    }

    IOSReply IoctlvNow(const IOSRequest& r)
    {
        uint32_t cmd = r.in.empty() ? 0 : Read32(0x80000000 | r.in[0].addr) >> 24;
        LOG_INFO("DI ioctlv {:02x}", cmd);
        switch (cmd)
        {
        case 0x8B:   // open partition: out[0] = TMD, out[1] = error code
        {
            s_partitionOpen = true;
            std::vector<uint8_t> tmd;
            FILE* f = nullptr;
            std::string p = Disc_DataDir() + "/tmd.bin";
            if (!fopen_s(&f, p.c_str(), "rb") && f)
            {
                fseek(f, 0, SEEK_END);
                tmd.resize(ftell(f));
                fseek(f, 0, SEEK_SET);
                fread(tmd.data(), 1, tmd.size(), f);
                fclose(f);
            }
            if (!r.io.empty())
                memcpy(PhysPtr(r.io[0].addr), tmd.data(), std::min<size_t>(tmd.size(), r.io[0].size));
            if (r.io.size() > 1 && r.io[1].size >= 4)
                Write32(0x80000000 | r.io[1].addr, 0);
            return { DI_SUCCESS };
        }
        default:
            LOG_WARN("DI: unhandled ioctlv command {:02x}", cmd);
            return { DI_BAD_ARGUMENT };
        }
    }
};

std::shared_ptr<IOSDevice> MakeDIDevice() { return std::make_shared<DIDevice>(); }
