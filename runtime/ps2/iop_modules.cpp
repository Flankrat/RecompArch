// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch; what the calls do in odd cases follows Play! (BSD-2-Clause), whose notice is kept:
// Copyright (c) 2006-2026, Jean-Philip Desjardins (Play!)
//
// See iop_modules.h. This file: the processor, its registers around it, threads, interrupts and loading. The libraries: iop_library.cpp.
#include "iop.h"
#include "iop_processor.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

#include "ps2_elf.h"

// The interpreter's view of memory (runtime/mips/mips_state.h).
namespace iop
{
struct Bus
{
    static bool Ram(uint32_t a) { return (a & 0x1FFFFFFF) < 0x800000; }
    static uint32_t Load(MipsState* s, uint32_t a, uint32_t size)
    {
        Processor& p = *(Processor*)s->user;
        uint32_t v = 0;
        if (Ram(a))
            std::memcpy(&v, p.ram + (a & (Processor::RAM - 1)), size);
        else if ((a & 0x1FFFFC00) == 0x1F800000)
            std::memcpy(&v, p.scratch + (a & 0x3FF), size);
        else
            v = p.modules->ReadChip(a & 0x1FFFFFFF), v &= size == 1 ? 0xFF : size == 2 ? 0xFFFF : ~0u;
        return v;
    }
    static void Store(MipsState* s, uint32_t a, uint32_t v, uint32_t size)
    {
        Processor& p = *(Processor*)s->user;
        if (Ram(a))
            std::memcpy(p.ram + (a & (Processor::RAM - 1)), &v, size);
        else if ((a & 0x1FFFFC00) == 0x1F800000)
            std::memcpy(p.scratch + (a & 0x3FF), &v, size);
        else
            p.modules->WriteChip(a & 0x1FFFFFFF, v, size);
    }
    static int Fetch(MipsState* s, uint32_t a, uint32_t* out)
    {
        if (!Ram(a))
            return 0;
        std::memcpy(out, ((Processor*)s->user)->ram + (a & (Processor::RAM - 1)), 4);
        return 1;
    }
};
} // namespace iop
#define MIPS_LD8(s, a, left) iop::Bus::Load(s, a, 1)
#define MIPS_LD16(s, a, left) iop::Bus::Load(s, a, 2)
#define MIPS_LD32(s, a, left) iop::Bus::Load(s, a, 4)
#define MIPS_ST8(s, a, v, left) iop::Bus::Store(s, a, v, 1)
#define MIPS_ST16(s, a, v, left) iop::Bus::Store(s, a, v, 2)
#define MIPS_ST32(s, a, v, left) iop::Bus::Store(s, a, v, 4)
#define MIPS_FETCH(s, a, out) iop::Bus::Fetch(s, a, out)
#include "mips/r3000a_interp.h"

namespace iop
{
namespace
{
constexpr uint32_t EXCEPTION = 0x80000080, SYSTEM_CALL = 8;
constexpr size_t MOST_THREADS = 256, MOST_CALLS = 1024, MOST_MODULES = 200;
constexpr int32_t NO_MEMORY = -400, NO_LINK = -200, NO_MODULE = -202;
constexpr uint32_t MODULE_STACK = 0x2000, MODULE_PRIORITY = 8;
constexpr int64_t FOREVER = INT64_MAX;
std::string Hex(uint32_t v)
{
    char t[16];
    std::snprintf(t, sizeof t, "0x%08x", v);
    return t;
}
// The timers: how wide each is, and the interrupt it gives.
constexpr uint32_t TIMER_AT[6] = {0x1F801100, 0x1F801110, 0x1F801120, 0x1F801480, 0x1F801490, 0x1F8014A0};
constexpr int TIMER_LINE[6] = {4, 5, 6, 14, 15, 16};
constexpr uint32_t T_BACK = 0x08, T_TARGET = 0x10, T_END = 0x20, T_REACHED = 0x800, T_OVER = 0x1000;
} // namespace

Modules::Modules(Side& side) : side_(side), cpu_(std::make_unique<Processor>())
{
    cpu_->modules = this, cpu_->ram = side.ram_.data();
    MipsState& s = cpu_->s;
    s.user = cpu_.get();
    s.cop0[MIPS_C0_STATUS] = 1;
    s.pc = STUB_IDLE, s.npc = s.pc + 4;
    threads_.resize(1), semaphores_.resize(1), events_.resize(1), boxes_.resize(1), pools_.resize(1);
    // What a thread, a module's start and an interrupt's handler come back to: a system call each. And the loop of a server's thread.
    const auto put = [&](uint32_t at, std::initializer_list<uint32_t> words) {
        for (const uint32_t w : words)
            PutWord(at, w), at += 4;
    };
    put(STUB_THREAD_END, {CodeOf(OURS, OUR_THREAD_END), 0});
    put(STUB_CALL_END, {CodeOf(OURS, OUR_CALL_END), 0});
    put(STUB_IDLE, {0x1000FFFF, 0}); // b to itself
    put(STUB_NEXT, {CodeOf(L_SIFCMD, 20), 0});
    put(STUB_SLEEP, {CodeOf(L_THBASE, 24), 0});
    put(STUB_DONE, {CodeOf(OURS, OUR_REQUEST_DONE), 0});
    // Serve one request (a0: the server): its function(number, buffer, size), then its answer goes back.
    put(STUB_SERVE, {
        0x27BDFFE0,                                 // addiu sp, sp, -32
        0xAFBF001C,                                 // sw ra, 28(sp)
        0xAFB00018,                                 // sw s0, 24(sp)
        0x00808021,                                 // addu s0, a0, zero
        0x8E040024,                                 // lw a0, 36(s0)       the function's number
        0x8E050008,                                 // lw a1, 8(s0)        the buffer
        0x8E06000C,                                 // lw a2, 12(s0)       its size
        0x8E020004,                                 // lw v0, 4(s0)        the server's function
        0x00000000,
        0x0040F809,                                 // jalr v0
        0x00000000,
        0x02002021,                                 // addu a0, s0, zero
        0x0C000000 | STUB_DONE >> 2,                // jal done(server, answer)
        0x00402821,                                 // addu a1, v0, zero
        0x8FB00018, 0x8FBF001C, 0x00000000,         // lw s0; lw ra
        0x03E00008, 0x27BD0020});                   // jr ra; addiu sp, sp, 32
    // Serve for ever (a0: the queue).
    put(STUB_LOOP, {
        0x00808021,                                 // addu s0, a0, zero
        0x0C000000 | STUB_NEXT >> 2,                // jal next(queue)
        0x02002021,                                 // addu a0, s0, zero
        0x10400005,                                 // beq v0, zero, +5: nothing there
        0x00000000,
        0x0C000000 | STUB_SERVE >> 2,               // jal serve(server)
        0x00402021,                                 // addu a0, v0, zero
        0x1000FFF9,                                 // b to the first jal
        0x00000000,
        0x0C000000 | STUB_SLEEP >> 2,               // jal sleep
        0x00000000,
        0x1000FFF5,                                 // b to the first jal
        0x00000000});
}
Modules::~Modules() = default;

// --- memory ---
uint32_t Modules::Word(uint32_t at) const { return Bus::Load(&cpu_->s, at & ~3u, 4); }
uint8_t Modules::Byte(uint32_t at) const { return (uint8_t)Bus::Load(&cpu_->s, at, 1); }
void Modules::PutWord(uint32_t at, uint32_t v) { Bus::Store(&cpu_->s, at & ~3u, v, 4); }
void Modules::PutByte(uint32_t at, uint8_t v) { Bus::Store(&cpu_->s, at, v, 1); }
std::string Modules::TextAt(uint32_t at, uint32_t most) const
{
    std::string t;
    for (uint8_t c; t.size() < most && (c = Byte(at + (uint32_t)t.size())) != 0;)
        t += (char)c;
    return t;
}
uint32_t Modules::A(int n) const { return n < 4 ? cpu_->s.r[4 + n] : Word(cpu_->s.r[29] + (uint32_t)n * 4); }

// --- threads ---
void Modules::SaveTo(Registers& r) const
{
    const MipsState& s = cpu_->s;
    std::copy_n(s.r, 32, r.r);
    r.hi = s.hi, r.lo = s.lo, r.pc = s.pc, r.npc = s.npc, r.slot = s.slot, r.pend_reg = s.pend_reg, r.pend_val = s.pend_val, r.status = s.cop0[MIPS_C0_STATUS];
}
void Modules::LoadFrom(const Registers& r)
{
    MipsState& s = cpu_->s;
    std::copy_n(r.r, 32, s.r);
    s.hi = r.hi, s.lo = r.lo, s.pc = r.pc, s.npc = r.npc, s.slot = r.slot, s.pend_reg = r.pend_reg, s.pend_val = r.pend_val, s.cop0[MIPS_C0_STATUS] = r.status;
}
int32_t Modules::NewThread(uint32_t attr, uint32_t option, uint32_t entry, uint32_t stack_size, uint32_t priority)
{
    if (entry & 3)
        return -402;
    if (priority < 1 || priority > 126)
        return -403;
    stack_size = ((stack_size ? stack_size : 0x4000) + 255) & ~255u;
    auto free = std::find_if(threads_.begin() + 1, threads_.end(), [](const Thread& t) { return !t.status; });
    if (free == threads_.end() && threads_.size() > MOST_THREADS)
        return NO_MEMORY;
    const uint32_t stack = side_.Take(stack_size, 1, 0);
    if (!stack)
        return NO_MEMORY;
    if (free == threads_.end())
        threads_.emplace_back(), free = threads_.end() - 1;
    *free = {};
    free->status = DORMANT, free->attr = attr, free->option = option, free->entry = entry, free->stack = stack, free->stack_size = stack_size;
    free->first_priority = free->priority = priority, free->gp = cpu_->s.r[28];
    std::memset(cpu_->ram + stack, 0xFF, stack_size); // (so a program can see how deep it went)
    return (int32_t)(free - threads_.begin());
}
int32_t Modules::Start(uint32_t id, uint32_t a0, uint32_t a1, const std::vector<uint8_t>* copied)
{
    if (!id || id >= threads_.size() || !threads_[id].status)
        return -407;
    Thread& t = threads_[id];
    if (t.status != DORMANT)
        return -414;
    t.priority = t.first_priority, t.wakeups = 0, t.regs = {};
    uint32_t sp = t.stack + t.stack_size - 0x20;
    if (copied) // a1: a copy of what it is given, on its own stack
    {
        const uint32_t size = std::min<uint32_t>(((uint32_t)copied->size() + 15) & ~15u, t.stack_size / 2);
        sp -= size, a1 = sp;
        for (uint32_t n = 0; n < std::min<size_t>(size, copied->size()); n++)
            PutByte(sp + n, (*copied)[n]);
        sp -= 0x20;
    }
    t.regs.r[4] = a0, t.regs.r[5] = a1, t.regs.r[28] = t.gp, t.regs.r[29] = sp, t.regs.r[31] = STUB_THREAD_END;
    t.regs.pc = t.entry, t.regs.npc = t.entry + 4;
    t.status = READY;
    ready_[t.priority].push_back(id);
    return 0;
}
void Modules::Unqueue(uint32_t id)
{
    for (auto& [p, q] : ready_)
        std::erase(q, id);
}
void Modules::EndThread(uint32_t id)
{
    Thread& t = threads_[id];
    Unqueue(id);
    t.status = DORMANT, t.why = NOTHING;
    if (id == current_)
        current_ = 0;
}
void Modules::Wait(Why why, uint32_t id)
{
    if (!current_ || in_call_)
        return;
    Thread& t = threads_[current_];
    cpu_->s.r[2] = 0;
    SaveTo(t.regs);
    t.status = WAIT, t.why = why, t.id = id, t.due = ++order_;
    current_ = 0;
}
void Modules::MakeReady(uint32_t id, uint32_t result)
{
    Thread& t = threads_[id];
    if (!(t.status & WAIT))
        return;
    t.why = NOTHING, t.regs.r[2] = result;
    if (t.status & SUSPENDED)
        return void(t.status = SUSPENDED);
    t.status = READY;
    ready_[t.priority].push_back(id);
}
void Modules::Schedule()
{
    if (in_call_)
        return;
    for (auto& [priority, queue] : ready_)
    {
        if (queue.empty())
            continue;
        if (current_ && threads_[current_].priority <= priority)
            return;
        const uint32_t next = queue.front();
        queue.pop_front();
        if (current_)
        {
            SaveTo(threads_[current_].regs);
            threads_[current_].status = READY;
            ready_[threads_[current_].priority].push_front(current_);
        }
        current_ = next, threads_[next].status = RUN;
        LoadFrom(threads_[next].regs);
        return;
    }
    if (!current_)
    {
        MipsState& s = cpu_->s;
        s.pc = STUB_IDLE, s.npc = s.pc + 4, s.slot = s.pend_reg = 0, s.cop0[MIPS_C0_STATUS] = 1;
    }
}
bool Modules::FirstWaiting(Why why, uint32_t id, bool by_priority, uint32_t& thread) const
{
    // (Who began to wait first isn't kept apart from the number: threads wait in the order they came, by `due`, which nothing else uses then.)
    bool found = false;
    for (uint32_t n = 1; n < threads_.size(); n++)
        if (const Thread& t = threads_[n]; (t.status & WAIT) && t.why == why && t.id == id)
            if (!found || (by_priority && t.priority != threads_[thread].priority ? t.priority < threads_[thread].priority : t.due < threads_[thread].due))
                thread = n, found = true;
    return found;
}
int32_t Modules::Wake(uint32_t id)
{
    if (!id || id >= threads_.size() || !threads_[id].status)
        return -407;
    Thread& t = threads_[id];
    if (t.status == DORMANT)
        return -413;
    if ((t.status & WAIT) && t.why == SLEEP)
        MakeReady(id);
    else
        t.wakeups++;
    return 0;
}
int32_t Modules::SignalSemaphore(uint32_t id)
{
    if (id >= semaphores_.size() || !semaphores_[id].used)
        return -408;
    Semaphore& s = semaphores_[id];
    uint32_t t = 0;
    if (FirstWaiting(SEMAPHORE, id, s.attr & 1, t))
        return MakeReady(t), 0;
    if (s.count >= s.most)
        return -420;
    s.count++;
    return 0;
}
bool Modules::Matches(Event& e, uint32_t bits, uint32_t mode, uint32_t& seen)
{
    if (mode & 1 ? !(e.bits & bits) : (e.bits & bits) != bits) // one of them, or all
        return false;
    seen = e.bits;
    if (mode & 0x10)
        e.bits = 0;
    return true;
}
int32_t Modules::SetEvent(uint32_t id, uint32_t bits)
{
    if (id >= events_.size() || !events_[id].used)
        return -409;
    Event& e = events_[id];
    e.bits |= bits;
    std::vector<uint32_t> waiting;
    for (uint32_t n = 1; n < threads_.size(); n++)
        if ((threads_[n].status & WAIT) && threads_[n].why == EVENT && threads_[n].id == id)
            waiting.push_back(n);
    std::stable_sort(waiting.begin(), waiting.end(), [&](uint32_t a, uint32_t b) { return threads_[a].due < threads_[b].due; });
    for (const uint32_t n : waiting)
        if (uint32_t seen = 0; Matches(e, threads_[n].bits, threads_[n].mode, seen))
        {
            if (threads_[n].to)
                PutWord(threads_[n].to, seen);
            MakeReady(n);
        }
    return 0;
}

// --- interrupts and calls back ---
void Modules::CallBack(uint32_t func, uint32_t gp, uint32_t a0, uint32_t a1, uint32_t a2, std::function<void(uint32_t)> after)
{
    if (!func || calls_.size() >= MOST_CALLS)
        return;
    calls_.push_back({func, {a0, a1, a2, 0}, gp, std::move(after)});
    limit_ = 0;
}
bool Modules::BeginCall()
{
    MipsState& s = cpu_->s;
    if (in_call_ || calls_.empty() || (current_ && !(s.cop0[MIPS_C0_STATUS] & 1)))
        return false;
    const Call c = std::move(calls_.front());
    calls_.pop_front();
    SaveTo(under_call_);
    in_call_ = true, after_call_ = c.after;
    std::copy_n(c.a, 4, s.r + 4);
    s.r[28] = c.gp, s.r[29] = CALL_STACK_TOP - 0x20, s.r[31] = STUB_CALL_END;
    s.pc = c.func, s.npc = c.func + 4, s.slot = s.pend_reg = 0;
    s.cop0[MIPS_C0_STATUS] = 0; // no other one until it is through
    return true;
}
void Modules::Interrupt(int line)
{
    const auto h = handlers_.find(line);
    if (h == handlers_.end() || !(line_on_ >> line & 1))
        return void(line_waits_ |= 1ull << line);
    line_waits_ &= ~(1ull << line);
    CallBack(h->second.func, h->second.gp, h->second.arg, 0, 0, [this, line](uint32_t v) { if (!v) line_on_ &= ~(1ull << line); }); // (0: that was the last one)
}
void Modules::Picture(bool begins)
{
    for (uint32_t n = 1; n < threads_.size(); n++)
        if ((threads_[n].status & WAIT) && threads_[n].why == (begins ? PICTURE_BEGIN : PICTURE_END))
            MakeReady(n);
    for (const PictureHandler& h : picture_handlers_)
        if (h.end == !begins)
            CallBack(h.func, h.gp, h.arg, 0, 0, [this, h](uint32_t v) {
                if (!v) // it doesn't want to be called again
                    std::erase_if(picture_handlers_, [&](const PictureHandler& x) { return x.func == h.func && x.end == h.end; });
            });
    Interrupt(begins ? 0 : 11);
}

// --- the timers ---
int64_t Modules::TimerTick(const Timer& t) const { return (t.source == 2 ? 3 : t.source == 4 ? 2344 : 1) * (int64_t)t.scale; } // (cycles; the pixel clock's 2.7 rounded)
void Modules::TimerSet(Timer& t, uint32_t count) { t.held = &t < timers_ + 3 ? count & 0xFFFF : count, t.since = cpu_->s.cycles; }
uint32_t Modules::TimerCount(const Timer& t) const
{
    const uint64_t c = t.held + (t.runs ? (uint64_t)((cpu_->s.cycles - t.since) / TimerTick(t)) : 0);
    if ((t.mode & T_BACK) && t.target && t.held <= t.target && c > t.target) // (it has gone round since; see TimerDue)
        return (uint32_t)(c % t.target);
    return (uint32_t)(&t < timers_ + 3 ? c & 0xFFFF : c);
}
int64_t Modules::TimerDue(const Timer& t, bool* end) const
{
    if (!t.runs)
        return FOREVER;
    const int64_t size = &t < timers_ + 3 ? 0x10000 : 0x100000000ll;
    int64_t to_target = FOREVER, to_end = FOREVER;
    if (t.at_target.func || (t.mode & (T_TARGET | T_BACK)))
        to_target = (int64_t)t.target > t.held ? (int64_t)t.target - t.held : size - t.held + t.target;
    if (t.at_end.func || (t.mode & T_END))
        to_end = size - t.held;
    if (end)
        *end = to_end < to_target;
    int64_t n = std::min(to_target, to_end);
    // One that goes round every few cycles is looked at every 128: no handler could follow it on the console either, and its flags stay set.
    // (One that goes round slowly but is nearly there, or that has its end before its short target, comes when it is due.)
    constexpr int64_t OFTEN = 128;
    if (const int64_t tick = TimerTick(t); n == to_target && (t.mode & T_BACK) && t.target && t.target * tick < OFTEN && n * tick < OFTEN)
        n += (OFTEN - n * tick + t.target * tick - 1) / (t.target * tick) * t.target;
    return n == FOREVER ? FOREVER : t.since + n * TimerTick(t);
}

// --- time ---
void Modules::Due()
{
    const int64_t now = cpu_->s.cycles;
    for (uint32_t n = 1; n < threads_.size(); n++)
        if ((threads_[n].status & WAIT) && threads_[n].why == DELAY && threads_[n].due <= now)
            MakeReady(n);
    for (size_t n = 0; n < alarms_.size();)
        if (alarms_[n].due <= now)
        {
            const Alarm a = alarms_[n];
            alarms_.erase(alarms_.begin() + (ptrdiff_t)n);
            CallBack(a.func, a.gp, a.arg, 0, 0, [this, a](uint32_t again) { if (again) alarms_.push_back({cpu_->s.cycles + again, a.func, a.arg, a.gp}); });
        }
        else
            n++;
    for (int n = 0; n < 6; n++)
    {
        Timer& t = timers_[n];
        for (bool end = false; TimerDue(t, &end) <= now;)
        {
            const int64_t when = TimerDue(t, &end);
            t.since = when, t.held = end || (t.mode & T_BACK) ? 0 : t.target;
            t.mode |= end ? T_OVER : T_REACHED;
            const Handler h = end ? t.at_end : t.at_target;
            if (h.func)
                CallBack(h.func, h.gp, h.arg, 0, 0, [this, n, end](uint32_t again) { // what it gives back is the next target; 0: no more
                    if (!again)
                        (end ? timers_[n].at_end : timers_[n].at_target).func = 0;
                    else if (!end)
                        timers_[n].target = n < 3 ? again & 0xFFFF : again;
                });
            else if (t.mode & (end ? T_END : T_TARGET))
                Interrupt(TIMER_LINE[n]);
            if (calls_.size() > 64)
                break; // (nobody takes them)
        }
    }
    if (drive_due_ && drive_due_ <= now)
    {
        drive_due_ = 0;
        for (uint32_t n = 1; n < threads_.size(); n++)
            if ((threads_[n].status & WAIT) && threads_[n].why == DRIVE)
                MakeReady(n);
        CallBack(drive_callback_, drive_callback_gp_, drive_reason_);
    }
    for (int n = 0; n < 16; n++)
        if (Transfer& t = transfers_[n]; t.due && t.due <= now)
        {
            t.due = 0, t.control &= ~0x01000000u;
            Interrupt(n < 7 ? 0x20 + n : 0x21 + n);
        }
}
int64_t Modules::Next() const
{
    const int64_t now = cpu_->s.cycles;
    if (in_call_ || current_ || !calls_.empty() || std::any_of(ready_.begin(), ready_.end(), [](const auto& q) { return !q.second.empty(); }))
        return now;
    int64_t due = drive_due_ ? drive_due_ : FOREVER;
    for (const Thread& t : threads_)
        if ((t.status & WAIT) && t.why == DELAY)
            due = std::min(due, t.due);
    for (const Alarm& a : alarms_)
        due = std::min(due, a.due);
    for (const Timer& t : timers_)
        due = std::min(due, TimerDue(t, nullptr));
    for (const Transfer& t : transfers_)
        due = t.due ? std::min(due, t.due) : due;
    return std::max(due, now);
}
void Modules::Run(int64_t until)
{
    MipsState& s = cpu_->s;
    if (!Any() || busy_)
        return void(s.cycles = std::max(s.cycles, until));
    busy_ = true;
    while (s.cycles < until)
    {
        Due();
        if (!BeginCall())
            Schedule();
        const bool idle = !current_ && !in_call_;
        // (What is due while a thread runs: the same list, asked as if nobody ran.)
        const uint32_t was = std::exchange(current_, 0);
        const bool call = std::exchange(in_call_, false);
        std::deque<Call> calls;
        calls.swap(calls_);
        std::map<uint32_t, std::deque<uint32_t>> ready;
        ready.swap(ready_);
        const int64_t next = Next();
        current_ = was, in_call_ = call, calls_.swap(calls), ready_.swap(ready);
        if (idle)
        {
            s.cycles = std::min(until, std::max(next, s.cycles + 1));
            continue;
        }
        limit_ = std::max(std::min(until, next), s.cycles + 1);
        Step();
    }
    busy_ = false;
}
void Modules::Step()
{
    MipsState& s = cpu_->s;
    while (s.cycles < limit_)
    {
        r3000a_step(&s);
        if (s.pc == EXCEPTION)
            Trapped();
    }
}
void Modules::Trapped()
{
    MipsState& s = cpu_->s;
    const uint32_t cause = s.cop0[MIPS_C0_CAUSE] >> 2 & 31, at = s.cop0[MIPS_C0_EPC], word = Word(at);
    mips_rfe(&s);
    if (cause == SYSTEM_CALL && word >> 6)
    {
        s.pc = s.r[31], s.npc = s.pc + 4; // (a stub is a whole function: it goes back to whoever called it)
        Answer(word >> 6);
        limit_ = 0; // (another thread may run now, something new may be due)
        return;
    }
    static const char* const names[] = {"an interrupt", "?", "?", "?", "a load from an odd address", "a store to an odd address", "code where there is no memory", "a bus error", "a system call", "a breakpoint",
                                        "an unknown instruction", "a coprocessor that isn't there", "an overflow"};
    Broken(std::string(cause < 13 ? names[cause] : "?") + " at " + Hex(at));
}
void Modules::Broken(const std::string& why)
{
    std::string where;
    for (const Loaded& m : modules_)
        if (const uint32_t at = cpu_->s.cop0[MIPS_C0_EPC] & 0x1FFFFFFF; m.there && at >= m.at && at - m.at < m.size)
            where = " (" + m.name + " + " + Hex(at - m.at) + ")";
    side_.Miss("a module on the second processor stopped: " + why + where);
    if (in_call_) // the handler is left; whoever it interrupted goes on
    {
        in_call_ = false, LoadFrom(under_call_);
        after_call_ = {};
    }
    else if (current_)
    {
        auto ended = std::move(threads_[current_].ended);
        EndThread(current_);
        if (ended)
            ended(1);
    }
    limit_ = 0;
}

// --- loading ---
int32_t Modules::Find(const std::string& name) const
{
    for (size_t n = 0; n < modules_.size(); n++)
        if (modules_[n].there && modules_[n].name == name)
            return (int32_t)n + FIRST_MODULE;
    return NO_MODULE;
}
int32_t Modules::Load(const ps2::Module& m, const std::string& name, const std::vector<uint8_t>& arguments, std::function<void(int32_t, uint32_t)> done)
{
    if (modules_.size() >= MOST_MODULES)
        return side_.Miss("more than " + std::to_string(MOST_MODULES) + " modules"), NO_MEMORY;
    if (m.image.empty() || (m.image.size() & 3) || m.entry >= m.image.size())
        return NO_LINK;
    // Every library it wants must be there.
    std::vector<const Library*> found;
    for (const ps2::Library& w : m.wants)
    {
        const auto l = std::find_if(libraries_.begin(), libraries_.end(), [&](const Library& x) { return x.name == w.name; });
        found.push_back(l == libraries_.end() ? nullptr : &*l);
        if (l == libraries_.end() && LibraryOf(w.name) < 0)
            return side_.Miss("a module that wants " + w.name + ", which isn't loaded: " + m.name), NO_LINK;
        if (l == libraries_.end())
            continue;
        uint32_t offered = 0; // (its list ends with a zero)
        while (offered < 1024 && Word(l->table + 20 + offered * 4))
            offered++;
        for (const ps2::Library::Function& f : w.functions)
            if (f.number >= offered)
                return side_.Miss("a module that wants function " + std::to_string(f.number) + " of " + w.name + ", which has fewer: " + m.name), NO_LINK;
    }
    const uint32_t size = ((uint32_t)m.image.size() + m.bss_size + 255) & ~255u, at = side_.Take(size, 0, 0);
    if (!at)
        return NO_MEMORY;
    std::vector<uint8_t> code = ps2::PlaceModule(m, at);
    code.resize(size);
    std::memcpy(cpu_->ram + at, code.data(), code.size());
    for (size_t n = 0; n < m.wants.size(); n++)
        for (const ps2::Library::Function& f : m.wants[n].functions)
            if (found[n])
            {
                const uint32_t to = Word(found[n]->table + 20 + f.number * 4);
                PutWord(at + f.offset, 0x08000000 | (to >> 2 & 0x03FFFFFF)), PutWord(at + f.offset + 4, 0); // j function; nop
            }
            else
                PutWord(at + f.offset, CodeOf((uint32_t)LibraryOf(m.wants[n].name), f.number));
    const uint32_t number = (uint32_t)modules_.size();
    modules_.push_back({m.name.empty() ? name : m.name, m.version, at, size, m.entry + at, m.gp + at, true});

    // A thread for its start: (how many arguments, where they are); the first is its name.
    const int32_t id = NewThread(0, 0, m.entry + at, MODULE_STACK, MODULE_PRIORITY);
    if (id < 0)
        return side_.Give(at), modules_.pop_back(), id;
    Thread& t = threads_[(uint32_t)id];
    t.gp = m.gp + at;
    std::vector<std::string> texts = {name};
    for (size_t from = 0; from < arguments.size() && texts.size() < 32;)
    {
        const auto end = std::find(arguments.begin() + (ptrdiff_t)from, arguments.end(), 0);
        texts.emplace_back(arguments.begin() + (ptrdiff_t)from, end);
        from = (size_t)(end - arguments.begin()) + 1;
    }
    Start((uint32_t)id, 0, 0, nullptr);
    uint32_t sp = t.regs.r[29];
    std::vector<uint32_t> places;
    for (const std::string& x : texts)
    {
        const uint32_t room = ((uint32_t)x.size() + 4) & ~3u;
        if (sp - t.stack < room + 0x800)
            break;
        sp -= room;
        for (uint32_t k = 0; k < room; k++)
            PutByte(sp + k, k < x.size() ? (uint8_t)x[k] : 0);
        places.push_back(sp);
    }
    places.push_back(0);
    sp = (sp - (uint32_t)places.size() * 4) & ~15u;
    for (uint32_t k = 0; k < places.size(); k++)
        PutWord(sp + k * 4, places[k]);
    t.regs.r[4] = (uint32_t)places.size() - 1, t.regs.r[5] = sp, t.regs.r[29] = sp - 0x20;
    t.ended = [this, number, id, done](uint32_t v) {
        if ((v & 3) == 1) // it has done what it is for and doesn't stay
        {
            modules_[number].there = false;
            side_.Give(modules_[number].at);
        }
        side_.Give(threads_[(uint32_t)id].stack);
        threads_[(uint32_t)id].status = 0;
        if (done)
            done((int32_t)number + FIRST_MODULE, v);
    };
    limit_ = 0;
    return (int32_t)number + FIRST_MODULE;
}

// --- the registers around the processor ---
uint32_t Modules::ReadChip(uint32_t a)
{
    for (int n = 0; n < 6; n++)
        if (a >= TIMER_AT[n] && a < TIMER_AT[n] + 16)
        {
            Timer& t = timers_[n];
            const uint32_t v = (a & 12) == 0 ? TimerCount(t) : (a & 12) == 4 ? t.mode : t.target;
            if ((a & 12) == 4)
                t.mode &= ~(T_REACHED | T_OVER);
            return v;
        }
    if ((a >= 0x1F801080 && a < 0x1F8010F0) || (a >= 0x1F801500 && a < 0x1F801560))
    {
        const Transfer& t = transfers_[a < 0x1F801100 ? (a - 0x1F801080) >> 4 : 7 + ((a - 0x1F801500) >> 4)];
        return (a & 12) == 0 ? t.address : (a & 12) == 4 ? t.blocks : t.control;
    }
    if (a >= 0x1F900000 && a < 0x1F900800)
        return side_.chip.Read(a & 0x7FF);
    const auto c = chips_.find(a & ~3u);
    return c == chips_.end() ? 0 : c->second >> (a & 3) * 8;
}
void Modules::WriteChip(uint32_t a, uint32_t v, uint32_t size)
{
    for (int n = 0; n < 6; n++)
        if (a >= TIMER_AT[n] && a < TIMER_AT[n] + 16)
        {
            Timer& t = timers_[n];
            const uint32_t count = TimerCount(t);
            if ((a & 12) == 0)
                TimerSet(t, v);
            else if ((a & 12) == 4)
            {
                // bit 8 another clock than the processor's; 9 (the third one) and 13, 14 (the last three): slower
                t.mode = v & 0x7FFF, t.source = v & 0x100 ? (n == 0 ? 2 : 4) : 1;
                t.scale = n == 2 ? (v & 0x200 ? 8 : 1) : n > 2 ? (v >> 13 & 3) == 1 ? 8 : (v >> 13 & 3) == 2 ? 16 : (v >> 13 & 3) == 3 ? 256 : 1 : 1;
                t.runs = true, TimerSet(t, 0);
            }
            else
                TimerSet(t, count), t.target = n < 3 ? v & 0xFFFF : v;
            limit_ = 0;
            return;
        }
    if ((a >= 0x1F801080 && a < 0x1F8010F0) || (a >= 0x1F801500 && a < 0x1F801560))
    {
        const int n = a < 0x1F801100 ? (int)((a - 0x1F801080) >> 4) : 7 + (int)((a - 0x1F801500) >> 4);
        Transfer& t = transfers_[n];
        if ((a & 12) == 0)
            t.address = v & 0xFFFFFF;
        else if ((a & 12) == 4)
            t.blocks = size == 4 ? v : a & 2 ? (t.blocks & 0xFFFF) | v << 16 : (t.blocks & 0xFFFF0000) | (v & 0xFFFF);
        else if (t.control = v; v & 0x01000000)
        {
            const uint32_t words = (t.blocks & 0xFFFF) * std::max(1u, t.blocks >> 16), bytes = std::min(words * 4, Processor::RAM);
            int64_t takes = 64;
            if (n == 4 || n == 7) // the sound chip's two halves
                takes = side_.chip.Transfer(n == 7, cpu_->ram, t.address, bytes, v & 1);
            else
                side_.Miss("a transfer on the second processor's channel " + std::to_string(n));
            t.due = cpu_->s.cycles + takes, limit_ = 0;
        }
        return;
    }
    if (a >= 0x1F900000 && a < 0x1F900800)
        return side_.chip.Write(a & 0x7FF, (uint16_t)v);
    if (chips_.size() < 4096 || chips_.contains(a & ~3u))
    {
        uint32_t& c = chips_[a & ~3u];
        const uint32_t at = (a & 3) * 8, mask = (size == 4 ? ~0u : (1u << size * 8) - 1) << at;
        c = (c & ~mask) | (v << at & mask);
    }
}
} // namespace iop
