// SPDX-License-Identifier: GPL-2.0-or-later
// /dev/di's reads and replies (di_backend.h).
#include "di_backend.h"

#include "disc.h"
#include "ios.h"
#include "../cpu/cpu.h"
#include "../cpu/ppc_context.h"
#include "../kernel/memory.h"
#include "../kernel/scheduler.h"
#include "../log.h"

#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace
{
// One command waiting for its reply
struct Pending
{
    uint32_t request = 0;
    int32_t value = 0;
    uint64_t due = 0;              // timebase
    bool isRead = false;
    std::atomic<bool> done{false}; // (a read: set by the I/O thread when the data is in memory)
    uint32_t immAddr = 0, immValue = 0;
};

// A read for the I/O thread
struct PendingDiscRead
{
    std::shared_ptr<Pending> pending;
    bool raw = false;
    uint64_t offset = 0;
    uint32_t length = 0;
    uint32_t dest = 0;
};

std::deque<std::shared_ptr<Pending>> s_replies;   // (game thread only) in command order
uint64_t s_lastDue = 0;
int s_event = -1;
uint64_t s_eventDue = 0;   // the due time of the DIReply event scheduled last (0: none outstanding)
bool s_hooked = false;

std::mutex s_jobLock;
std::condition_variable s_jobWake;
std::deque<PendingDiscRead> s_waitingReads;
bool s_ioWorkerLaunched = false;

bool Trace()
{
    static const bool on = std::getenv("RECOMP_IOS_TRACE") != nullptr;
    return on;
}

// The I/O thread: reads in the order they were queued, straight into guest memory
void IoThread()
{
    for (;;)
    {
        PendingDiscRead job;
        {
            std::unique_lock g(s_jobLock);
            s_jobWake.wait(g, [] { return !s_waitingReads.empty(); });
            job = std::move(s_waitingReads.front());
            s_waitingReads.pop_front();
        }
        if (job.length && PhysRangeOk(job.dest, job.length))
        {
            uint8_t* out = PhysPtr(job.dest);
            if (job.raw) Disc_ReadRaw(job.offset, job.length, out);
            else Disc_ReadPartition(job.offset, job.length, out);
        }
        job.pending->done.store(true, std::memory_order_release);
        // (the game's thread collects it at its next interrupt check, or wakes up for it)
        g_ppcIrqPending = 1;
        Sched_WakeIdle();
    }
}

// Sends every reply that is ready, in order; arranges to be called again for the next one
void Pump()
{
    while (!s_replies.empty())
    {
        const std::shared_ptr<Pending>& p = s_replies.front();
        if (p->isRead && !p->done.load(std::memory_order_acquire)) return;   // (the poll hook comes back)
        const uint64_t now = Timebase_Now();
        if (now < p->due)
        {
            // (one event per due time: every poll before it comes here again)
            if (s_eventDue != p->due)
            {
                s_eventDue = p->due;
                Sched_ScheduleAt(s_event, p->due, p->due);
            }
            return;
        }
        if (p->immAddr && PhysRangeOk(p->immAddr, 4)) Write32(0x80000000 | p->immAddr, p->immValue);
        if (Trace()) LOG_INFO("/dev/di: reply {} to {:08x} at {}", p->value, p->request, now);
        IOS_SendDelayedReply(p->request, p->value, 0);
        s_replies.pop_front();
    }
}

void OnEvent(uint64_t due, int64_t)
{
    if (due == s_eventDue) s_eventDue = 0;   // (that event is spent)
    Pump();
}

void Hook()
{
    if (s_hooked) return;
    s_hooked = true;
    Sched_AddPollHook(Pump);
}

// The due time of a new command: its own time, and after the one before
uint64_t DueAfter(uint64_t delay)
{
    uint64_t due = Timebase_Now() + delay;
    if (!s_replies.empty() || s_lastDue) due = std::max(due, s_lastDue + 1);
    s_lastDue = due;
    return due;
}

void HandOffRead(bool raw, uint32_t request, uint64_t offset, uint32_t length, uint32_t dest, int32_t value)
{
    Hook();
    auto p = std::make_shared<Pending>();
    p->request = request;
    p->value = value;
    p->isRead = true;
    p->due = DueAfter(DIBackend_ReadTicks(length));
    s_replies.push_back(p);
    if (Trace())
        LOG_INFO("/dev/di: {} read of {:#x} bytes at {:#x} to {:08x} queued, due at {}", raw ? "raw" : "partition", length,
                 offset, dest, p->due);
    {
        std::lock_guard g(s_jobLock);
        if (!s_ioWorkerLaunched)
        {
            s_ioWorkerLaunched = true;
            std::thread(IoThread).detach();   // (runs for the program's life)
        }
        s_waitingReads.push_back({p, raw, offset, length, dest});
    }
    s_jobWake.notify_one();
}
}   // namespace

void DIBackend_Init()
{
    if (s_event < 0) s_event = Sched_RegisterEvent("DIReply", OnEvent);
}

uint64_t DIBackend_ReadTicks(uint32_t length)
{
    return 6000 + 6 * (uint64_t)length;
}

void DIBackend_QueuePartitionRead(uint32_t request, uint64_t offset, uint32_t length, uint32_t dest, int32_t value)
{
    HandOffRead(false, request, offset, length, dest, value);
}

void DIBackend_QueueRawRead(uint32_t request, uint64_t offset, uint32_t length, uint32_t dest, int32_t value)
{
    HandOffRead(true, request, offset, length, dest, value);
}

void DIBackend_QueueReply(uint32_t request, int32_t value, uint64_t delay, uint32_t immAddr, uint32_t immValue)
{
    auto p = std::make_shared<Pending>();
    p->request = request;
    p->value = value;
    p->due = DueAfter(delay);
    p->immAddr = immAddr;
    p->immValue = immValue;
    p->done = true;
    s_replies.push_back(p);
    if (s_replies.size() == 1) Pump();   // (else it goes when the ones before it have)
}
