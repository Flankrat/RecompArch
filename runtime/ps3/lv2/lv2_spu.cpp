// SPDX-License-Identifier: GPL-3.0-or-later
// The console's six helper processors (SPUs) as a program uses them: groups of SPU threads. Each has 256 KiB of memory of its own and
// reaches everything else through numbered channels: transfers to and from the main memory, mailboxes, signals, a clock, events.
//
// An SPU thread is a thread like the others here (lv2_threads.cpp), on one of six more processors that only take these. So whose turn it
// is depends on the program alone, too. Its instructions are done one after the other by spu/spu_interpreter.h.
//
// - A transfer is over when the instruction that orders it is: its time is counted, but nobody sees one half done. So every order of
//   transfers a program asks for (fences, barriers) is kept without doing anything for it.
// - "Reserved" lines of 128 bytes (getllar, putllc): the line is compared with what was read, as the main processor's lwarx and stwcx. are here.
// - Programs that use an SPU directly ("raw", without a thread) aren't possible yet: they talk to it through places in memory.
//
// Numbers of calls, structures and what the stop codes mean from PSL1GHT (MIT, commit 44970be: sys/spu.h, lv2/spu.h, spu/libsputhread,
// samples/spu); channels and commands from the public "Cell Broadband Engine Architecture" (v1.01) and the SPU compiler's spu_mfcio.h (GCC).
#include "lv2.h"

#include "../spu/spu_estimates.h"
#include "../spu/spu_interpreter.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <map>
#include <memory>

namespace ps3::lv2
{
namespace
{
constexpr uint32_t kStore = spu::kLocalStoreSize;
constexpr uint32_t kThreadBase = 0xF0000000, kThreadStep = 0x100000; // where the threads of a group see each other
constexpr uint64_t kUserEvent = 0xFFFFFFFF53505501, kRunEvent = 0xFFFFFFFF53505500;
constexpr uint32_t kBadState = kBusy, kNotConnected = 0x80010016; // (PSL1GHT names no number of its own for "not in this state", so which one the console gives is unsettled)
constexpr uint32_t kGroupExit = 1, kAllExit = 2, kTerminated = 4; // why a group ended
constexpr uint32_t kMostThreads = 256;

enum Channel : unsigned
{
    kEventStatus = 0, kEventMask = 1, kEventAck = 2, kSignal1 = 3, kSignal2 = 4, kSetClock = 7, kClock = 8, kSyncRequest = 9, kReadEventMask = 11,
    kReadTagMask = 12, kMachine = 13, kSetReturn = 14, kReturn = 15, kLocal = 16, kHigh = 17, kLow = 18, kSize = 19, kTag = 20, kCommand = 21,
    kTagMask = 22, kTagUpdate = 23, kTagStatus = 24, kListStall = 25, kListAck = 26, kAtomic = 27, kOutBox = 28, kInBox = 29, kOutInterrupt = 30,
};
enum SpuEvent : uint32_t
{
    kTagsDone = 0x1, kListStalled = 0x2, kRoomForCommands = 0x8, kMail = 0x10, kClockBelow = 0x20, kSignalled2 = 0x100, kSignalled1 = 0x200, kLineLost = 0x400,
};

struct Group;
struct SpuThread final : spu::Door
{
    uint32_t id = 0, index = 0;
    Group* group = nullptr;
    std::string name;
    uint32_t image[4] = {}; // kind, first instruction, parts, how many
    uint64_t arguments[4] = {};
    int32_t exit_status = 0;
    bool ready = false; // it has been given its program
    Thread* thread = nullptr; // while it runs
    WaitList waiting;         // itself, for a channel

    std::unique_ptr<uint8_t[]> memory; // kStore bytes, from a multiple of 16 on
    uint8_t* store = nullptr;
    spu::Spu spu;

    std::deque<uint32_t> in_box; // from the main processor, four at most
    std::deque<uint32_t> out_box; // one
    uint32_t signal[2] = {};
    bool signalled[2] = {};
    uint64_t configuration = 0; // bit 0, 1: new signals are added to the old ones
    uint32_t event_mask = 0, events = 0;
    uint32_t clock = 0;      // what the clock was set to ...
    uint64_t clock_at = 0;   // ... and when, in its own beats
    bool clock_below = true; // that it fell below zero has been told
    uint32_t local = 0, high = 0, low = 0, size = 0, tag = 0, tag_mask = 0;
    std::deque<uint32_t> tag_status, atomic_status;
    bool reserved = false;
    uint32_t reserved_at = 0;
    uint8_t line[128] = {};
    struct List // of transfers, that waits in the middle until the program has looked
    {
        bool stalled = false;
        uint32_t command = 0, local = 0, at = 0, left = 0;
    };
    List lists[32];
    uint32_t stalled = 0; // tags whose lists wait, not read yet

    std::map<uint32_t, uint32_t> queues; // the program's numbers for event queues it may wait for
    uint32_t ports[64] = {};             // event queues it can send to; 0: none

    void Reset();
    uint32_t Clock() const { return clock - uint32_t(Beats() - clock_at); }
    static uint64_t Beats() { return uint64_t(double(Now()) * double(kTimebasePerSecond) / double(kUnitsPerSecond)); }
    void Tell() // whoever may be waiting here looks again
    {
        while (!waiting.empty()) Wake(*waiting.front());
    }
    void Mail(uint32_t v)
    {
        in_box.push_back(v);
        events |= kMail;
        Tell();
    }
    void Signal(int which, uint32_t v)
    {
        signal[which] = signalled[which] && configuration >> which & 1 ? signal[which] | v : v;
        signalled[which] = true;
        events |= which ? kSignalled2 : kSignalled1;
        Tell();
    }
    uint32_t Events();
    void Command(uint32_t what);
    void Transfer(uint32_t what, uint32_t at, uint32_t from_high, uint32_t address, uint32_t bytes);
    void GoOnWithList(uint32_t which);
    [[noreturn]] void Stop(uint32_t code, const std::string& why);

    spu::ChannelReply readChannel(spu::Spu&, unsigned channel, spu::Quad& value) override;
    spu::ChannelReply writeChannel(spu::Spu&, unsigned channel, const spu::Quad& value) override;
    uint32_t channelCount(spu::Spu&, unsigned channel) override;
    bool eventWaiting(spu::Spu&) override { return Events() & event_mask; }
};
struct Group
{
    enum class State { Made, Running, Ended } state = State::Made;
    uint32_t id = 0;
    std::string name;
    int priority = 0;
    bool suspended = false;
    WaitList paused; // its threads, while it is suspended
    std::vector<std::unique_ptr<SpuThread>> threads; // by number; empty places aren't filled yet
    uint32_t left = 0; // that still run
    uint32_t cause = 0;
    int32_t status = 0;
    WaitList joiners;
    uint32_t run_queue = 0;
};
std::map<uint32_t, std::unique_ptr<Group>> s_groups;
uint32_t s_next_group = 0, s_next_thread = 0;

Group* FindGroup(uint32_t id)
{
    const auto g = s_groups.find(id);
    return g == s_groups.end() ? nullptr : g->second.get();
}
SpuThread* FindSpu(uint32_t id)
{
    for (const auto& [number, g] : s_groups)
        for (const auto& t : g->threads)
            if (t && t->id == id) return t.get();
    return nullptr;
}

void SpuThread::Reset()
{
    std::memset(store, 0, kStore);
    spu = {};
    spu.localStore = store, spu.door = this;
    in_box.clear(), out_box.clear(), tag_status.clear(), atomic_status.clear();
    signal[0] = signal[1] = 0, signalled[0] = signalled[1] = false;
    event_mask = events = clock = 0, clock_at = Beats(), clock_below = true;
    local = high = low = size = tag = tag_mask = stalled = 0;
    reserved = false;
    for (List& l : lists) l = {};
    exit_status = 0;
}
void SpuThread::Stop(uint32_t code, const std::string& why)
{
    char place[64];
    std::snprintf(place, sizeof place, " (code %04X, at %05X, thread \"%.16s\")", unsigned(code), unsigned(spu.pc), name.c_str());
    EndProgram(End::Fault, 0, "An SPU thread of the program " + why + place + ".");
}

// ---------------------------------------------------------------- events: what has happened and wasn't acknowledged yet
uint32_t SpuThread::Events()
{
    if (reserved && (!Memory_Usable(reserved_at, 128) || std::memcmp(line, g_memory + reserved_at, 128) != 0)) reserved = false, events |= kLineLost;
    if (!clock_below && int32_t(Clock()) < 0) clock_below = true, events |= kClockBelow;
    return events;
}

// ---------------------------------------------------------------- transfers
void SpuThread::Transfer(uint32_t what, uint32_t at, uint32_t from_high, uint32_t address, uint32_t bytes)
{
    if (!bytes) return;
    thread->c.budget -= 50 + bytes / 16; // (unsettled: 16 bytes in a beat of the console, and a moment to get going)
    at &= kStore - 1;
    const uint32_t first = std::min(bytes, kStore - at); // (its memory goes round)
    const bool get = what & 0x40;
    if (address >= kThreadBase && !from_high)
    {
        // the memory, or a register, of a thread in the same group
        const uint32_t number = (address - kThreadBase) / kThreadStep, offset = address % kThreadStep;
        SpuThread* const other = number < group->threads.size() ? group->threads[number].get() : nullptr;
        if (other && other->thread && offset < kStore && bytes <= kStore - offset)
        {
            uint8_t* const there = other->store + offset;
            std::vector<uint8_t> copy(bytes);
            const auto mine = [&](uint32_t k) -> uint8_t& { return store[(at + k) & (kStore - 1)]; };
            for (uint32_t k = 0; k < bytes; k++) copy[k] = get ? there[k] : mine(k);
            for (uint32_t k = 0; k < bytes; k++) (get ? mine(k) : there[k]) = copy[k];
            return;
        }
        if (other && other->thread && bytes == 4 && !get && (offset == 0x5400C || offset == 0x5C00C || offset == 0x4400C))
        {
            uint32_t v;
            std::memcpy(&v, store + at, 4);
            if (offset != 0x4400C) other->Signal(offset == 0x5C00C, Swap(v));
            else if (other->in_box.size() < 4) other->Mail(Swap(v));
            return;
        }
        Stop(what, "reached for a place that isn't there");
    }
    if (from_high || !Memory_Usable(address, bytes))
    {
        char text[80];
        std::snprintf(text, sizeof text, "used memory that isn't there: address %08X, %u bytes", unsigned(address), unsigned(bytes));
        Stop(what, text);
    }
    uint8_t* const there = g_memory + address;
    if (get) std::memcpy(store + at, there, first), std::memcpy(store, there + first, bytes - first);
    else std::memcpy(there, store + at, first), std::memcpy(there + first, store, bytes - first);
}
// Each element of a list is 8 bytes: whether to wait behind it, its size, the lower half of the address. In this processor's memory
// each begins at the next multiple of 16, with the same place inside it as the address has
void SpuThread::GoOnWithList(uint32_t which)
{
    List& l = lists[which];
    l.stalled = false;
    while (l.left)
    {
        uint32_t element[2];
        std::memcpy(element, store + (l.at & (kStore - 8)), 8);
        const uint32_t bytes = Swap(element[0]) & 0x7FFF, address = Swap(element[1]);
        const bool wait = Swap(element[0]) >> 31;
        Transfer(l.command, (l.local & ~15u) | (address & 15), high, address, bytes);
        l.local = ((l.local & ~15u) + (address & 15) + bytes + 15) & ~15u;
        l.at += 8, l.left--;
        if (!bytes) thread->c.budget -= 10;
        if (wait && l.left)
        {
            l.stalled = true;
            stalled |= 1u << which;
            events |= kListStalled;
            return;
        }
    }
}
void SpuThread::Command(uint32_t what)
{
    what &= 0xFF;
    events |= kRoomForCommands;
    const uint32_t own = local & (kStore - 1) & ~127u, there = low & ~127u;
    const auto usable = [&] {
        if (high || !Memory_Usable(there, 128)) Transfer(0x40, own, high, there, 128); // (it says what is wrong)
    };
    switch (what)
    {
    case 0xD0: // getllar: reads a line and keeps an eye on it
        usable();
        thread->c.budget -= 100;
        std::memcpy(line, g_memory + there, 128);
        std::memcpy(store + own, line, 128);
        reserved = true, reserved_at = there;
        atomic_status.assign(1, 4);
        return;
    case 0xB4: // putllc: writes it, if nobody else has
    {
        usable();
        thread->c.budget -= 100;
        const bool good = reserved && reserved_at == there && std::memcmp(line, g_memory + there, 128) == 0;
        if (good) std::memcpy(g_memory + there, store + own, 128);
        reserved = false;
        atomic_status.assign(1, good ? 0 : 1);
        return;
    }
    case 0xB0: case 0xB8: // putlluc, putqlluc: writes it in any case
        usable();
        thread->c.budget -= 100;
        std::memcpy(g_memory + there, store + own, 128);
        if (reserved && reserved_at == there) reserved = false, events |= kLineLost;
        if (what == 0xB0) atomic_status.assign(1, 2);
        return;
    case 0x89: // sdcrz: 128 bytes of zeros for each line
        for (uint32_t k = 0; k < size && !high && Memory_Usable(there + k, 128); k += 128) std::memset(g_memory + there + k, 0, 128);
        return;
    case 0xC0: case 0xC8: case 0xCC: case 0x80: case 0x81: case 0x8D: case 0x8F: return; // order and hints: see the top
    case 0xA0: case 0xA1: case 0xA2: return Transfer(0x20, local, high, low, 4); // sndsig
    }
    const uint32_t kind = what & 0xE0, fence = what & 3;
    if ((kind != 0x20 && kind != 0x40) || fence == 3 || (what & 8) || (kind == 0x40 && what & 0x10)) Stop(what, "gave a transfer command that isn't there");
    if (!(what & 4)) return Transfer(kind, local, high, low, size & 0x7FFF);
    lists[tag & 31] = { false, kind, local, low, (size & 0x7FFF) / 8 };
    GoOnWithList(tag & 31);
}

// ---------------------------------------------------------------- channels
spu::ChannelReply SpuThread::readChannel(spu::Spu&, unsigned channel, spu::Quad& value)
{
    using enum spu::ChannelReply;
    uint32_t v = 0;
    const auto take = [&](std::deque<uint32_t>& from) {
        if (from.empty()) return false;
        v = from.front();
        from.pop_front();
        return true;
    };
    switch (channel)
    {
    case kEventStatus:
        v = Events() & event_mask;
        if (!v) return NotNow;
        break;
    case kSignal1: case kSignal2:
        if (!signalled[channel - kSignal1]) return NotNow;
        v = signal[channel - kSignal1];
        signalled[channel - kSignal1] = false, signal[channel - kSignal1] = 0;
        break;
    case kClock: v = Clock(); break;
    case kReadEventMask: v = event_mask; break;
    case kReadTagMask: v = tag_mask; break;
    case kMachine: v = spu.interruptsOn; break;
    case kReturn: v = spu.interruptReturn; break;
    case kTagStatus: if (!take(tag_status)) return NotNow; break;
    case kListStall:
        if (!stalled) return NotNow;
        v = stalled, stalled = 0;
        break;
    case kAtomic: if (!take(atomic_status)) return NotNow; break;
    case kInBox: if (!take(in_box)) return NotNow; break;
    default: return NoSuchChannel;
    }
    value = spu::quadFromPreferred(v);
    return Taken;
}
spu::ChannelReply SpuThread::writeChannel(spu::Spu&, unsigned channel, const spu::Quad& value)
{
    using enum spu::ChannelReply;
    const uint32_t v = value.word[0];
    switch (channel)
    {
    case kEventMask: event_mask = v; break;
    case kEventAck: events &= ~v; break;
    case kSetClock: clock = v, clock_at = Beats(), clock_below = int32_t(v) < 0; break;
    case kSyncRequest: break;
    case kSetReturn: spu.interruptReturn = v; break;
    case kLocal: local = v; break;
    case kHigh: high = v; break;
    case kLow: low = v; break;
    case kSize: size = v; break;
    case kTag: tag = v; break;
    case kCommand: Command(v); break;
    case kTagMask: tag_mask = v; break;
    case kTagUpdate:
    {
        // everything is done but lists that wait. 0: how it is now, 1: as soon as one is, 2: as soon as all are
        uint32_t done = tag_mask;
        for (uint32_t k = 0; k < 32; k++)
            if (lists[k].stalled) done &= ~(1u << k);
        if ((v == 1 && tag_mask && !done) || (v == 2 && done != tag_mask)) return NotNow;
        tag_status.assign(1, done);
        events |= kTagsDone;
        break;
    }
    case kListAck:
        if (lists[v & 31].stalled) GoOnWithList(v & 31);
        break;
    case kOutBox:
        if (!out_box.empty()) return NotNow;
        out_box.push_back(v);
        break;
    case kOutInterrupt: // events for the main processor: the port, 24 bits, and 32 more from the mailbox
    {
        const uint32_t port = v >> 24, more = out_box.empty() ? 0 : out_box.front();
        out_box.clear();
        if (port >= 128) Stop(v, "wants event flags, which aren't there yet");
        const uint32_t queue = ports[port & 63];
        const uint32_t result = !queue ? kNotConnected : SendEvent(queue, kUserEvent, id, uint64_t(port & 63) << 32 | (v & 0xFFFFFF), more);
        if (port < 64) Mail(result == kNoSuchId ? kNotConnected : result); // (the other way of sending wants no answer)
        break;
    }
    default: return NoSuchChannel;
    }
    return Taken;
}
uint32_t SpuThread::channelCount(spu::Spu&, unsigned channel)
{
    switch (channel)
    {
    case kEventStatus: return (Events() & event_mask) != 0;
    case kSignal1: case kSignal2: return signalled[channel - kSignal1];
    case kTagStatus: return uint32_t(tag_status.size());
    case kListStall: return stalled != 0;
    case kAtomic: return uint32_t(atomic_status.size());
    case kInBox: return uint32_t(in_box.size());
    case kOutBox: return out_box.empty();
    case kCommand: return 16;
    case kEventMask: case kEventAck: case kSetClock: case kClock: case kSyncRequest: case kReadEventMask: case kReadTagMask: case kMachine: case kSetReturn: case kReturn:
    case kLocal: case kHigh: case kLow: case kSize: case kTag: case kTagMask: case kTagUpdate: case kListAck: case kOutInterrupt: return 1;
    default: return 0;
    }
}

// ---------------------------------------------------------------- running
void GroupOver(Group& g, uint32_t cause, int32_t status)
{
    g.state = Group::State::Ended;
    g.cause = cause, g.status = status;
    while (!g.joiners.empty()) Wake(*g.joiners.front());
}
// Ends all of a group's threads but the one that calls
void EndOthers(Group& g)
{
    for (const auto& t : g.threads)
        if (t && t->thread && t->thread != &Self())
        {
            Thread* const gone = t->thread;
            t->thread = nullptr;
            KillThread(*gone);
        }
}
[[noreturn]] void EndSpu(SpuThread& t, int32_t status)
{
    t.exit_status = status;
    t.thread = nullptr;
    if (--t.group->left == 0) GroupOver(*t.group, kAllExit, 0);
    EndThread(0);
}
// The thread stopped itself: that is how it calls the system
void SystemStop(SpuThread& t, uint32_t code)
{
    const uint32_t v = t.out_box.empty() ? 0 : t.out_box.front();
    t.out_box.clear();
    Self().c.budget -= 200;
    if (code >= 0x2000 && code < 0x2100) EndSpu(t, int32_t(code & 0xFF)); // (how the compiler's own library ends a program; what the console makes of it: unsettled)
    switch (code)
    {
    case 0x100: return Yield(); // the group lets others run
    case 0x101:
        EndOthers(*t.group);
        t.thread = nullptr, t.exit_status = int32_t(v);
        GroupOver(*t.group, kGroupExit, int32_t(v));
        EndThread(0);
    case 0x102: EndSpu(t, int32_t(v));
    case 0x110: case 0x111: // waits for an event, or only looks
    {
        const auto q = t.queues.find(v);
        uint64_t e[4] = {};
        const uint32_t id = t.id;
        uint32_t result = kNotConnected;
        if (q != t.queues.end()) result = ReceiveEvent(q->second, code == 0x110 ? kNever : 0, e);
        if (FindSpu(id) != &t) EndThread(0);
        t.Mail(result);
        for (int k = 1; k < 4 && result == kOk; k++) t.Mail(uint32_t(e[k]));
        return;
    }
    default: t.Stop(code, code ? "stopped itself" : "ran into empty memory");
    }
}
void SpuMain(void* argument)
{
    SpuThread& t = *static_cast<SpuThread*>(argument);
    Ppu& c = Self().c; // (of it only the budget is used)
    for (;;)
    {
        while (t.group->suspended) Wait(t.group->paused, kNever);
        if (c.budget < 0) SliceOver();
        spu::Answer a;
        do
        {
            c.budget--;
            a = spu::step(t.spu);
        } while (a.outcome == spu::Outcome::Done && c.budget >= 0);
        switch (a.outcome)
        {
        case spu::Outcome::Done: break;
        case spu::Outcome::WaitingForChannel:
        {
            // whoever changes something here wakes it. But nobody tells when a line of memory changes, or when its clock gets below zero
            uint64_t until = kNever;
            if (t.event_mask & kLineLost && t.reserved) until = Now() + kUnitsPerSecond / 500000;
            if (t.event_mask & kClockBelow && !t.clock_below) until = std::min(until, Now() + (uint64_t(t.Clock()) + 1) * kUnitsPerSecond / kTimebasePerSecond + 21);
            Wait(t.waiting, until);
            break;
        }
        case spu::Outcome::Stopped: SystemStop(t, a.code); break;
        case spu::Outcome::Halted: t.Stop(0, "halted");
        case spu::Outcome::NotAnInstruction: t.Stop(0, "ran into something that isn't an instruction");
        case spu::Outcome::NotImplemented:
            if (!spu::Estimate(t.spu, spu::fetchInstruction(t.spu, t.spu.pc))) t.Stop(0, "used an instruction, or a channel, that isn't there yet");
            t.spu.pc = (t.spu.pc + 4) & spu::kCodeAddressMask;
            break;
        }
    }
}

// ---------------------------------------------------------------- what programs call
uint32_t Initialize(uint32_t, uint32_t) { return kOk; }
uint32_t GroupCreate(uint32_t answer, uint32_t count, int32_t priority, uint32_t attributes)
{
    if (count < 1 || count > kMostThreads || priority < 0 || priority > 255) return kInvalid;
    if (!Memory_Usable(attributes, 16) || !Memory_Usable(answer, 4)) return kBadAddress;
    auto g = std::make_unique<Group>();
    g->id = 0x04000100 + 0x100 * s_next_group++; // (what these numbers look like is unsettled)
    g->priority = priority;
    if (Read<uint32_t>(attributes + 4)) g->name = ReadText(Read<uint32_t>(attributes + 4), 127);
    g->threads.resize(count);
    Write<uint32_t>(answer, g->id);
    s_groups[g->id] = std::move(g);
    return kOk;
}
uint32_t GroupDestroy(uint32_t id)
{
    const Group* const g = FindGroup(id);
    if (!g) return kNoSuchId;
    if (g->state == Group::State::Running || !g->joiners.empty()) return kBusy;
    s_groups.erase(id);
    return kOk;
}
bool SetArguments(SpuThread& t, uint32_t at)
{
    for (uint32_t k = 0; k < 4; k++) t.arguments[k] = Read<uint64_t>(at + 8 * k);
    return true;
}
uint32_t ThreadInitialize(uint32_t answer, uint32_t group, uint32_t number, uint32_t image, uint32_t attributes, uint32_t arguments)
{
    Group* const g = FindGroup(group);
    if (!g) return kNoSuchId;
    if (number >= g->threads.size()) return kInvalid;
    if (!Memory_Usable(answer, 4) || !Memory_Usable(image, 16) || !Memory_Usable(attributes, 12) || !Memory_Usable(arguments, 32)) return kBadAddress;
    if (g->threads[number]) return kBusy;
    auto t = std::make_unique<SpuThread>();
    t->id = 0x01000000 | (++s_next_thread << 8 & 0xFFFF00) | number; // (unsettled, as the group's)
    t->index = number, t->group = g;
    for (uint32_t k = 0; k < 4; k++) t->image[k] = Read<uint32_t>(image + 4 * k);
    if (t->image[3] > 64 || (t->image[3] && !Memory_Usable(t->image[2], 16 * uint64_t(t->image[3])))) return kInvalid;
    SetArguments(*t, arguments);
    if (Read<uint32_t>(attributes)) t->name = ReadText(Read<uint32_t>(attributes), 127);
    t->memory = std::make_unique<uint8_t[]>(kStore + 16);
    t->store = t->memory.get() + (16 - uintptr_t(t->memory.get()) % 16) % 16;
    t->Reset();
    Write<uint32_t>(answer, t->id);
    g->threads[number] = std::move(t);
    return kOk;
}
// The program into the thread's memory, part for part: copied, or filled with one number
bool LoadImage(SpuThread& t)
{
    for (uint32_t k = 0; k < t.image[3]; k++)
    {
        const uint32_t at = t.image[2] + 16 * k, kind = Read<uint32_t>(at), to = Read<uint32_t>(at + 4), size = Read<uint32_t>(at + 8), from = Read<uint32_t>(at + 12);
        if (kind == 4) continue; // about the program
        if (to > kStore || size > kStore - to) return false;
        if (kind == 1)
        {
            if (!Memory_Usable(from, size)) return false;
            std::memcpy(t.store + to, g_memory + from, size);
        }
        else if (kind == 2)
            for (uint32_t b = 0; b < size; b++) t.store[to + b] = uint8_t(from >> (24 - 8 * (b & 3)));
        else return false;
    }
    return true;
}
uint32_t GroupStart(uint32_t id)
{
    Group* const g = FindGroup(id);
    if (!g) return kNoSuchId;
    if (g->state == Group::State::Running || std::count(g->threads.begin(), g->threads.end(), nullptr)) return kBadState;
    for (const auto& t : g->threads)
    {
        // (what was sent to it before it runs is kept: PSL1GHT's samples do that with signals)
        const std::deque<uint32_t> mail = g->state == Group::State::Made ? t->in_box : std::deque<uint32_t>();
        const uint32_t signals[2] = { t->signal[0], t->signal[1] };
        const bool there[2] = { t->signalled[0] && g->state == Group::State::Made, t->signalled[1] && g->state == Group::State::Made };
        t->Reset();
        if (!LoadImage(*t)) return kInvalid;
        for (const uint32_t v : mail) t->Mail(v);
        for (int k = 0; k < 2; k++)
            if (there[k]) t->Signal(k, signals[k]);
        t->spu.pc = t->image[1] & spu::kCodeAddressMask;
        t->spu.reg[1] = spu::quadFromPreferred(0x3FFF0); // the stack's end
        for (int k = 0; k < 4; k++) t->spu.reg[3 + k] = spu::quadFromDwords(t->arguments[k], 0);
    }
    g->state = Group::State::Running;
    g->left = uint32_t(g->threads.size());
    g->cause = 0, g->status = 0, g->suspended = false;
    for (const auto& t : g->threads)
    {
        t->thread = NewSpuThread(SpuMain, t.get(), g->priority, t->name);
        if (t->thread) continue;
        EndOthers(*g);
        g->state = Group::State::Ended;
        return kNoMemory;
    }
    if (g->run_queue) SendEvent(g->run_queue, kRunEvent, id, 0, 0);
    return kOk;
}
uint32_t GroupJoin(uint32_t id, uint32_t cause, uint32_t status)
{
    Group* g = FindGroup(id);
    if (!g) return kNoSuchId;
    if (g->state == Group::State::Made) return kBadState;
    if (g->state == Group::State::Running)
    {
        Wait(g->joiners, kNever);
        if (!(g = FindGroup(id))) return kNoSuchId;
    }
    const uint32_t why = g->cause;
    const int32_t how = g->status;
    if (g->state == Group::State::Ended && g->joiners.empty()) g->state = Group::State::Made; // it can be started again
    if (cause) Write<uint32_t>(cause, why);
    if (status) Write<int32_t>(status, how);
    return kOk;
}
uint32_t GroupTerminate(uint32_t id, int32_t value)
{
    Group* const g = FindGroup(id);
    if (!g) return kNoSuchId;
    if (g->state != Group::State::Running) return kBadState;
    EndOthers(*g);
    GroupOver(*g, kTerminated, value);
    return kOk;
}
uint32_t GroupSuspend(uint32_t id)
{
    Group* const g = FindGroup(id);
    if (!g) return kNoSuchId;
    if (g->state != Group::State::Running) return kBadState;
    g->suspended = true;
    return kOk;
}
uint32_t GroupResume(uint32_t id)
{
    Group* const g = FindGroup(id);
    if (!g) return kNoSuchId;
    if (!g->suspended) return kBadState;
    g->suspended = false;
    while (!g->paused.empty()) Wake(*g->paused.front());
    return kOk;
}
uint32_t GroupYield(uint32_t id) { return FindGroup(id) ? kOk : kNoSuchId; }
uint32_t GroupSetPriority(uint32_t id, int32_t priority)
{
    Group* const g = FindGroup(id);
    if (!g) return kNoSuchId;
    if (priority < 0 || priority > 255) return kInvalid;
    g->priority = priority;
    for (const auto& t : g->threads)
        if (t && t->thread) t->thread->priority = priority;
    return kOk;
}
uint32_t GroupGetPriority(uint32_t id, uint32_t answer)
{
    const Group* const g = FindGroup(id);
    if (!g) return kNoSuchId;
    Write<int32_t>(answer, g->priority);
    return kOk;
}
uint32_t GroupConnect(uint32_t id, uint32_t queue, uint32_t type)
{
    Group* const g = FindGroup(id);
    if (!g) return kNoSuchId;
    if (type != 1) return kOk; // (what goes wrong ends the program here: nobody is told)
    if (g->run_queue) return kBusy;
    g->run_queue = queue;
    return kOk;
}
uint32_t GroupDisconnect(uint32_t id, uint32_t type)
{
    Group* const g = FindGroup(id);
    if (!g) return kNoSuchId;
    if (type == 1) g->run_queue = 0;
    return kOk;
}
// One port, the same for all of the group's threads: the first free one of those asked for (a bit each)
uint32_t GroupConnectAll(uint32_t id, uint32_t queue, uint64_t wanted, uint32_t answer)
{
    Group* const g = FindGroup(id);
    if (!g) return kNoSuchId;
    if (!wanted) return kInvalid;
    if (std::count(g->threads.begin(), g->threads.end(), nullptr)) return kBadState;
    for (uint32_t port = 0; port < 64; port++)
    {
        if (!(wanted >> port & 1) || std::any_of(g->threads.begin(), g->threads.end(), [&](const auto& t) { return t->ports[port] != 0; })) continue;
        Write<uint8_t>(answer, uint8_t(port));
        for (const auto& t : g->threads) t->ports[port] = queue;
        return kOk;
    }
    return kIsConnected;
}
uint32_t GroupDisconnectAll(uint32_t id, uint32_t port)
{
    Group* const g = FindGroup(id);
    if (!g) return kNoSuchId;
    if (port > 63) return kInvalid;
    for (const auto& t : g->threads)
        if (t) t->ports[port] = 0;
    return kOk;
}

uint32_t ThreadSetArguments(uint32_t id, uint32_t at)
{
    SpuThread* const t = FindSpu(id);
    return t ? SetArguments(*t, at), kOk : kNoSuchId;
}
uint32_t ThreadExitStatus(uint32_t id, uint32_t answer)
{
    const SpuThread* const t = FindSpu(id);
    if (!t) return kNoSuchId;
    if (t->thread) return kBadState;
    Write<int32_t>(answer, t->exit_status);
    return kOk;
}
uint32_t ThreadConnect(uint32_t id, uint32_t queue, uint32_t type, uint32_t port)
{
    SpuThread* const t = FindSpu(id);
    if (!t) return kNoSuchId;
    if (type != 1 || port > 63) return kInvalid;
    if (t->ports[port]) return kIsConnected;
    t->ports[port] = queue;
    return kOk;
}
uint32_t ThreadDisconnect(uint32_t id, uint32_t type, uint32_t port)
{
    SpuThread* const t = FindSpu(id);
    if (!t) return kNoSuchId;
    if (type != 1 || port > 63) return kInvalid;
    if (!t->ports[port]) return kNotConnected;
    t->ports[port] = 0;
    return kOk;
}
uint32_t ThreadBind(uint32_t id, uint32_t queue, uint32_t number)
{
    SpuThread* const t = FindSpu(id);
    if (!t) return kNoSuchId;
    if (t->queues.count(number)) return kBusy;
    if (t->queues.size() >= 32) return kTryAgain;
    t->queues[number] = queue;
    return kOk;
}
uint32_t ThreadUnbind(uint32_t id, uint32_t number)
{
    SpuThread* const t = FindSpu(id);
    return !t || !t->queues.erase(number) ? kNoSuchId : kOk;
}
uint32_t ThreadWriteStore(uint32_t id, uint32_t at, uint64_t value, uint32_t size)
{
    SpuThread* const t = FindSpu(id);
    if (!t) return kNoSuchId;
    if ((size != 1 && size != 2 && size != 4 && size != 8) || at >= kStore || at % size) return kInvalid;
    for (uint32_t k = 0; k < size; k++) t->store[at + k] = uint8_t(value >> 8 * (size - 1 - k));
    return kOk;
}
uint32_t ThreadReadStore(uint32_t id, uint32_t at, uint32_t answer, uint32_t size)
{
    const SpuThread* const t = FindSpu(id);
    if (!t) return kNoSuchId;
    if ((size != 1 && size != 2 && size != 4 && size != 8) || at >= kStore || at % size) return kInvalid;
    uint64_t v = 0;
    for (uint32_t k = 0; k < size; k++) v = v << 8 | t->store[at + k];
    Write<uint64_t>(answer, v);
    return kOk;
}
uint32_t ThreadSignal(uint32_t id, uint32_t which, uint32_t value)
{
    SpuThread* const t = FindSpu(id);
    if (!t) return kNoSuchId;
    if (which > 1) return kInvalid;
    t->Signal(int(which), value);
    return kOk;
}
uint32_t ThreadConfigure(uint32_t id, uint64_t value)
{
    SpuThread* const t = FindSpu(id);
    if (!t) return kNoSuchId;
    if (value > 3) return kInvalid;
    t->configuration = value;
    return kOk;
}
uint32_t ThreadConfiguration(uint32_t id, uint32_t answer)
{
    const SpuThread* const t = FindSpu(id);
    if (!t) return kNoSuchId;
    Write<uint64_t>(answer, t->configuration);
    return kOk;
}
uint32_t ThreadMail(uint32_t id, uint32_t value)
{
    SpuThread* const t = FindSpu(id);
    if (!t) return kNoSuchId;
    if (t->in_box.size() >= 4) return kBusy; // (unsettled)
    t->Mail(value);
    return kOk;
}

// ---------------------------------------------------------------- SPU programs inside a program: small ELF files
// The list of parts is ours to keep; and, if the program may write over the file afterwards, the parts themselves
uint32_t ImageFrom(uint32_t answer, uint32_t elf, bool copy)
{
    if (!Memory_Usable(answer, 16) || !Memory_Usable(elf, 0x34)) return kBadAddress;
    if (Read<uint32_t>(elf) != 0x7F454C46 || Read<uint8_t>(elf + 4) != 1 || Read<uint8_t>(elf + 5) != 2 || Read<uint16_t>(elf + 18) != 23) return kNotAProgram;
    const uint32_t entry = Read<uint32_t>(elf + 24), table = Read<uint32_t>(elf + 28), each = Read<uint16_t>(elf + 42), count = Read<uint16_t>(elf + 44);
    if (each < 32 || count > 32 || table > 0x10000000) return kNotAProgram;
    struct Part
    {
        uint32_t kind, to, size, from;
    };
    std::vector<Part> parts;
    uint32_t bytes = 0;
    for (uint32_t k = 0; k < count; k++)
    {
        const uint32_t p = elf + table + k * each, type = Read<uint32_t>(p), from = Read<uint32_t>(p + 4), to = Read<uint32_t>(p + 8);
        const uint32_t in_file = Read<uint32_t>(p + 16), size = Read<uint32_t>(p + 20);
        if (type == 4) parts.push_back({ 4, 32, in_file, elf + from });
        if (type != 1 || !size) continue;
        if (to >= kStore || size > kStore - to || in_file > size || from > 0x10000000 || !Memory_Usable(elf + from, in_file)) return kNotAProgram;
        if (in_file) parts.push_back({ 1, to, in_file, elf + from }), bytes += (in_file + 15) & ~15u;
        if (size > in_file) parts.push_back({ 2, to + in_file, size - in_file, 0 });
    }
    const uint32_t room = Memory_NewStack((0x1000 + (copy ? bytes : 0) + 0xFFFF) & ~0xFFFFu);
    if (!room) return kNoMemory;
    uint32_t next = room + 0x1000;
    for (uint32_t k = 0; k < parts.size(); k++)
    {
        Part& p = parts[k];
        if (copy && p.kind == 1)
        {
            std::memcpy(g_memory + next, g_memory + p.from, p.size);
            p.from = next;
            next += (p.size + 15) & ~15u;
        }
        const uint32_t v[4] = { p.kind, p.to, p.size, p.from };
        for (uint32_t j = 0; j < 4; j++) Write<uint32_t>(room + 16 * k + 4 * j, v[j]);
    }
    const uint32_t v[4] = { 0, entry, room, uint32_t(parts.size()) };
    for (uint32_t j = 0; j < 4; j++) Write<uint32_t>(answer + 4 * j, v[j]);
    return kOk;
}
uint32_t ImageImport(uint32_t answer, uint32_t elf, uint32_t direct) { return ImageFrom(answer, elf, !direct); }
uint32_t ImageClose(uint32_t image)
{
    const uint32_t parts = Read<uint32_t>(image + 8);
    Memory_FreeStack(parts);
    for (uint32_t k = 0; k < 4; k++) Write<uint32_t>(image + 4 * k, 0);
    return kOk;
}
uint32_t ImageOpen(uint32_t answer, uint32_t path)
{
    const std::vector<uint8_t> file = Files_Whole(ReadText(path), 8 << 20);
    if (file.empty()) return kNoSuchFile;
    const uint32_t room = Memory_NewStack(uint32_t(file.size() + 0xFFFF) & ~0xFFFFu);
    if (!room) return kNoMemory;
    std::memcpy(g_memory + room, file.data(), file.size());
    const uint32_t e = ImageFrom(answer, room, true);
    Memory_FreeStack(room);
    return e;
}
} // namespace

void Spu_Start()
{
    s_groups.clear();
    s_next_group = s_next_thread = 0;
    AddCalls({ { 156, LV2_CALL(ImageOpen) }, { 165, LV2_CALL(ThreadExitStatus) }, { 166, LV2_CALL(ThreadSetArguments) }, { 169, LV2_CALL(Initialize) }, { 170, LV2_CALL(GroupCreate) },
               { 171, LV2_CALL(GroupDestroy) }, { 172, LV2_CALL(ThreadInitialize) }, { 173, LV2_CALL(GroupStart) }, { 174, LV2_CALL(GroupSuspend) }, { 175, LV2_CALL(GroupResume) },
               { 176, LV2_CALL(GroupYield) }, { 177, LV2_CALL(GroupTerminate) }, { 178, LV2_CALL(GroupJoin) }, { 179, LV2_CALL(GroupSetPriority) }, { 180, LV2_CALL(GroupGetPriority) },
               { 181, LV2_CALL(ThreadWriteStore) }, { 182, LV2_CALL(ThreadReadStore) }, { 184, LV2_CALL(ThreadSignal) }, { 185, LV2_CALL(GroupConnect) }, { 186, LV2_CALL(GroupDisconnect) },
               { 187, LV2_CALL(ThreadConfigure) }, { 188, LV2_CALL(ThreadConfiguration) }, { 190, LV2_CALL(ThreadMail) }, { 191, LV2_CALL(ThreadConnect) }, { 192, LV2_CALL(ThreadDisconnect) },
               { 193, LV2_CALL(ThreadBind) }, { 194, LV2_CALL(ThreadUnbind) }, { 251, LV2_CALL(GroupConnectAll) }, { 252, LV2_CALL(GroupDisconnectAll) } });
    AddLibrary({ { "sysPrxForUser", 0xEBE5F72F, LV2_CALL(ImageImport) }, { "sysPrxForUser", 0xE0DA8EFD, LV2_CALL(ImageClose) } });
}
} // namespace ps3::lv2
