// SPDX-License-Identifier: GPL-3.0-or-later
#include "vita_kernel.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <utility>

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
        if (next < 0)
        {
            Fail(End::Deadlock, "every thread waits for another one");
            break;
        }
        Dispatch(next, begin);
    }
    return m_end;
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
            t->registers.r[0] = t->late;
            if (t->timeLeft) memory.Write<uint32_t>(t->timeLeft, 0);
            Object* const o = std::exchange(t->waitsFor, nullptr);
            t->timeLeft = 0;
            if (o)                                  // it was in the way of those behind it, perhaps
            {
                std::erase(o->waiting, t);
                Serve(*o);
            }
            if (t->then) std::exchange(t->then, nullptr)();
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
        arrived = Vita_Run(m_cpu, kThreadEnd);
    }
    catch (const Stopped&)
    {
        arm::vfp::LeaveHostFpu();       // (thrown from a system call, it has set the program's rounding again on its way)
        return;
    }
    PayTime();
    if (m_ended || !m_current) return;      // (null: the thread has ended and is forgotten)
    Thread& t = *m_current;
    if (!arrived && !m_cpu.leave) return Fail(End::NoCode, "no code at " + Hex(m_cpu.r[15]) + " (thread " + t.name + ")");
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
    if (alone) m_given = cpu.ticks = (int32_t)kSlice;
    else cpu.leave = 1;
}
void VitaKernel::Undefined(VitaCpu&, uint32_t instruction, uint32_t address)
{
    Fail(End::Undefined, "an instruction the processor refuses, " + Hex(instruction) + " at " + Hex(address) + " (thread " + m_current->name + ")");
    throw Stopped{};
}
void VitaKernel::SystemFunction(VitaCpu& cpu, uint32_t number)
{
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
    }
    // Still running: that is the answer. If it waits, whoever wakes it answers (Wake sets r0 in its registers, which
    // Dispatch has put away by then: nobody else runs before that)
    if (m_cores[m_core].thread == before) cpu.r[0] = result;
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
    m_threads.erase(t.id);
    return 0;
}
void VitaKernel::Finish(Thread& t, int status)
{
    t.exitStatus = status;
    t.state = Thread::Dormant;
    t.readyAt = kNever;
    t.core = -1;
    if (const auto it = m_ends.find(&t); it != m_ends.end())
        while (!it->second->waiting.empty())
        {
            Thread& w = *it->second->waiting.front();
            if (w.asks) memory.Write<int>((uint32_t)w.asks, status);        // (the address of its status word)
            Wake(w, 0);
        }
}
void VitaKernel::ExitThread(int status, bool forget)
{
    Thread& t = *m_current;
    m_cores[m_core].thread = nullptr;
    Finish(t, status);
    m_cpu.leave = 1;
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
    if (t.waitsFor && t.waitsFor->byPriority) Serve(*t.waitsFor);       // somebody else may be first now
    if (t.state == Thread::Running && t.core == m_core && MoreUrgent(m_core)) m_cpu.leave = 1;
    return 0;
}

// ---- waiting ----
uint32_t VitaKernel::Wait(Object* o, int asks, uint32_t timeout, uint32_t late)
{
    if (timeout && !memory.Has(timeout, 4)) return kErrorIllegalAddress;
    Thread& t = *m_current;
    const uint64_t clock = m_cores[m_core].clock;
    t.state = Thread::Waiting;
    t.waitsFor = o;
    t.asks = asks;
    t.late = late;
    t.timeLeft = timeout;
    t.readyAt = timeout ? clock + (uint64_t)memory.Read<uint32_t>(timeout) * kCyclesPerUs : kNever;
    t.order = ++m_order;
    t.core = -1;
    if (o) o->waiting.push_back(&t);
    m_cores[m_core].thread = nullptr;
    return 0;
}
void VitaKernel::Wake(Thread& t, uint32_t result)
{
    const uint64_t clock = m_cores[m_core].clock;
    if (t.waitsFor) std::erase(t.waitsFor->waiting, &t);
    if (t.timeLeft && t.readyAt != kNever) memory.Write<uint32_t>(t.timeLeft, t.readyAt > clock ? (uint32_t)((t.readyAt - clock) / kCyclesPerUs) : 0);
    t.waitsFor = nullptr;
    t.timeLeft = 0;
    t.registers.r[0] = result;
    MakeReady(t, clock + kWakeDelay);
}
void VitaKernel::Delay(uint64_t us)
{
    Wait(nullptr, 0, 0, 0);
    m_current->readyAt = m_cores[m_core].clock + std::max<uint64_t>(us * kCyclesPerUs, 1);
}
void VitaKernel::SleepUntil(uint64_t cycles, uint32_t result, std::function<void()> then)
{
    Wait(nullptr, 0, 0, result);
    m_current->readyAt = std::max(cycles, m_cores[m_core].clock + 1);
    m_current->then = std::move(then);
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
    while (!o.waiting.empty()) Wake(*o.waiting.front(), kErrorWaitDelete);
    m_objects.erase(o.id);
    return 0;
}
void VitaKernel::Serve(Object& o)
{
    // Give what is free to those who wait, in their order. Whoever wants more than there is holds up the ones behind.
    // To be called whenever something became free or the queue changed
    if (o.kind == Object::ThreadEnd) return;
    while (!o.waiting.empty())
    {
        auto it = o.waiting.begin();
        if (o.byPriority) it = std::min_element(o.waiting.begin(), o.waiting.end(), [](const Thread* a, const Thread* b) { return a->priority < b->priority; });
        Thread& t = **it;
        if (o.kind == Object::Semaphore)
        {
            if (o.count < t.asks) return;
            o.count -= t.asks;
        }
        else
        {
            if (o.owner) return;
            o.owner = t.id;
            o.count = t.asks;
        }
        Wake(t, 0);
    }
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
    const bool mine = std::none_of(o.waiting.begin(), o.waiting.end(), [&](const Thread* t) { return !o.byPriority || t->priority <= m_current->priority; });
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
    return Wait(end, (int)status, timeout, kErrorWaitTimeout);
}
}   // namespace vita
