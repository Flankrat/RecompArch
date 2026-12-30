// SPDX-License-Identifier: GPL-3.0-or-later
#include "vita_kernel.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>
#include <utility>

#include "vita_guard.h"
#include "vita_system.h"

namespace vita
{
namespace
{
constexpr uint32_t kTlsSize = 0x1000;
constexpr uint32_t kStacks = 0x70000000, kStacksEnd = 0x81000000;       // threads' stacks and their own words
constexpr uint32_t kMainStack = 0x40000;                                // 256 KB, as a program gets that asks for nothing
constexpr uint32_t kAttrPriority = 0x2000, kAttrRecursive = 2;          // SCE_KERNEL_ATTR_TH_PRIO, SCE_KERNEL_MUTEX_ATTR_RECURSIVE

struct Stopped {};      // thrown out of compiled code by Undefined. It has nothing to clean up: no guest state is in host frames

std::string Hex(uint32_t v)
{
    char t[16];
    std::snprintf(t, sizeof t, "%08x", v);
    return t;
}
}   // namespace

VitaKernel::VitaKernel(const VitaGame& game, const ArmModule& code) : m_game(game), m_system(std::make_unique<System>())
{
    Vita_Prepare(m_code);
    m_code.Add(code);
    m_cpu.code = &m_code;
    m_cpu.host = this;
    m_cpu.memory = memory.Base();
    for (size_t i = 0; i < game.importCount; i++) m_functions.push_back(FindFunction(game.imports[i].name));
    m_told.resize(game.importCount);
    for (size_t i = 0; i < game.importCount; i++) m_callbacksToo.push_back(std::string_view(game.imports[i].name).ends_with("CB") || std::string_view(game.imports[i].name) == "sceKernelCheckCallback");
}
VitaKernel::~VitaKernel() = default;

bool VitaKernel::Load(const std::string& folder)
{
    for (size_t i = 0; i < m_game.segmentCount; i++)
    {
        const VitaSegment& s = m_game.segments[i];
        // (two segments may share a page)
        const uint32_t from = memory.Has(s.address, 1) ? (s.address + VitaMemory::kPage) & ~(VitaMemory::kPage - 1) : s.address;
        if (s.address + s.size > from && !memory.Give(from, s.address + s.size - from)) return Fail(End::NoMemory, "no memory for the program"), false;
        if (s.bytes)
        {
            std::memcpy(memory.Base() + s.address, s.bytes, std::min(s.stored, s.size));
            continue;
        }
        FILE* f = std::fopen((folder + "/" + s.file).c_str(), "rb");
        if (!f) return Fail(End::NoMemory, std::string("can't open ") + s.file), false;
        const size_t got = std::fread(memory.Base() + s.address, 1, s.size, f);
        std::fclose(f);
        (void)got;          // (the rest of a segment is zero)
    }
    const int id = m_game.startCount ? NewThread("main", m_game.starts[0], 160, kMainStack, 7) : 0;
    Thread* t = FindThread(id);
    if (id <= 0 || !t) return Fail(End::NoMemory, "no memory for the first thread"), false;
    t->starts.assign(m_game.starts + 1, m_game.starts + m_game.startCount);
    StartThread(*t, 0, 0);
    t->readyAt = 0;
    return true;
}

// ---- who runs ----
VitaKernel::Thread* VitaKernel::Pick(int core, uint64_t* start) const
{
    // The moment this core can go on with anybody, and then the most urgent of those who can start by then
    const uint64_t clock = m_cores[core].clock;
    uint64_t first = kNever;
    for (const auto& [id, t] : m_threads)
        if ((t->state == Thread::Ready || t->state == Thread::Waiting) && t->readyAt != kNever && t->cores >> core & 1) first = std::min(first, std::max(clock, t->readyAt));
    Thread* best = nullptr;
    if (first != kNever)
        for (const auto& [id, t] : m_threads)
            if ((t->state == Thread::Ready || t->state == Thread::Waiting) && t->readyAt <= first && t->cores >> core & 1 &&
                (!best || t->priority < best->priority || (t->priority == best->priority && t->order < best->order)))
                best = t.get();
    *start = first;
    return best;
}
VitaKernel::Thread* VitaKernel::MoreUrgent(int core) const
{
    uint64_t start;
    Thread* t = Pick(core, &start);
    return t && start <= m_cores[core].clock && t->priority < m_cores[core].thread->priority ? t : nullptr;
}
uint64_t VitaKernel::NextInterest(int core) const
{
    // When somebody more urgent than the running thread wants this core
    uint64_t at = kNever;
    for (const auto& [id, t] : m_threads)
        if ((t->state == Thread::Ready || t->state == Thread::Waiting) && t->cores >> core & 1 && t->priority < m_cores[core].thread->priority) at = std::min(at, t->readyAt);
    return at;
}
void VitaKernel::PutAside(Core& core, bool toFront)
{
    Thread& t = *core.thread;
    t.state = Thread::Ready;
    t.readyAt = core.clock;
    t.order = toFront ? --m_front : ++m_order;
    t.core = -1;
    core.thread = nullptr;
}
void VitaKernel::MakeReady(Thread& t, uint64_t at)
{
    t.state = Thread::Ready;
    t.readyAt = at;
    t.order = ++m_order;
}

VitaKernel::End VitaKernel::Run()
{
    while (!m_ended)
    {
        int next = -1;
        uint64_t begin = kNever;
        for (int k = 0; k < kCores; k++)
        {
            uint64_t start = m_cores[k].clock;
            if (!m_cores[k].thread && !Pick(k, &start)) continue;
            if (start < begin) begin = start, next = k;
        }
        if (m_alarmAt != kNever && m_alarmAt <= begin)
        {
            const uint64_t at = std::exchange(m_alarmAt, kNever);
            if (!PaceTo(at)) break;
            m_core = kCores, m_cores[kCores].clock = at;        // (whoever is woken now is woken at that moment)
            std::exchange(m_alarm, nullptr)();
            continue;
        }
        if (next < 0)
        {
            // (with a player before the screen that is no end: the last picture stays until he stops the program)
            if (m_system->pace)
            {
                if (!std::exchange(m_asleep, true)) m_system->Say("[vita] every thread waits for another one\n");
                if (PaceTo(m_nextBeat)) continue;
                break;
            }
            Fail(End::Deadlock, "every thread waits for another one");
            break;
        }
        if (!PaceTo(begin)) break;
        Dispatch(next, begin);
        if (m_after) std::exchange(m_after, nullptr)();
    }
    return m_end;
}

// The cores' clocks count what the program did. Whoever wants it to run as fast as the console does lets time pass in `pace`
bool VitaKernel::PaceTo(uint64_t clock)
{
    for (; m_system->pace && m_nextBeat <= clock; m_nextBeat += kBeat)
        if (!m_system->pace(m_nextBeat))
        {
            m_ended = true;
            m_end = End::HostStop;
            return false;
        }
    return true;
}

void VitaKernel::Dispatch(int number, uint64_t start)
{
    Core& core = m_cores[number];
    m_core = number;
    core.clock = start;
    if (core.thread && MoreUrgent(number)) PutAside(core, true);
    if (!core.thread)
    {
        Thread* t = Pick(number, &start);
        if (t->state == Thread::Waiting)            // nobody woke it in time
        {
            Object* const o = t->wait->object;
            if (o && (o->kind == Object::Condition || o->kind == Object::LightCondition)) return TakeLockBack(*t->wait, t->wait->late);    // (it can't go on without it)
            const std::unique_ptr<Wish> w = std::move(t->wait);
            t->registers.r[0] = w->late;
            Stop(*w);
            if (o && o->kind == Object::EventFlag && w->answer) memory.Write(w->answer, o->bits);
            if (o) Serve(*o);                       // it was in the way of those behind it, perhaps
            if (w->then) w->then();
            if (m_ended) return;                    // (the host may end the program when it is asked for a touch)
        }
        t->state = Thread::Running;
        t->core = number;
        core.thread = t;
        m_switches++;
        for (const uint64_t v : {(uint64_t)t->id, (uint64_t)number, core.clock}) m_hash = (m_hash ^ v) * 0x100000001B3ull;
    }
    m_current = core.thread;
    static_cast<ArmCtx&>(m_cpu) = m_current->registers;
    m_cpu.code = &m_code;
    m_cpu.threadLocal = m_current->tls;
    m_cpu.CancelExclusive();
    m_cpu.leave = 0;
    m_cpu.givenAway = 0;
    m_given = m_cpu.ticks = (int32_t)std::clamp<uint64_t>(NextInterest(number) - core.clock, 1, kSlice);
    bool arrived = false;
    try
    {
        if (!m_system->pace) arrived = Vita_Run(m_cpu, kThreadEnd);         // (a test wants to see the fault itself)
        else if (!RunGuarded(m_cpu, kThreadEnd, arrived))
        {
            arm::vfp::LeaveHostFpu();
            return Fail(End::Undefined, "it used memory it doesn't have, at " + Hex(GuardedAddress()) + " (thread " + m_current->name + ")");
        }
    }
    catch (const Stopped&)
    {
        GuardOver();
        arm::vfp::LeaveHostFpu();       // (thrown from a system call, it has set the program's rounding again on its way)
        return;
    }
    PayTime();
    if (m_ended || !m_current) return;      // (null: the thread has ended and is forgotten)
    Thread& t = *m_current;
    if (!arrived && !m_cpu.leave) return m_missed = m_cpu.r[15], Fail(End::NoCode, "no code at " + Hex(m_cpu.r[15]) + " (thread " + t.name + ")");
    if (arrived && core.thread == &t && t.pause) return CallbackDone(t);
    if (arrived && core.thread == &t)
    {
        if (t.starts.empty()) return ExitThread((int)m_cpu.r[0], false);
        m_cpu.r[15] = t.starts.front();         // a library has started: the next one, and at last the program
        m_cpu.r[14] = kThreadEnd;
        m_cpu.r[0] = m_cpu.r[1] = 0;
        t.starts.erase(t.starts.begin());
    }
    if (t.state != Thread::Dormant)
    {
        t.registers = m_cpu;        // (r0 of a thread that waits: whoever wakes it sets it)
        t.registers.leave = 0;
    }
    if (std::exchange(m_interrupt, false) && t.state != Thread::Dormant) Interrupt(t);
    if (std::exchange(m_moves, false) && core.thread == &t) PutAside(core, true);
}

void VitaKernel::PayTime()
{
    // (what a thread gave away with YIELD hasn't passed)
    const int64_t took = (int64_t)m_given - m_cpu.ticks - m_cpu.givenAway;
    if (took > 0) m_cores[m_core].clock += (uint64_t)took;
    m_given = m_cpu.ticks;
    m_cpu.givenAway = 0;
}
void VitaKernel::TimeUp(VitaCpu& cpu)
{
    PayTime();
    // Alone in the world: on it goes, no need to leave all functions and come back
    const bool alone = std::none_of(m_threads.begin(), m_threads.end(), [&](const auto& p) { return p.second.get() != m_current && ((p.second->state != Thread::Dormant && p.second->readyAt != kNever) || p.second->state == Thread::Running); });
    if (alone && m_cores[m_core].clock < m_alarmAt && !(m_system->pace && m_cores[m_core].clock >= m_nextBeat)) m_given = cpu.ticks = (int32_t)kSlice;
    else cpu.leave = 1;
}
void VitaKernel::Undefined(VitaCpu&, uint32_t instruction, uint32_t address)
{
    Fail(End::Undefined, "an instruction the processor refuses, " + Hex(instruction) + " at " + Hex(address) + " (thread " + m_current->name + ")");
    throw Stopped{};
}
void VitaKernel::SystemFunction(VitaCpu& cpu, uint32_t number)
{
    const GuardPause ours;
    // A call takes the console time, too. Without this a program that asks for the buttons over and over until one is pressed would have to be
    // played at many more calls a second than the console manages. (Our own guess of a microsecond; only where somebody plays)
    if (m_system->pace) cpu.ticks -= (int32_t)kCyclesPerUs;
    PayTime();
    const size_t n = number - m_game.imports[0].number;
    if (!m_game.importCount || n >= m_functions.size()) return Undefined(cpu, number, cpu.r[15]);
    Thread* const before = m_current;
    uint32_t result = kErrorGeneral;
    if (m_functions[n]) result = m_functions[n](*this, cpu);
    else if (!m_told[n])
    {
        m_told[n] = true;
        const VitaImport& i = m_game.imports[n];
        m_system->Say("[vita] not there yet: " + (*i.name ? std::string(i.name) : i.library + std::string(" ") + Hex(i.nid)) + "\n");
        if (m_system->lacking) m_system->lacking();
    }
    // Still running: that is the answer. If it waits, whoever wakes it answers (Wake sets r0 in its registers, which
    // Dispatch has put away by then: nobody else runs before that)
    if (m_cores[m_core].thread == before) cpu.r[0] = result;
    if (m_callbacksToo[n] && m_current == before && before && !before->pause)
    {
        if (before->wait) before->wait->callbacks = true;
        if (AnyCallback(*before)) m_interrupt = true, cpu.leave = 1;
    }
    if (m_ended || m_cores[m_core].thread != before || MoreUrgent(m_core)) cpu.leave = 1;
    else if (NextInterest(m_core) < m_cores[m_core].clock + (uint64_t)std::max(cpu.ticks, 0))
        m_given = cpu.ticks = (int32_t)std::max<uint64_t>(NextInterest(m_core) - m_cores[m_core].clock, 1);
}
void VitaKernel::Fail(End end, const std::string& why)
{
    m_ended = true;
    m_end = end;
    m_problem = why;
}

// ---- threads ----
uint64_t VitaKernel::Now() const { return m_cores[m_core].clock / kCyclesPerUs; }
VitaKernel::Thread* VitaKernel::FindThread(int id)
{
    if (!id) return m_current;
    const auto it = m_threads.find(id);
    return it == m_threads.end() ? nullptr : it->second.get();
}
int VitaKernel::NewThread(const std::string& name, uint32_t entry, int priority, uint32_t stackSize, uint32_t cores)
{
    if (!priority && m_current) priority = m_current->priority;             // (0: as urgent as who makes it; SDL's threads count on that, src/thread/vita/SDL_systhread.c)
    if (priority >> 28 == 1) priority = 160 + (priority - 0x10000100);      // SCE_KERNEL_DEFAULT_PRIORITY_USER and what is counted from it
    if (priority < 64 || priority > 191) return (int)kErrorIllegalPriority;
    if (stackSize < 0x1000 || stackSize > 0x2000000) return (int)0x80028024;   // ILLEGAL_STACK_SIZE
    stackSize = (stackSize + VitaMemory::kPage - 1) & ~(VitaMemory::kPage - 1);
    // One page in front stays empty, so that a stack that grows too far hits nothing
    const uint32_t at = memory.Find(kStacks, kStacksEnd, stackSize + kTlsSize + VitaMemory::kPage, VitaMemory::kPage);
    if (!at || !memory.Bar(at)) return (int)kErrorNoMemory;
    if (!memory.Give(at + VitaMemory::kPage, stackSize + kTlsSize)) return memory.Take(at, VitaMemory::kPage), (int)kErrorNoMemory;
    auto t = std::make_unique<Thread>();
    t->id = m_nextId;
    m_nextId += 2;
    t->name = name;
    t->entry = entry;
    t->priority = t->firstPriority = priority;
    t->stack = at + VitaMemory::kPage;
    t->stackSize = stackSize;
    t->tls = t->stack + stackSize;
    t->cores = cores & 7 ? cores & 7 : 7;
    const int id = t->id;
    m_threads[id] = std::move(t);
    return id;
}
uint32_t VitaKernel::StartThread(Thread& t, uint32_t size, uint32_t argument)
{
    if (t.state != Thread::Dormant) return kErrorNotDormant;
    if (size > t.stackSize / 2) return kErrorIllegalSize;
    uint32_t top = t.stack + t.stackSize;
    std::memset(memory.Base() + t.tls, 0, kTlsSize);
    t.registers = ArmCtx{};
    if (size && argument)       // the thread gets a copy, at the top of its stack
    {
        const void* from = memory.At(argument, size);
        if (!from) return kErrorIllegalAddress;
        top = (top - size) & ~7u;
        std::memcpy(memory.Base() + top, from, size);
        t.registers.r[1] = top;
        t.registers.r[0] = size;
    }
    t.registers.r[13] = top;
    t.registers.r[14] = kThreadEnd;
    t.registers.r[15] = t.entry;
    t.priority = t.firstPriority;
    t.exitStatus = 0;
    MakeReady(t, m_cores[m_core].clock + kWakeDelay);
    return 0;
}
uint32_t VitaKernel::DeleteThread(Thread& t)
{
    if (t.state != Thread::Dormant) return kErrorNotDormant;
    memory.Take(t.stack - VitaMemory::kPage, VitaMemory::kPage);
    memory.Take(t.stack, t.stackSize + kTlsSize);
    if (const auto it = m_ends.find(&t); it != m_ends.end())
    {
        const int id = it->second->id;
        m_ends.erase(it);
        m_objects.erase(id);
    }
    std::erase_if(m_callbacks, [&](const auto& p) { return p.second.thread == t.id; });
    m_threads.erase(t.id);
    return 0;
}
void VitaKernel::Finish(Thread& t, int status)
{
    t.exitStatus = status;
    t.state = Thread::Dormant;
    t.readyAt = kNever;
    t.core = -1;
    if (const std::unique_ptr<Pause> p = std::move(t.pause); p && p->wait)      // it ended in a callback, and what it waited for goes on without it
        if (Object* const o = p->wait->object)
        {
            Stop(*p->wait);
            Serve(*o);
        }
    if (const auto it = m_ends.find(&t); it != m_ends.end())
        while (!it->second->waiting.empty())
        {
            Wish& w = *it->second->waiting.front();
            if (w.answer) memory.Write<int>(w.answer, status);
            Wake(w, 0);
        }
}
void VitaKernel::ExitThread(int status, bool forget)
{
    Thread& t = *m_current;
    m_cores[m_core].thread = nullptr;
    Finish(t, status);
    m_cpu.leave = 1;
    if (!forget) m_after = t.ended;
    if (forget) DeleteThread(t), m_current = nullptr;
    // The process goes on when its first thread ends, as long as others are there; without any it is over
    if (std::none_of(m_threads.begin(), m_threads.end(), [](const auto& p) { return p.second->state != Thread::Dormant; })) ExitProcess(status);
}
void VitaKernel::ExitProcess(int code)
{
    m_exitCode = code;
    m_ended = true;
    m_end = End::Exited;
    m_cpu.leave = 1;
}
uint32_t VitaKernel::SetPriority(Thread& t, int priority)
{
    if (!priority) priority = t.firstPriority;
    if (priority >> 28 == 1) priority = 160 + (priority - 0x10000100);
    if (priority < 64 || priority > 191) return kErrorIllegalPriority;
    t.priority = priority;
    for (const Wish* w : {t.wait.get(), t.pause ? t.pause->wait.get() : nullptr})
        if (w && w->object && w->object->byPriority) Serve(*w->object);         // somebody else may be first now
    if (t.state == Thread::Running && t.core == m_core && MoreUrgent(m_core)) m_cpu.leave = 1;
    return 0;
}

void VitaKernel::SetCores(Thread& t, uint32_t cores)
{
    t.cores = cores;
    if (t.state != Thread::Running || cores >> t.core & 1) return;
    if (t.core == m_core) m_cpu.leave = 1, m_moves = true;      // (Dispatch puts it aside when its registers have been put away)
    else PutAside(m_cores[t.core], true);
}

// ---- waiting ----
uint32_t VitaKernel::Wait(Object* o, int asks, uint32_t timeout, uint32_t late)
{
    if (timeout && !memory.Has(timeout, 4)) return kErrorIllegalAddress;
    Thread& t = *m_current;
    t.wait = std::make_unique<Wish>();
    Wish& w = *t.wait;
    w.thread = &t;
    w.object = o;
    w.asks = asks;
    w.late = late;
    w.timeLeft = timeout;
    w.since = m_cores[m_core].clock;
    w.until = timeout ? w.since + (uint64_t)memory.Read<uint32_t>(timeout) * kCyclesPerUs : kNever;
    t.state = Thread::Waiting;
    t.readyAt = w.until;
    t.order = ++m_order;
    t.core = -1;
    if (o) o->waiting.push_back(&w);
    m_cores[m_core].thread = nullptr;
    return 0;
}
void VitaKernel::Stop(Wish& w)
{
    // (another core's clock may be behind the thread's: its time doesn't go back)
    w.since = std::max(w.since, m_cores[m_core].clock);
    if (w.object) std::erase(w.object->waiting, &w);
    w.object = nullptr;
    if (w.timeLeft && w.until != kNever) memory.Write<uint32_t>(w.timeLeft, w.until > w.since ? (uint32_t)((w.until - w.since) / kCyclesPerUs) : 0);
    w.timeLeft = 0;
}
void VitaKernel::Wake(Wish& w, uint32_t result)
{
    Thread& t = *w.thread;
    Stop(w);
    if (t.wait.get() != &w)                 // a callback of its runs: afterwards
    {
        w.result = result;
        w.over = true;
        return;
    }
    const uint64_t at = w.since + kWakeDelay;
    t.wait.reset();
    t.registers.r[0] = result;
    MakeReady(t, at);
}
uint32_t VitaKernel::WaitUntil(Object& moment, std::function<bool()> ready)
{
    return WaitFor(moment, [ready = std::move(ready)](uint32_t&) { return ready(); });
}
uint32_t VitaKernel::WaitFor(Object& moment, std::function<bool(uint32_t& result)> ready)
{
    uint32_t result = 0;
    if (ready(result)) return result;
    if (const uint32_t refused = Wait(&moment, 0, 0, 0)) return refused;
    m_current->wait->ready = std::move(ready);
    return 0;
}
void VitaKernel::Look(Object& moment)
{
    const std::vector<Wish*> all(moment.waiting.begin(), moment.waiting.end());
    for (Wish* w : all)
        if (uint32_t result = 0; w->ready(result)) Wake(*w, result);
}
void VitaKernel::Delay(uint64_t us) { SleepUntil(m_cores[m_core].clock + us * kCyclesPerUs); }
void VitaKernel::SleepUntil(uint64_t cycles, uint32_t result, std::function<void()> then)
{
    Wait(nullptr, 0, 0, result);
    Wish& w = *m_current->wait;
    w.until = m_current->readyAt = std::max(cycles, m_cores[m_core].clock + 1);
    w.then = std::move(then);
}

VitaKernel::Object& VitaKernel::NewObject(Object::Kind kind, const std::string& name, uint32_t attributes)
{
    auto o = std::make_unique<Object>();
    o->kind = kind;
    o->id = m_nextId;
    m_nextId += 2;
    o->name = name;
    o->byPriority = attributes & kAttrPriority;
    o->recursive = attributes & kAttrRecursive;
    o->attributes = attributes;
    Object& out = *o;
    m_objects[out.id] = std::move(o);
    return out;
}
VitaKernel::Object* VitaKernel::FindObject(int id, Object::Kind kind)
{
    const auto it = m_objects.find(id);
    return it != m_objects.end() && it->second->kind == kind ? it->second.get() : nullptr;
}
uint32_t VitaKernel::DeleteObject(Object& o)
{
    const bool light = o.kind == Object::LightCondition;
    while (!o.waiting.empty())
        if (light || o.kind == Object::Condition) TakeLockBack(*o.waiting.front(), light ? kErrorCondition + 0x23 : kErrorCondition + 4);      // WAIT_DELETE_LW_COND, WAIT_DELETE_COND
        else Wake(*o.waiting.front(), kErrorWaitDelete);
    m_objects.erase(o.id);
    return 0;
}
void VitaKernel::Serve(Object& o)
{
    // Give what is free to those who wait, in their order. Whoever wants more than there is holds up the ones behind.
    // To be called whenever something became free or the queue changed
    if (o.kind == Object::Pipe) return ServePipe(o);
    if (o.kind != Object::Mutex && o.kind != Object::LightMutex && o.kind != Object::Semaphore) return;
    while (Wish* const w = First(o))
    {
        if (o.kind == Object::Semaphore)
        {
            if (o.count < w->asks) return;
            o.count -= w->asks;
        }
        else
        {
            if (o.owner) return;
            o.owner = w->thread->id;
            o.count = w->asks;
        }
        Wake(*w, w->result);
    }
}
VitaKernel::Wish* VitaKernel::First(const Object& o)
{
    if (o.waiting.empty()) return nullptr;
    // (who has part of its bytes through a pipe stays the first: another one's can't come between them)
    for (Wish* w : o.waiting)
        if (w->left != w->size) return w;
    if (!o.byPriority) return o.waiting.front();
    return *std::min_element(o.waiting.begin(), o.waiting.end(), [](const Wish* a, const Wish* b) { return a->thread->priority < b->thread->priority; });
}
uint32_t VitaKernel::Lock(Object& o, int count, uint32_t timeout, bool tryOnly)
{
    const uint32_t error = kErrorMutex + (o.kind == Object::LightMutex ? 0x40 : 0);
    if (count <= 0 || (count > 1 && !o.recursive)) return kErrorIllegalCount;
    if (o.owner == m_current->id)
    {
        if (!o.recursive) return error + 2;     // RECURSIVE
        if (count > INT_MAX - o.count) return error + 3;    // LOCK_OVF
        o.count += count;
        return 0;
    }
    if (!o.owner)
    {
        o.owner = m_current->id;
        o.count = count;
        return 0;
    }
    if (tryOnly) return error + 5;              // FAILED_TO_OWN
    return Wait(&o, count, timeout, kErrorWaitTimeout);
}
uint32_t VitaKernel::Unlock(Object& o, int count)
{
    const uint32_t error = kErrorMutex + (o.kind == Object::LightMutex ? 0x40 : 0);
    if (o.owner != m_current->id) return error + 6;     // NOT_OWNED
    if (count <= 0 || count > o.count) return error + 4;    // UNLOCK_UDF
    o.count -= count;
    if (o.count) return 0;
    o.owner = 0;
    Serve(o);
    return 0;
}
uint32_t VitaKernel::WaitSemaphore(Object& o, int count, uint32_t timeout, bool tryOnly)
{
    if (count <= 0 || count > o.most) return kErrorIllegalCount;
    // Those who wait come first: all of them, or by priority the ones who are as urgent
    const bool mine = std::none_of(o.waiting.begin(), o.waiting.end(), [&](const Wish* w) { return !o.byPriority || w->thread->priority <= m_current->priority; });
    if (o.count >= count && mine)
    {
        o.count -= count;
        return 0;
    }
    if (tryOnly) return kErrorSemaphoreZero;
    return Wait(&o, count, timeout, kErrorWaitTimeout);
}
uint32_t VitaKernel::Signal(Object& o, int count)
{
    if (count <= 0) return kErrorIllegalCount;
    if (count > o.most - o.count) return kErrorSemaphoreFull;
    o.count += count;
    Serve(o);
    return 0;
}
uint32_t VitaKernel::WaitThreadEnd(Thread& t, uint32_t status, uint32_t timeout)
{
    if (&t == m_current) return kErrorIllegalThread;
    if (t.state == Thread::Dormant)
    {
        if (status) memory.Write<int>(status, t.exitStatus);
        return 0;
    }
    Object*& end = m_ends[&t];
    if (!end) end = &NewObject(Object::ThreadEnd, t.name, 0);
    const uint32_t refused = Wait(end, 0, timeout, kErrorWaitTimeout);
    if (!refused) m_current->wait->answer = status;
    return refused;
}

// ---- event flags: 32 bits that threads wait for ----
namespace
{
constexpr uint32_t kAnyBit = 1, kClearAll = 2, kClearAsked = 4, kSeveralWait = 0x1000;      // SCE_EVENT_WAITOR, WAITCLEAR, WAITCLEAR_PAT, WAITMULTIPLE
// Are they there? Then the program is told what was there, and those it wants cleared are
bool TakeBits(const VitaMemory& memory, uint32_t& bits, uint32_t asked, uint32_t mode, uint32_t answer)
{
    if (mode & kAnyBit ? !(bits & asked) : (bits & asked) != asked) return false;
    if (answer) memory.Write(answer, bits);
    if (mode & kClearAll) bits = 0;
    else if (mode & kClearAsked) bits &= ~asked;
    return true;
}
}   // namespace
uint32_t VitaKernel::SetBits(Object& o, uint32_t bits)
{
    o.bits |= bits;
    // Everybody who waits is asked, in their order: one who wants other bits holds up nobody. Who clears bits takes them from those behind
    std::vector<Wish*> all(o.waiting.begin(), o.waiting.end());
    if (o.byPriority) std::stable_sort(all.begin(), all.end(), [](const Wish* a, const Wish* b) { return a->thread->priority < b->thread->priority; });
    for (Wish* w : all)
        if (TakeBits(memory, o.bits, (uint32_t)w->asks, w->mode, w->answer)) Wake(*w, 0);
    return 0;
}
uint32_t VitaKernel::WaitBits(Object& o, uint32_t bits, uint32_t mode, uint32_t answer, uint32_t timeout, bool tryOnly)
{
    if (!bits || mode & ~7u) return kErrorInvalidArgument;
    if (answer && !memory.Has(answer, 4)) return kErrorIllegalAddress;
    if (TakeBits(memory, o.bits, bits, mode, answer)) return 0;
    if (tryOnly)
    {
        if (answer) memory.Write(answer, o.bits);
        return kErrorEventFlagNo;
    }
    if (!o.waiting.empty() && !(o.attributes & kSeveralWait)) return kErrorEventFlagTaken;
    if (const uint32_t refused = Wait(&o, (int)bits, timeout, kErrorWaitTimeout)) return refused;
    m_current->wait->mode = mode;
    m_current->wait->answer = answer;
    return 0;
}

// ---- condition variables: a thread gives its mutex away and sleeps in one step, and has it again when it goes on, however that ended ----
uint32_t VitaKernel::WaitCondition(Object& o, uint32_t timeout)
{
    const bool light = o.kind == Object::LightCondition;
    Object* const lock = FindObject(o.lock, light ? Object::LightMutex : Object::Mutex);
    if (!lock) return light ? kErrorUnknownLightMutex : kErrorUnknownMutex;
    if (lock->owner != m_current->id) return kErrorMutex + (light ? 0x46 : 6);      // NOT_OWNED
    const int count = lock->count;
    if (const uint32_t refused = Wait(&o, count, timeout, kErrorWaitTimeout)) return refused;
    lock->owner = lock->count = 0;
    Serve(*lock);
    return 0;
}
uint32_t VitaKernel::SignalCondition(Object& o, bool all, int onlyThread)
{
    if (onlyThread)
    {
        const auto it = std::find_if(o.waiting.begin(), o.waiting.end(), [&](const Wish* w) { return w->thread->id == onlyThread; });
        if (it != o.waiting.end()) TakeLockBack(**it, 0);
        else if (!FindThread(onlyThread)) return kErrorUnknownThread;
        return 0;
    }
    while (Wish* const w = First(o))
    {
        TakeLockBack(*w, 0);
        if (!all) break;
    }
    return 0;
}
// From the condition variable's queue into its mutex's. The time it was ready to wait counts for the first only
void VitaKernel::TakeLockBack(Wish& w, uint32_t result)
{
    const bool light = w.object->kind == Object::LightCondition;
    Object* const lock = FindObject(w.object->lock, light ? Object::LightMutex : Object::Mutex);
    Stop(w);
    if (!lock) return Wake(w, kErrorCondition + (light ? 0x22 : 2));        // WAIT_DELETE_MUTEX, WAIT_DELETE_LW_MUTEX
    w.object = lock;
    w.until = kNever;
    w.late = kErrorWaitTimeout;
    w.result = result;
    if (w.thread->wait.get() == &w) w.thread->readyAt = kNever;
    lock->waiting.push_back(&w);
    Serve(*lock);
}

// ---- message pipes ----
namespace
{
constexpr uint32_t kWhole = 1, kDontWait = 0x10, kLook = 0x100;                 // SCE_KERNEL_MSG_PIPE_MODE_FULL, DONT_WAIT, DONT_REMOVE
constexpr uint32_t kSendersByPriority = 1, kReceiversByPriority = 2;            // of its attributes
}   // namespace
// (memory that the program has given back meanwhile: the bytes go nowhere, or are zero)
void VitaKernel::PipeIn(Object& o, Wish& w, size_t n)
{
    const auto* from = (const uint8_t*)memory.At(w.buffer + w.size - w.left, (uint32_t)n);
    if (from) o.bytes.insert(o.bytes.end(), from, from + n);
    else o.bytes.insert(o.bytes.end(), n, 0);
    w.left -= (uint32_t)n;
}
void VitaKernel::PipeOut(Object& o, Wish& w, size_t n)
{
    const auto end = o.bytes.begin() + (ptrdiff_t)n;
    if (auto* to = (uint8_t*)memory.At(w.buffer + w.size - w.left, (uint32_t)n)) std::copy(o.bytes.begin(), end, to);
    if (!w.look) o.bytes.erase(o.bytes.begin(), end);
    w.left -= (uint32_t)n;
}
void VitaKernel::PipeTold(const Wish& w)
{
    if (w.answer) memory.Write(w.answer, w.size - w.left);
}
void VitaKernel::PipeFill(Object& o, Wish& w)
{
    const size_t n = std::min<size_t>(w.left, (size_t)o.most - o.bytes.size());
    if (!w.whole || n == w.left) PipeIn(o, w, n);
}
void VitaKernel::Send(Object& o, Wish& w)
{
    // Whoever waits for bytes comes first, and then the pipe
    while (Wish* const to = o.waiting.empty() || o.waiting.front()->sends ? nullptr : First(o))
    {
        const uint32_t n = std::min(to->left, w.left);
        if (to->look)
        {
            Object only;            // it sees the new bytes, and they stay the sender's
            Wish same = w;
            PipeIn(only, same, n);
            PipeOut(only, *to, n);
        }
        else
        {
            PipeIn(o, w, n);        // (behind what one who only looked has left there)
            PipeOut(o, *to, n);
        }
        PipeTold(*to);
        if (!PipeDone(*to)) break;
        Wake(*to, 0);
        if (!w.left) break;
    }
    PipeFill(o, w);
}
void VitaKernel::Receive(Object& o, Wish& w)
{
    PipeOut(o, w, std::min<size_t>(w.left, o.bytes.size()));
    while (Wish* const from = o.waiting.empty() || !o.waiting.front()->sends ? nullptr : First(o))
    {
        const uint32_t n = std::min(w.left, from->left);
        if (w.look)
        {
            Object only;
            Wish same = *from;
            PipeIn(only, same, n);
            return PipeOut(only, w, n);
        }
        PipeIn(o, *from, n);        // (the pipe is empty here, unless n is 0)
        PipeOut(o, w, n);
        PipeFill(o, *from);
        PipeTold(*from);
        if (!PipeDone(*from)) return;
        Wake(*from, 0);
    }
}
void VitaKernel::ServePipe(Object& o)
{
    while (Wish* const w = First(o))
    {
        if (w->sends) PipeFill(o, *w);
        else if (w->left == w->size) Receive(o, *w);        // (one with a part already has had all there was)
        PipeTold(*w);
        if (!PipeDone(*w)) return;
        Wake(*w, 0);
    }
}
uint32_t VitaKernel::Transfer(Object& o, bool send, uint32_t buffer, uint32_t size, uint32_t mode, uint32_t answer, uint32_t timeout, bool tryOnly)
{
    if (mode & kDontWait) tryOnly = true, answer = 0;
    if (!buffer) return kErrorIllegalAddress;
    if (size > (uint32_t)o.most) return kErrorIllegalSize;
    if ((size && !memory.Has(buffer, size)) || (answer && !memory.Has(answer, 4)) || (timeout && !tryOnly && !memory.Has(timeout, 4))) return kErrorIllegalAddress;
    Wish w;
    w.thread = m_current;
    w.buffer = buffer;
    w.size = w.left = size;
    w.answer = answer;
    w.sends = send;
    w.whole = mode & kWhole;
    w.look = !send && mode & kLook;
    if (!size) return PipeTold(w), 0;
    // Behind those who wait on the same side, unless it is more urgent than all of them and none has begun
    const Wish* const head = o.waiting.empty() || o.waiting.front()->sends != send ? nullptr : First(o);
    const bool byPriority = o.attributes & (send ? kSendersByPriority : kReceiversByPriority);
    const bool first = !head || (byPriority && head->left == head->size && head->thread->priority > m_current->priority);
    if (tryOnly)
    {
        size_t can = send ? (size_t)o.most - o.bytes.size() : o.bytes.size();
        if (!send)
            for (const Wish* other : o.waiting) can += other->sends ? other->left : 0;
        if (!first || (w.whole && size > can)) return kErrorPipeFull + !send;
    }
    if (first) send ? Send(o, w) : Receive(o, w);
    PipeTold(w);
    if (PipeDone(w)) return 0;
    if (tryOnly) return kErrorPipeFull + !send;
    if (const uint32_t refused = Wait(&o, 0, timeout, kErrorWaitTimeout)) return refused;
    Wish& mine = *m_current->wait;
    mine.buffer = w.buffer, mine.size = w.size, mine.left = w.left, mine.answer = answer;
    mine.sends = send, mine.whole = w.whole, mine.look = w.look;
    o.byPriority = byPriority;
    return 0;
}
void VitaKernel::CancelPipe(Object& o)
{
    while (!o.waiting.empty()) Wake(*o.waiting.front(), kErrorWaitCancel);
    o.bytes.clear();
}

// ---- callbacks ----
int VitaKernel::NewCallback(const std::string& name, uint32_t function, uint32_t common)
{
    const int id = m_nextId;
    m_nextId += 2;
    m_callbacks[id] = {id, name, m_current->id, function, common};
    return id;
}
VitaKernel::Callback* VitaKernel::FindCallback(int id)
{
    const auto it = m_callbacks.find(id);
    return it == m_callbacks.end() ? nullptr : &it->second;
}
bool VitaKernel::AnyCallback(const Thread& t) const
{
    return std::any_of(m_callbacks.begin(), m_callbacks.end(), [&](const auto& p) { return p.second.count && p.second.thread == t.id; });
}
void VitaKernel::Notify(Callback& c, int argument)
{
    if (c.count < INT_MAX) c.count++;
    c.argument = argument;
    Thread* const t = FindThread(c.thread);
    if (t && t->wait && t->wait->callbacks && !t->pause) Interrupt(*t);
}
// The thread has a callback to run, and its registers are put away (it waits, or its turn has just ended)
void VitaKernel::Interrupt(Thread& t)
{
    t.pause = std::make_unique<Pause>();
    t.pause->registers = t.registers;
    if (t.wait)
    {
        t.pause->wait = std::move(t.wait);
        MakeReady(t, std::max(t.pause->wait->since, m_cores[m_core].clock) + kWakeDelay);
    }
    NextCallback(t);
}
bool VitaKernel::NextCallback(Thread& t)
{
    const auto it = std::find_if(m_callbacks.begin(), m_callbacks.end(), [&](const auto& p) { return p.second.count && p.second.thread == t.id; });
    if (it == m_callbacks.end()) return false;
    Callback& c = it->second;
    t.pause->callback = c.id;
    t.registers = t.pause->registers;       // (its stack goes on below what the thread has there)
    t.registers.r[13] &= ~7u;
    t.registers.r[0] = 0;                   // who notified: nobody a program would know
    t.registers.r[1] = (uint32_t)std::exchange(c.count, 0);
    t.registers.r[2] = (uint32_t)c.argument;
    t.registers.r[3] = c.common;
    t.registers.r[14] = kThreadEnd;
    t.registers.r[15] = c.function;
    return true;
}
void VitaKernel::CallbackDone(Thread& t)
{
    if (m_cpu.r[0]) DeleteCallback(t.pause->callback);      // it says that it isn't needed any more
    if (NextCallback(t)) return;
    const std::unique_ptr<Pause> p = std::move(t.pause);
    t.registers = p->registers;
    t.registers.leave = 0;
    if (!p->wait) return;
    if (p->wait->over)
    {
        t.registers.r[0] = p->wait->result;
        return;
    }
    // Still not what it waits for: on it waits. (If its time has run out meanwhile it is told right away)
    t.wait = std::move(p->wait);
    t.wait->since = m_cores[m_core].clock;
    t.state = Thread::Waiting;
    t.readyAt = t.wait->until;
    t.order = ++m_order;
    t.core = -1;
    m_cores[m_core].thread = nullptr;
}
}   // namespace vita
