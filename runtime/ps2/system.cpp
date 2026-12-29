// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch. See system.h.
//
// The system calls by number, as programs built with the freely licensed PS2SDK make them.
#include "system.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

#include "mips/mips_code.h"
#include "ps2/vu_built.h"

using namespace ee;

namespace ps2
{
namespace
{
// (IDLE_PC: where the processor "is" while no thread can run: nothing lies there, and compiled code notices that it isn't its thread's place)
constexpr uint32_t END_PC = 0x80000200, IDLE_PC = 0x80000300, EXIT_STUB = 0x80000100, KERNEL_STACK = 0x8007FF00;
// How many there may be of each. A program that asks for more gets an error, as on the console, whose kernel has room for 256 threads and
// 256 semaphores; without an end a broken program could fill the PC's memory.
constexpr size_t MOST = 256;
constexpr int MOST_CALLS = 32;     // a system call of the program's own that makes a system call of its own that ...
constexpr uint32_t MOST_SENT = 32; // transfers to the I/O processor with one call
// The table of system calls: 256 words in the kernel's part of memory, each the address of what answers a call. It lies in memory for a reason: the
// library that games are built with looks for it there. It puts two functions of its own in with SetSyscall, searches 0x80000000 to 0x80080000 for their
// addresses, works out from the two places where the table begins, and goes on searching until both agree. Without a table that never ends (this is
// where bought discs stood still). Where it lies and what our own entries point to is our choice: a small stub each, which makes the call.
constexpr uint32_t SYSCALL_STUBS = 0x80010000, SYSCALL_TABLE = 0x80012000, SYSCALLS = 256, STUB_SIZE = 16;
std::string Hex(uint32_t v)
{
    char t[16];
    std::snprintf(t, sizeof t, "%08x", v);
    return t;
}
// Unit 0's memories are 4 KB each and repeat.
uint32_t VuAt(uint32_t p) { return p & ((p & 0x8000) ? 0xFFFF : 0x4FFF); }
} // namespace

System::System() : ram_(RAM_SIZE), scratch_(SCRATCH_SIZE), hardware_(0x10000), vu_memory_(0x10000)
{
    // unit 0's program and data, unit 1's program and data, as they lie at 0x11000000
    vu::Reset(vu_[0], 0, &vu_memory_[0x4000], &vu_memory_[0]);
    vu::Reset(vu_[1], 1, &vu_memory_[0xC000], &vu_memory_[0x8000]);
    vu_[0].other = &vu_[1];
    vu_[0].user = vu_[1].user = this;
    vu_[0].unbuilt = vu_[1].unbuilt = Unbuilt, vu_[0].jumped = vu_[1].jumped = Jumped;
    s_.vu[0] = &vu_[0], s_.vu[1] = &vu_[1];
    s_.bus = {ram_.data(), scratch_.data(), this, ReadHardware, WriteHardware, CatchUp, [](void* user) { return hw::Vu0Alone(((System*)user)->hw_); }};
    s_.cop0[COP0_STATUS] = STATUS_EIE | STATUS_IE;
    hw::Reset(hw_, ram_.data(), scratch_.data(), &vu_[0], &vu_[1]);
    hw_.d_ctrl = 1; // (the console's kernel has switched the transfers on before a program starts)
    s_.user = this;
    s_.trap = Trapped;
    s_.limit = INT64_MAX;
    threads_.resize(1);
    io.read_main = [this](uint32_t address, void* out, uint32_t size) {
        const uint8_t* p = Place(address, size);
        return p ? std::memcpy(out, p, size), true : false;
    };
    io.write_main = [this](uint32_t address, const void* in, uint32_t size) {
        uint8_t* p = Place(address, size);
        return p ? std::memcpy(p, in, size), true : false;
    };
    io.print = [this](std::string_view t) { output += t; };
}
uint8_t* System::Place(uint32_t address, uint32_t size)
{
    uint8_t* const p = Plain(s_, address);
    if (p >= ram_.data() && p < ram_.data() + RAM_SIZE)
        return size <= (size_t)(ram_.data() + RAM_SIZE - p) ? p : nullptr;
    return p && size <= (size_t)(scratch_.data() + SCRATCH_SIZE - p) ? p : nullptr;
}
System::~System() { mips_code_free(&s_); }

void System::Fail(const std::string& why)
{
    if (problem.empty())
        problem = why + " (at " + Hex(s_.pc) + ", called from " + Hex(s_.r[31].w[0]) + ")";
    done_ = true;
    s_.limit = 0;
}

void System::ReadHardware(void* user, uint32_t address, void* out, uint32_t size)
{
    auto& m = *(System*)user;
    const uint32_t p = address & 0x1FFFFFFF;
    hw::Machine& h = m.hw_;
    if (p == h.seen_at && size == h.seen_size && !h.ask_anew && m.s_.cycles < h.quiet_until && !m.vu_[0].running && !m.vu_[1].running)
    {
        std::memcpy(out, &h.seen, size);
        m.s_.steady = h.quiet_until;
        return;
    }
    CatchUp(user);
    if (hw::Read(h, p, out, size))
    {
        // (the transfers' registers, I_STAT and CSR: a timer's count goes on, and reading a queue takes from it)
        if ((size == 4 || size == 8) && ((p >= 0x10008000 && p <= 0x1000F000) || p == 0x12001000))
        {
            h.seen_at = p, h.seen_size = size, std::memcpy(&h.seen, out, size);
            if (!h.ask_anew && !m.vu_[0].running && !m.vu_[1].running)
                m.s_.steady = h.quiet_until; // (the same condition as above, for the next time)
        }
        return;
    }
    std::memset(out, 0, size);
    if (p >= 0x10000000 && p - 0x10000000 + size <= m.hardware_.size())
        std::memcpy(out, &m.hardware_[p - 0x10000000], size);
    if (p >= 0x11000000 && p < 0x11010000)
        std::memcpy(out, &m.vu_memory_[VuAt(p)], size);
}
void System::WriteHardware(void* user, uint32_t address, const void* in, uint32_t size)
{
    auto& m = *(System*)user;
    const uint32_t p = address & 0x1FFFFFFF;
    CatchUp(user);
    if (hw::Write(m.hw_, p, in, size))
    {
        m.s_.cycles = std::max(m.s_.cycles, m.hw_.now); // (it may have had to wait for room in a store)
        m.s_.limit = std::min(m.s_.limit, hw::Next(m.hw_));
        // It shows another picture, or begins to wait for the pause between two of them: then this one is ready.
        // (Before it waits it writes CSR to forget the last pause, whether there was one or not. When it answers SIGNAL or FINISH
        // instead, it has often just wiped the picture: PS2SDK's sample vu1 showed nothing but empty ones that way.)
        uint32_t csr = 0;
        std::memcpy(&csr, in, std::min(size, 4u));
        const bool other = p == 0x12000070 || p == 0x12000090, waits = p == 0x12001000 && !(csr & 0x203);
        if ((other || waits) && m.shown && !m.shown(m.hw_, other ? p >> 5 & 1 : (uint32_t)(m.hw_.chip.pmode >> 1 & 1)))
            m.done_ = true, m.s_.limit = 0;
        return;
    }
    if (p >= 0x10000000 && p - 0x10000000 + size <= m.hardware_.size())
        std::memcpy(&m.hardware_[p - 0x10000000], in, size);
    if (p >= 0x11000000 && p < 0x11010000)
    {
        const uint32_t at = VuAt(p);
        if (at & 0x4000)
            std::memcpy(&m.vu_memory_[at], in, size);
        else
            vu::Upload(m.vu_[at >> 15], at & 0x3FFF, in, size);
    }
}
vu::Library System::Together(std::span<const vu::Library* const> parts, std::vector<const vu::Piece*>& all)
{
    all.clear();
    for (const vu::Library* l : parts)
        all.insert(all.end(), l->pieces, l->pieces + l->count);
    return {all.data(), (uint32_t)all.size()};
}
void System::Jumped(vu::Machine& m, uint32_t start, uint32_t to)
{
    if (auto& t = *(System*)m.user; t.found)
        t.found->NoteVu(&m == &t.vu_[1], start, m.code, to);
}
void System::Unbuilt(vu::Machine& m, uint32_t start)
{
    auto& t = *(System*)m.user;
    if (t.found)
        t.found->NoteVu(&m == &t.vu_[1], start, m.code);
    if (t.collect)
        t.vu_started.insert({{&m == &t.vu_[1], start}, std::vector<uint8_t>(m.code, m.code + m.code_mask + 1)});
}

bool System::Load(const ps2::Program& program, const MipsPiece* const* compiled, size_t pieces)
{
    for (const auto& seg : program.segments)
        if (uint8_t* to = Plain(s_, seg.address))
            std::memcpy(to, seg.data.data(), seg.data.size());
    Put32(EXIT_STUB, 0x24030023); // li v1, ExitThread
    Put32(EXIT_STUB + 4, 0x0000000C);
    for (uint32_t n = 0; n < SYSCALLS; n++)
    {
        const uint32_t stub = SYSCALL_STUBS + n * STUB_SIZE, words[] = {0x24030000 | n, 0x0000000C, 0x03E00008, 0}; // li v1, n; syscall; jr ra; nop
        for (uint32_t k = 0; k < 4; k++)
            Put32(stub + k * 4, words[k]);
        Put32(SYSCALL_TABLE + n * 4, stub);
    }
    if (pieces && !mips_code_init(&s_))
        return Fail("no memory for the compiled code's tables"), false;
    for (size_t n = 0; n < pieces; n++)
        if (!mips_code_add(&s_, compiled[n]))
            return Fail("no memory for the compiled code's tables"), false;
    threads_.push_back({});
    threads_[1].status = RUN;
    threads_[1].priority = threads_[1].initial_priority = 1;
    current_ = 1;
    s_.pc = program.entry;
    return true;
}
bool System::RunPicture()
{
    Loop(END_PC, hw_.pictures + 1);
    if (s_.pc == END_PC)
        done_ = true;
    return !done_;
}
bool System::Run(const ps2::Program& program, const MipsPiece* compiled, uint64_t max_instructions)
{
    max_ = (int64_t)max_instructions;
    if (Load(program, &compiled, compiled ? 1 : 0))
        Loop(END_PC);
    return problem.empty();
}

void System::Loop(uint32_t end_pc, uint64_t until)
{
    while (!done_ && s_.pc != end_pc && hw_.pictures < until)
    {
        if (ask_ && ask_(ask_user_))
        {
            stopped_ = done_ = true, s_.limit = 0;
            break;
        }
        if (s_.pc == IDLE_PC)
            Idle();
        else if (const MipsFn fn = s_.code ? mips_code_find(&s_, s_.pc) : nullptr)
        {
            s_.limit = std::min({s_.cycles + (io.Busy() ? 8000 : 100000), hw::Next(hw_), NextAlarm()}); // (the other processor's turn comes often)
            fn(&s_);
        }
        else
        {
            if (collect)
                missed[s_.pc]++;
            if (found)
                found->Note(s_.pc, ram_.data(), new_code_);
            interpreted += InterpretBlock(s_);
        }
        instructions = (uint64_t)s_.cycles;
        if (s_.cycles > max_)
            Fail("still running after " + std::to_string(max_) + " instructions");
        hw::Run(hw_, s_.cycles);
        io.Run(s_.cycles);
        HalfPictures();
        for (vu::Machine& m : vu_)
            if (m.problem)
                Fail(std::string("vector unit: ") + m.problem);
        if (!done_ && !io.to_main.empty())
            Interrupts();
        // Every interrupt that waits is answered before compiled code gets its next block (up to 100,000 cycles);
        // the bound only stops a handler that never clears its cause from hanging the test.
        for (int n = 0; n < 64 && !done_ && (s_.cop0[COP0_STATUS] & (STATUS_EIE | STATUS_EXL | STATUS_ERL)) == STATUS_EIE && Answer(); n++)
            ;
    }
}

System::Context System::Save() const
{
    Context c;
    std::memcpy(c.r, s_.r, sizeof c.r);
    std::memcpy(c.f, s_.f, sizeof c.f);
    c.hi = s_.hi, c.lo = s_.lo, c.sa = s_.sa, c.acc = s_.acc, c.fcr31 = s_.fcr31, c.pc = s_.pc, c.acc_over = s_.acc_over;
    return c;
}
void System::Restore(const Context& c)
{
    std::memcpy(s_.r, c.r, sizeof c.r);
    std::memcpy(s_.f, c.f, sizeof c.f);
    s_.hi = c.hi, s_.lo = c.lo, s_.sa = c.sa, s_.acc = c.acc, s_.fcr31 = c.fcr31, s_.pc = c.pc, s_.acc_over = c.acc_over;
}
uint32_t System::CallGuest(uint32_t func, uint32_t a0, uint32_t a1, uint32_t a2)
{
    if (calls_ >= MOST_CALLS) // (each is one more on the PC's own stack)
        return Fail("its own system calls call each other without end"), 0;
    calls_++;
    const Context before = Save();
    Set32(s_, 4, a0);
    Set32(s_, 5, a1);
    Set32(s_, 6, a2);
    Set32(s_, 29, KERNEL_STACK);
    Set32(s_, 31, END_PC);
    s_.pc = func;
    Loop(END_PC);
    calls_--;
    const uint32_t v = s_.r[2].w[0];
    if (!done_)
        Restore(before);
    return v;
}

// --- threads ---
void System::MakeReady(uint32_t id)
{
    Thread& t = threads_[id];
    t.wait_type = t.wait_id = 0;
    if (t.status & SUSPEND)
    {
        t.status = SUSPEND;
        return;
    }
    t.status = READY;
    if (ready_.size() > MOST) // (priorities that were used once)
        std::erase_if(ready_, [](const auto& q) { return q.second.empty(); });
    ready_[t.priority].push_back(id);
}
void System::Leave(uint32_t status)
{
    if (!current_)
        return;
    threads_[current_].context = Save();
    threads_[current_].status = status;
    current_ = 0;
    s_.pc = IDLE_PC; // (until Schedule puts another thread there)
    idle_from_ = s_.cycles;
}
void System::Schedule()
{
    if (in_interrupt_ || done_)
        return; // threads change places when the handler is through
    for (auto& [priority, queue] : ready_)
    {
        if (queue.empty())
            continue;
        if (current_ && threads_[current_].priority <= priority)
            return;
        const uint32_t next = queue.front(), old = current_;
        queue.pop_front();
        if (old)
        {
            Leave(READY);
            ready_[threads_[old].priority].push_front(old);
        }
        current_ = next;
        threads_[next].status = RUN;
        Restore(threads_[next].context);
        return;
    }
    // Nobody can run: Loop lets the time pass (Idle), unless every thread has ended: then so has the program.
    if (!current_ && std::none_of(threads_.begin(), threads_.end(), [](const Thread& t) { return t.status & (WAIT | SUSPEND); }))
        done_ = true, s_.limit = 0;
}
void System::Idle()
{
    // Until an interrupt, or until the I/O side answers a call that had to wait (the sound's room). One step: Loop does the rest.
    if (!io.to_main.empty())
        return Interrupts();
    if (!io.Waits() && !io.Busy() && alarms_.empty() && std::none_of(handlers_.begin(), handlers_.end(), [this](const Handler& h) { return (h.dma ? hw_.d_stat >> 16 : hw_.i_mask) >> h.cause & 1; }))
        return Fail("every thread waits and nothing is left that could wake one");
    if (Answer())
    {
        idle_from_ = s_.cycles;
        return;
    }
    s_.cycles = std::max(s_.cycles, std::min({hw::Next(hw_), NextAlarm(), std::max(io.Next(), s_.cycles + 8000)}));
    if (!io.Busy() && s_.cycles - idle_from_ > 10 * hw::FIELD_CYCLES)
        Fail("every thread waits, and no interrupt wakes one");
}
int32_t System::StartThread(uint32_t id, uint32_t arg)
{
    if (id == 0 || id >= threads_.size() || threads_[id].status != DORMANT)
        return -1;
    Thread& t = threads_[id];
    t.context = {};
    t.priority = t.initial_priority;
    t.wakeups = 0;
    t.context.pc = t.func;
    t.context.r[4].d[0] = Sext(arg);
    t.context.r[28].d[0] = Sext(t.gp);
    t.context.r[29].d[0] = Sext(t.stack + t.stack_size - 0x2A0); // room for the kernel's register copy
    t.context.r[31].d[0] = Sext(EXIT_STUB);
    MakeReady(id);
    return (int32_t)id;
}
int32_t System::EndThread(uint32_t id)
{
    if (id == 0 || id >= threads_.size() || !threads_[id].status || threads_[id].status == DORMANT)
        return -1;
    if (id == current_)
        Leave(DORMANT);
    for (auto& [p, q] : ready_)
        std::erase(q, id);
    for (auto& s : semas_)
        std::erase(s.waiting, id);
    Thread& t = threads_[id];
    t.status = DORMANT;
    t.priority = t.initial_priority;
    t.wait_type = t.wait_id = 0;
    return (int32_t)id;
}
int32_t System::Wakeup(uint32_t id)
{
    if (id == 0 || id >= threads_.size() || !threads_[id].status || threads_[id].status == DORMANT)
        return -1;
    if ((threads_[id].status & WAIT) && threads_[id].wait_type == 1)
        MakeReady(id);
    else
        threads_[id].wakeups++;
    return (int32_t)id;
}
void System::Signal(uint32_t id)
{
    Semaphore& s = semas_[id];
    if (s.waiting.empty())
    {
        s.count++;
        return;
    }
    const uint32_t t = s.waiting.front();
    s.waiting.pop_front();
    threads_[t].context.r[2].d[0] = Sext(id);
    MakeReady(t);
}

void System::Trapped(State& s, Trap what, uint32_t word)
{
    auto& m = *(System*)s.user;
    if (what == Trap::Syscall)
        return m.Syscall(s.r[3].sw[0]);
    if (what == Trap::Eret)
    { // Back from an exception. Programs use it without one, to change Status and go on in one step (the library's timer code does).
        const uint32_t level = s.cop0[COP0_STATUS] & STATUS_ERL ? STATUS_ERL : STATUS_EXL;
        s.pc = s.cop0[level == STATUS_ERL ? COP0_ERROR_EPC : COP0_EPC];
        s.cop0[COP0_STATUS] &= ~level;
        return;
    }
    const OpInfo* op = Decode(word);
    m.Fail(std::string(what == Trap::Unimplemented ? "can't run " : "trap: ") + (op ? op->name : "") + " " + Hex(word));
}

void System::Syscall(int32_t number)
{
    // A negative number is the same call made from an interrupt handler.
    const uint32_t n = (uint32_t)(number < 0 ? -number : number) & 0xFF;
    // The program may have put a function of its own into the table. (A call from one of our stubs is for us: such a function calls what was there before.)
    if (const uint32_t stub = SYSCALL_STUBS + n * STUB_SIZE, entry = U32(SYSCALL_TABLE + n * 4); entry != stub && s_.pc != stub + 8)
        return Set32(s_, 2, CallGuest(entry, Arg(0), Arg(1), Arg(2)));
    int32_t v = 0;
    const uint32_t a0 = Arg(0), a1 = Arg(1), a2 = Arg(2);
    const bool thread_ok = a0 && a0 < threads_.size() && threads_[a0].status;
    const bool sema_ok = a0 < semas_.size() && semas_[a0].max >= 0;
    const uint32_t self_or = a0 ? a0 : current_; // calls where 0 means "myself"
    const bool other_ok = self_or < threads_.size() && threads_[self_or].status;
    switch (n)
    {
    case 4: // Exit
        done_ = true;
        s_.limit = 0;
        return;
    case 16: case 18: // Add(Intc|Dmac)Handler(cause, func, before, arg)
    {
        v = -1;
        if (handlers_.size() >= MOST)
            break;
        // `before`: another one's number, 0 first, -1 last (ps2autotests kernel/ee/interrupt)
        const auto at = a2 == 0 ? handlers_.begin() : std::find_if(handlers_.begin(), handlers_.end(), [a2](const Handler& h) { return h.id == a2; });
        handlers_.insert(at, {++handler_id_, a0, a1, Arg(3), n == 18, false});
        v = (int32_t)handler_id_;
        break;
    }
    case 17: case 19:
        std::erase_if(handlers_, [&](const Handler& h) { return h.id == a1 && h.cause == a0 && h.dma == (n == 19); });
        break;
    case 20: case 21: case 26: case 27: // (En|Dis)ableIntc
        v = (hw_.i_mask >> (a0 & 15) & 1) == (n & 1);
        hw_.seen_at = 0, hw_.i_mask = (hw_.i_mask & ~(1u << (a0 & 15))) | (uint32_t)!(n & 1) << (a0 & 15);
        break;
    case 22: case 23: case 28: case 29: // (En|Dis)ableDmac
        v = (hw_.d_stat >> (16 + (a0 & 15)) & 1) == (n & 1);
        hw_.seen_at = 0, hw_.d_stat = (hw_.d_stat & ~(0x10000u << (a0 & 15))) | (uint32_t)!(n & 1) << (16 + (a0 & 15));
        break;
    case 24: case 30: // SetAlarm(lines of the picture, func, arg): func(number, lines, arg) is called once when they have passed
        v = -1;
        if (alarms_.size() < MOST)
            alarms_.push_back({++alarm_id_, a0 & 0xFFFF, a1, a2, s_.r[28].w[0], s_.cycles + (int64_t)(a0 & 0xFFFF) * hw::FIELD_CYCLES * 2 / 525}), v = (int32_t)alarm_id_;
        break;
    case 25: case 31: // ReleaseAlarm
        v = std::erase_if(alarms_, [a0](const Alarm& x) { return x.id == a0; }) ? (int32_t)a0 : -1;
        break;
    case 92: case 93: case 94: case 95: // (En|Dis)able(Intc|Dmac)Handler(cause, number)
        v = 0;
        for (Handler& h : handlers_)
            if (h.id == a1 && h.cause == a0 && h.dma == (n >= 94))
                h.off = n & 1, v = 1;
        break;
    case 32: // CreateThread
    {
        Thread t;
        t.status = DORMANT;
        t.func = U32(a0 + 4), t.stack = U32(a0 + 8), t.stack_size = U32(a0 + 12), t.gp = U32(a0 + 16);
        t.priority = t.initial_priority = (int32_t)U32(a0 + 20);
        t.attr = U32(a0 + 28), t.option = U32(a0 + 32);
        // (A number that was given back is used again only when there is no other left.)
        const auto unused = threads_.size() < MOST ? threads_.end() : std::find_if(threads_.begin() + 1, threads_.end(), [](const Thread& x) { return !x.status; });
        v = -1;
        if (threads_.size() < MOST)
            v = (int32_t)threads_.size(), threads_.push_back(t);
        else if (unused != threads_.end())
            v = (int32_t)(unused - threads_.begin()), *unused = t;
        break;
    }
    case 33: // DeleteThread
        v = thread_ok && threads_[a0].status == DORMANT ? (int32_t)a0 : -1;
        if (v > 0)
            threads_[a0].status = 0;
        break;
    case 34:
        v = StartThread(a0, a1);
        break;
    case 35: case 36: // ExitThread, ExitDeleteThread
    {
        const uint32_t id = current_;
        EndThread(id);
        if (n == 36)
            threads_[id].status = 0;
        return Schedule();
    }
    case 37: case 38: // TerminateThread
        v = a0 == current_ ? -1 : EndThread(a0);
        break;
    case 41: case 42: // ChangeThreadPriority: gives the old one
        v = -1;
        if (other_ok && threads_[self_or].status != DORMANT && a1 < 128)
        {
            Thread& t = threads_[self_or];
            v = t.priority;
            t.priority = (int32_t)a1;
            if (t.status == READY)
            {
                std::erase(ready_[v], self_or);
                ready_[t.priority].push_back(self_or);
            }
        }
        break;
    case 43: case 44: // RotateThreadReadyQueue
        v = (int32_t)a0;
        if (current_ && threads_[current_].priority == (int32_t)a0 && !ready_[(int32_t)a0].empty())
        {
            const uint32_t old = current_;
            Set32(s_, 2, a0);
            Leave(READY);
            ready_[(int32_t)a0].push_back(old);
            return Schedule();
        }
        break;
    case 45: case 46: // ReleaseWaitThread
        v = -1;
        if (thread_ok && a0 != current_ && (threads_[a0].status & WAIT))
        {
            if (threads_[a0].wait_type == 2)
                std::erase(semas_[threads_[a0].wait_id].waiting, a0);
            threads_[a0].context.r[2].d[0] = ~0ull;
            MakeReady(a0);
            v = (int32_t)a0;
        }
        break;
    case 47:
        v = (int32_t)current_;
        break;
    case 48: case 49: // ReferThreadStatus
        v = -1;
        if (other_ok)
        {
            const Thread& t = threads_[self_or];
            v = (int32_t)t.status;
            const uint32_t words[] = {t.status, t.func, t.stack, t.stack_size, t.gp, (uint32_t)t.initial_priority,
                                      (uint32_t)t.priority, t.attr, t.option, t.wait_type, t.wait_id, (uint32_t)t.wakeups};
            for (uint32_t k = 0; a1 && k < 12; k++)
                Put32(a1 + k * 4, words[k]);
        }
        break;
    case 50: // SleepThread
        v = (int32_t)current_;
        if (threads_[current_].wakeups > 0)
        {
            threads_[current_].wakeups--;
            break;
        }
        Set32(s_, 2, current_);
        threads_[current_].wait_type = 1;
        Leave(WAIT);
        return Schedule();
    case 51: case 52:
        v = n == 51 && a0 == current_ ? -1 : Wakeup(a0);
        break;
    case 53: case 54: // CancelWakeupThread
        v = -1;
        if (other_ok && threads_[self_or].status != DORMANT)
            v = threads_[self_or].wakeups, threads_[self_or].wakeups = 0;
        break;
    case 55: case 56: // SuspendThread
        v = -1;
        if (thread_ok && a0 == current_)
        {
            // The console only notes it: the thread runs on, called "suspended", until it next waits
            // (ps2autotests kernel/ee/thread/suspend).
            threads_[a0].status = SUSPEND;
            v = (int32_t)a0;
            break;
        }
        if (thread_ok && !(threads_[a0].status & (DORMANT | SUSPEND)))
        {
            Thread& t = threads_[a0];
            if (t.status == READY)
                std::erase(ready_[t.priority], a0), t.status = SUSPEND;
            else
                t.status |= SUSPEND;
            v = (int32_t)a0;
        }
        break;
    case 57: case 58: // ResumeThread
        v = -1;
        if (thread_ok && (threads_[a0].status & SUSPEND))
        {
            if ((threads_[a0].status &= ~(uint32_t)SUSPEND) == 0)
                MakeReady(a0);
            v = (int32_t)a0;
        }
        break;
    case 60: // SetupThread(gp, stack, size, args, root): gives the stack pointer to use
    {
        const uint32_t stack = a1 == ~0u ? RAM_SIZE - a2 : a1;
        Thread& t = threads_[current_];
        t.gp = a0, t.stack = stack, t.stack_size = a2;
        // The arguments: how many, 16 places for where they are, then their texts (256 bytes).
        const uint32_t count = name.empty() || name.size() > 255 ? 0 : 1, text = Arg(3) + 17 * 4;
        for (uint32_t k = 0; k < 17; k++)
            Put32(Arg(3) + k * 4, k == 0 ? count : k == 1 && count ? text : 0);
        for (uint32_t k = 0; count && k <= name.size(); k++)
            ee::Store<uint8_t>(s_, text + k, k < name.size() ? (uint8_t)name[k] : 0);
        v = (int32_t)(stack + a2 - 0x2A0);
        break;
    }
    case 61: // SetupHeap(start, size)
        heap_end_ = a1 == ~0u ? threads_[current_].stack : a0 + a1;
        v = (int32_t)heap_end_;
        break;
    case 62:
        v = (int32_t)heap_end_;
        break;
    case 64: // CreateSema
    {
        const Semaphore s{(int32_t)U32(a0 + 8), (int32_t)U32(a0 + 4), (int32_t)U32(a0 + 8), U32(a0 + 16), U32(a0 + 20), {}};
        const auto unused = semas_.size() < MOST ? semas_.end() : std::find_if(semas_.begin(), semas_.end(), [](const Semaphore& x) { return x.max < 0; });
        v = -1;
        if (semas_.size() < MOST)
            v = (int32_t)semas_.size(), semas_.push_back(s);
        else if (unused != semas_.end())
            v = (int32_t)(unused - semas_.begin()), *unused = s;
        break;
    }
    case 65: case 73: // DeleteSema: who waits is let go with an error
        v = -1;
        if (sema_ok)
        {
            for (uint32_t t : std::exchange(semas_[a0].waiting, {}))
            {
                threads_[t].context.r[2].d[0] = ~0ull;
                MakeReady(t);
            }
            semas_[a0].max = -1;
            v = (int32_t)a0;
        }
        break;
    case 66: case 67:
        v = sema_ok ? (int32_t)a0 : -1;
        if (sema_ok)
            Signal(a0);
        break;
    case 68: // WaitSema
        v = sema_ok ? (int32_t)a0 : -1;
        if (!sema_ok)
            break;
        if (semas_[a0].count > 0)
        {
            semas_[a0].count--;
            break;
        }
        semas_[a0].waiting.push_back(current_);
        threads_[current_].wait_type = 2;
        threads_[current_].wait_id = a0;
        Leave(WAIT);
        return Schedule();
    case 69: case 70: // PollSema
        v = sema_ok && semas_[a0].count > 0 ? (int32_t)a0 : -1;
        if (v >= 0)
            semas_[a0].count--;
        break;
    case 71: case 72: // ReferSemaStatus
        v = sema_ok ? (int32_t)a0 : -1;
        if (sema_ok)
        {
            const Semaphore& q = semas_[a0];
            const uint32_t words[] = {(uint32_t)q.count, (uint32_t)q.max, (uint32_t)q.init, (uint32_t)q.waiting.size(), q.attr, q.option};
            for (uint32_t k = 0; k < 6; k++)
                Put32(a1 + k * 4, words[k]);
        }
        break;
    case 2: // the screen's mode (interlaced, television's norm, whole or half pictures); the pulses' own registers aren't here
        Put32(0xB2000020, (a0 & 1) | (a2 & 1) << 1);
        break;
    case 104: case 107: case 120: // cache, SifStopDma, SifSetDChain (the wire is always ready)
    case 13: case 14: case 15: // handlers for errors of the memory management and the like: they don't happen here
    case 96: case 97: case 98: case 102: case 106: // the caches: there are none
    case 125: case 126: // kinds of console: the ordinary one
    case 130: // the memory management's table as it is at the start
        break;
    case 99: case 103: // GetCop0
        v = (int32_t)s_.cop0[a0 & 31];
        break;
    case 115: // SetVSyncFlag
        vsync_flag_[0] = a0, vsync_flag_[1] = a1;
        break;
    case 110: case 111: // (Set|Get)OsdConfigParam2(buffer, size, offset): more of the console's settings; none are set
        for (uint32_t k = 0; k < sizeof settings2_ && k < a1 && a2 < sizeof settings2_ - k; k++)
            if (n == 110)
                settings2_[a2 + k] = ee::Load<uint8_t>(s_, a0 + k);
            else
                ee::Store<uint8_t>(s_, a0 + k, settings2_[a2 + k]);
        break;
    case 124: // Deci2Call: a line to a developer's PC. Nobody is there; 16 prints a text
        v = -1;
        if (a0 == 16)
        {
            uint32_t at = U32(a1);
            for (uint8_t c; output.size() < 1u << 20 && (c = ee::Load<uint8_t>(s_, at)) != 0; at++)
                io.print(std::string_view((const char*)&c, 1));
            v = 0;
        }
        break;
    case 112: // GsGetIMR
        v = (int32_t)hw_.imr;
        break;
    case 113: // GsPutIMR
        v = (int32_t)hw_.imr;
        Put32(0xB2001010, a0);
        break;
    case 100: // FlushCache(2: forget the instructions): a program that changed its own code calls it, and
              // it has to, or the console would go on with the old ones. So compiled code looks again here.
        if (a0 == 2 && s_.code)
            std::memset(s_.code_ok, 0, s_.code->funcs);
        new_code_ += a0 == 2;
        break;
    case 74: // SetOsdConfigParam: language, clock and screen settings, one word
        settings_ = U32(a0);
        break;
    case 75: // GetOsdConfigParam
        Put32(a0, settings_);
        break;
    case 116: // SetSyscall
        Put32(SYSCALL_TABLE + (a0 & 0xFF) * 4, a1);
        break;
    case 118: // SifDmaStat: always finished
        v = -1;
        break;
    case 119:
        v = a1 <= MOST_SENT; // (0: no room for so many)
        if (v)
            SifTransfer(a0, a1);
        break;
    case 121: // SifSetReg
        if (sif_regs_.size() < MOST || sif_regs_.contains(a0))
            sif_regs_[a0] = a1;
        break;
    case 122: // SifGetReg: 2 the I/O side's command buffer, 4 its status ("commands ready, started up")
    {
        const auto r = sif_regs_.find(a0); // (asking for one doesn't make it)
        v = (int32_t)(a0 == 2 ? iop::Side::PACKETS : a0 == 4 ? 0x60000 : r == sif_regs_.end() ? 0 : r->second);
        break;
    }
    case 127:
        v = (int32_t)RAM_SIZE;
        break;
    default:
        return Fail("unknown system call " + std::to_string(number));
    }
    Set32(s_, 2, (uint32_t)v);
    Schedule();
}

// --- interrupts of the hardware ---
void System::CallHandlers(bool dma, uint32_t cause)
{
    const std::vector<Handler> all = handlers_; // (a handler may take itself off the list)
    for (const Handler& h : all)
        if (!done_ && !h.off && h.dma == dma && h.cause == cause && (int32_t)CallGuest(h.func, cause, h.arg) < 0)
            break;
}
int64_t System::NextAlarm() const
{
    int64_t due = INT64_MAX;
    for (const Alarm& a : alarms_)
        due = std::min(due, a.due);
    return due;
}
bool System::Answer()
{
    if (in_interrupt_)
        return false;
    const int cause = hw::PendingInterrupt(hw_), channel = hw::PendingTransfer(hw_);
    if (cause < 0 && channel < 0)
    {
        if (alarms_.empty())
            return false;
        const auto a = std::min_element(alarms_.begin(), alarms_.end(), [](const Alarm& x, const Alarm& y) { return x.due < y.due; });
        if (a == alarms_.end() || a->due > s_.cycles)
            return false;
        const Alarm now = *a;
        alarms_.erase(a);
        const ee::Reg gp = s_.r[28];
        InInterrupt(true);
        Set32(s_, 28, now.gp);
        CallGuest(now.func, now.id, now.lines, now.arg);
        s_.r[28] = gp;
        InInterrupt(false);
        if (current_)
            threads_[current_].status = RUN;
        Schedule();
        return true;
    }
    // The console's kernel clears the bit, then calls everybody who asked for it.
    InInterrupt(true);
    if (cause >= 0)
        hw_.seen_at = 0, hw_.i_stat &= ~(1u << cause), CallHandlers(false, (uint32_t)cause);
    else
        hw_.seen_at = 0, hw_.d_stat &= ~(1u << channel), CallHandlers(true, (uint32_t)channel);
    InInterrupt(false);
    if (current_)
        threads_[current_].status = RUN;
    Schedule();
    return true;
}

// --- the I/O processor's side (runtime/ps2/iop.h) ---
void System::HalfPictures()
{
    for (; pictures_ < hw_.pictures; pictures_++)
    {
        io.HalfPicture();
        const uint32_t to[2] = {std::exchange(vsync_flag_[0], 0), std::exchange(vsync_flag_[1], 0)};
        if (to[0])
            Put32(to[0], 1);
        if (to[1])
            Put32(to[1], U32(0xB2001000));
    }
}
void System::SifTransfer(uint32_t list, uint32_t count)
{
    for (uint32_t k = 0; k < count; k++)
    {
        const uint32_t src = U32(list + k * 16), size = U32(list + k * 16 + 8);
        const uint8_t* from = Place(src, size);
        if (!from || !io.Receive(U32(list + k * 16 + 4), from, size, U32(list + k * 16 + 12) & 4))
            return Fail("a transfer to the I/O processor leaves memory");
        if (io.flooded)
            return Fail("it calls the I/O processor without end and never takes an answer");
    }
}
void System::Interrupts()
{
    if (in_interrupt_)
        return;
    const auto h = std::find_if(handlers_.begin(), handlers_.end(), [](const Handler& x) { return x.dma && x.cause == 5; });
    if (h == handlers_.end() || !io.main_packets)
    {
        if (!current_)
            Fail("the I/O side answered, but the program doesn't listen");
        return;
    }
    const Handler handler = *h;
    InInterrupt(true);
    while (!io.to_main.empty() && !done_)
    {
        const std::vector<uint32_t> packet = io.to_main.front();
        io.to_main.pop_front();
        for (uint32_t k = 0; k < packet.size(); k++)
            Put32(io.main_packets + k * 4, packet[k]);
        CallGuest(handler.func, 5, handler.arg);
    }
    InInterrupt(false);
    if (current_)
        threads_[current_].status = RUN; // (a thread that had suspended itself is an ordinary one again)
    Schedule();
}
} // namespace ps2
