// SPDX-License-Identifier: GPL-3.0-or-later
// What threads wait for each other with: mutexes, conditions, semaphores, event queues, and the light
// mutexes and conditions of the system library.
//
// Not there yet, because PSL1GHT doesn't describe their arguments: event flags, reader-writer locks,
// timers, trying to receive an event without waiting.
#include "lv2.h"

#include <algorithm>
#include <deque>
#include <map>

namespace ps3::lv2
{
namespace
{
// Every kind has its own numbers, starting with the kind's (as sys/process.h numbers them), so that a program that mixes
// two up gets an error and not somebody else's object
template <typename T, uint32_t Kind> struct Table
{
    std::map<uint32_t, T> all;
    uint32_t next = Kind << 24 | 0x100;
    uint32_t Add(T v)
    {
        all.emplace(next, std::move(v));
        return next++;
    }
    T* Find(uint32_t id)
    {
        const auto at = all.find(id);
        return at == all.end() ? nullptr : &at->second;
    }
};

constexpr uint32_t kFifo = 1, kPriority = 2, kInherit = 3; // (inheriting a priority isn't done yet: unsettled)
bool KnownProtocol(uint32_t p) { return p == kFifo || p == kPriority || p == kInherit; }
Order OrderOf(uint32_t p) { return p == kFifo ? Order::Arrival : Order::Priority; }

// ---------------------------------------------------------------- mutexes
struct Mutex
{
    Order order = Order::Priority;
    bool recursive = false;
    uint32_t owner = 0; // a thread's id; 0: free
    uint32_t count = 0; // how many times over it has it
    WaitList waiting;
    int conditions = 0; // that belong to it
    int returning = 0;  // threads that wait on one of them, or were woken and haven't had the mutex back yet
};
Table<Mutex, 0x85> s_mutexes;

uint32_t LockMutex(Mutex& m, uint64_t deadline, bool try_only, uint32_t count = 1)
{
    const uint32_t me = Self().id;
    if (m.owner == me)
    {
        if (!m.recursive) return try_only ? kBusy : kDeadlock;
        m.count++;
        return kOk;
    }
    if (m.owner == 0)
    {
        m.owner = me;
        m.count = count;
        return kOk;
    }
    if (try_only) return kBusy;
    Self().note[0] = count;
    return Wait(m.waiting, deadline); // whoever lets go of it hands it over (HandOver)
}
void HandOver(Mutex& m)
{
    Thread* const t = First(m.waiting, m.order);
    m.owner = t ? t->id : 0;
    m.count = t ? uint32_t(t->note[0]) : 0;
    if (t) Wake(*t);
}
uint32_t UnlockMutex(Mutex& m)
{
    if (m.owner != Self().id) return kNotAllowed;
    if (--m.count == 0) HandOver(m);
    return kOk;
}

uint32_t MutexCreate(uint32_t answer, uint32_t attributes)
{
    if (!Memory_Usable(attributes, 40) || !Memory_Usable(answer, 4)) return kBadAddress;
    const uint32_t protocol = Read<uint32_t>(attributes), recursive = Read<uint32_t>(attributes + 4);
    if (!KnownProtocol(protocol) || (recursive != 0x10 && recursive != 0x20)) return kInvalid;
    Mutex m;
    m.order = OrderOf(protocol);
    m.recursive = recursive == 0x10;
    Write<uint32_t>(answer, s_mutexes.Add(std::move(m)));
    return kOk;
}
uint32_t MutexDestroy(uint32_t id)
{
    const Mutex* const m = s_mutexes.Find(id);
    if (!m) return kNoSuchId;
    if (m->owner) return kBusy;
    if (m->conditions) return kNotAllowed;
    if (m->returning) return kBusy; // (its condition is gone already, but somebody woken there is on the way back to it)
    s_mutexes.all.erase(id);
    return kOk;
}
uint32_t MutexLock(uint32_t id, uint64_t timeout)
{
    Mutex* const m = s_mutexes.Find(id);
    return m ? LockMutex(*m, After(timeout), false) : kNoSuchId;
}
uint32_t MutexTryLock(uint32_t id)
{
    Mutex* const m = s_mutexes.Find(id);
    return m ? LockMutex(*m, 0, true) : kNoSuchId;
}
uint32_t MutexUnlock(uint32_t id)
{
    Mutex* const m = s_mutexes.Find(id);
    return m ? UnlockMutex(*m) : kNoSuchId;
}

// ---------------------------------------------------------------- conditions
struct Condition
{
    uint32_t mutex = 0;
    WaitList waiting;
};
Table<Condition, 0x86> s_conditions;

uint32_t CondCreate(uint32_t answer, uint32_t mutex, uint32_t attributes)
{
    Mutex* const m = s_mutexes.Find(mutex);
    if (!m) return kNoSuchId;
    if (!Memory_Usable(attributes, 24) || !Memory_Usable(answer, 4)) return kBadAddress;
    m->conditions++;
    Write<uint32_t>(answer, s_conditions.Add({ mutex, {} }));
    return kOk;
}
uint32_t CondDestroy(uint32_t id)
{
    const Condition* const c = s_conditions.Find(id);
    if (!c) return kNoSuchId;
    if (!c->waiting.empty()) return kBusy;
    s_mutexes.Find(c->mutex)->conditions--;
    s_conditions.all.erase(id);
    return kOk;
}
uint32_t CondWait(uint32_t id, uint64_t timeout)
{
    // waiting lets go of the mutex and has it back, as many times over as before, when it ends, however it ends
    Condition* const c = s_conditions.Find(id);
    if (!c) return kNoSuchId;
    Mutex& m = *s_mutexes.Find(c->mutex);
    if (m.owner != Self().id) return kNotAllowed;
    const uint32_t count = m.count;
    m.returning++; // nobody may destroy it meanwhile
    HandOver(m);
    const uint32_t result = Wait(c->waiting, After(timeout)); // (afterwards the condition may be gone)
    LockMutex(m, kNever, false, count);
    m.returning--;
    return result;
}
uint32_t CondSignal(uint32_t id)
{
    Condition* const c = s_conditions.Find(id);
    if (!c) return kNoSuchId;
    if (Thread* const t = First(c->waiting, s_mutexes.Find(c->mutex)->order)) Wake(*t);
    return kOk;
}
uint32_t CondSignalAll(uint32_t id)
{
    Condition* const c = s_conditions.Find(id);
    if (!c) return kNoSuchId;
    while (Thread* const t = First(c->waiting, s_mutexes.Find(c->mutex)->order)) Wake(*t);
    return kOk;
}
uint32_t CondSignalTo(uint32_t id, uint64_t thread)
{
    Condition* const c = s_conditions.Find(id);
    if (!c) return kNoSuchId;
    for (Thread* t : c->waiting)
        if (t->id == thread)
        {
            Wake(*t);
            return kOk;
        }
    return kNotAllowed;
}

// ---------------------------------------------------------------- semaphores
struct Semaphore
{
    Order order = Order::Priority;
    int32_t value = 0, most = 0;
    WaitList waiting;
};
Table<Semaphore, 0x96> s_semaphores;

uint32_t SemCreate(uint32_t answer, uint32_t attributes, int32_t value, int32_t most)
{
    if (!Memory_Usable(attributes, 32) || !Memory_Usable(answer, 4)) return kBadAddress;
    const uint32_t protocol = Read<uint32_t>(attributes);
    if (!KnownProtocol(protocol) || most <= 0 || value < 0 || value > most) return kInvalid;
    Write<uint32_t>(answer, s_semaphores.Add({ OrderOf(protocol), value, most, {} }));
    return kOk;
}
uint32_t SemDestroy(uint32_t id)
{
    const Semaphore* const s = s_semaphores.Find(id);
    if (!s) return kNoSuchId;
    if (!s->waiting.empty()) return kBusy;
    s_semaphores.all.erase(id);
    return kOk;
}
uint32_t SemWait(uint32_t id, uint64_t timeout)
{
    Semaphore* const s = s_semaphores.Find(id);
    if (!s) return kNoSuchId;
    if (s->value > 0) return s->value--, kOk;
    return Wait(s->waiting, After(timeout));
}
uint32_t SemTryWait(uint32_t id)
{
    Semaphore* const s = s_semaphores.Find(id);
    if (!s) return kNoSuchId;
    if (s->value <= 0) return kBusy;
    s->value--;
    return kOk;
}
uint32_t SemPost(uint32_t id, int32_t count)
{
    Semaphore* const s = s_semaphores.Find(id);
    if (!s) return kNoSuchId;
    if (count <= 0) return kInvalid;
    if (int64_t(s->value) + count - int64_t(s->waiting.size()) > s->most) return kBusy;
    for (; count > 0; count--)
    {
        if (Thread* const t = First(s->waiting, s->order)) Wake(*t);
        else s->value++;
    }
    return kOk;
}
uint32_t SemGetValue(uint32_t id, uint32_t answer)
{
    const Semaphore* const s = s_semaphores.Find(id);
    if (!s) return kNoSuchId;
    Write<int32_t>(answer, s->value);
    return kOk;
}

// ---------------------------------------------------------------- event queues, and the ports events are sent through
struct Event
{
    uint64_t v[4]; // the port's name, then three numbers of the sender's
};
struct Queue
{
    Order order = Order::Priority;
    uint64_t key = 0;
    size_t most = 0;
    std::deque<Event> events;
    WaitList waiting;
};
struct Port
{
    uint64_t name = 0;
    uint32_t queue = 0;
};
Table<Queue, 0x8D> s_queues;
Table<Port, 0x0E> s_ports;

uint32_t QueueCreate(uint32_t answer, uint32_t attributes, uint64_t key, int32_t size)
{
    if (!Memory_Usable(attributes, 16) || !Memory_Usable(answer, 4)) return kBadAddress;
    const uint32_t protocol = Read<uint32_t>(attributes), type = Read<uint32_t>(attributes + 4);
    if (!KnownProtocol(protocol) || (type != 1 && type != 2) || size < 1) return kInvalid;
    if (key)
        for (const auto& [id, q] : s_queues.all)
            if (q.key == key) return kExists;
    Write<uint32_t>(answer, s_queues.Add({ OrderOf(protocol), key, size_t(size), {}, {} }));
    return kOk;
}
uint32_t QueueDestroy(uint32_t id, int32_t mode)
{
    Queue* const q = s_queues.Find(id);
    if (!q) return kNoSuchId;
    if (!q->waiting.empty() && mode != 1) return kBusy;
    while (!q->waiting.empty()) Wake(*q->waiting.front(), kCancelled);
    for (auto& [port, p] : s_ports.all)
        if (p.queue == id) p.queue = 0;
    s_queues.all.erase(id);
    return kOk;
}
} // namespace
uint32_t ReceiveEvent(uint32_t queue, uint64_t deadline, uint64_t (&event)[4])
{
    Queue* const q = s_queues.Find(queue);
    if (!q) return kNoSuchId;
    if (!q->events.empty())
    {
        std::copy(q->events.front().v, q->events.front().v + 4, event);
        q->events.pop_front();
        return kOk;
    }
    if (!deadline) return kBusy;
    const uint32_t result = Wait(q->waiting, deadline);
    if (result == kOk) std::copy(Self().note, Self().note + 4, event);
    return result;
}
namespace
{
void QueueReceive(Ppu& c) // the event comes back in registers 4 to 7
{
    uint64_t e[4] = {};
    const uint32_t result = ReceiveEvent(uint32_t(c.r[3]), After(c.r[5]), e);
    AnswerError(c, result);
    if (result == kOk) std::copy(e, e + 4, c.r + 4);
}
uint32_t QueueDrain(uint32_t id)
{
    Queue* const q = s_queues.Find(id);
    if (!q) return kNoSuchId;
    q->events.clear();
    return kOk;
}
} // namespace

uint32_t SendEvent(uint32_t queue, uint64_t source, uint64_t a, uint64_t b, uint64_t d)
{
    Queue* const q = s_queues.Find(queue);
    if (!q) return kNoSuchId;
    if (Thread* const t = First(q->waiting, q->order))
    {
        const uint64_t v[4] = { source, a, b, d };
        std::copy(v, v + 4, t->note);
        Wake(*t);
        return kOk;
    }
    if (q->events.size() >= q->most) return kBusy;
    q->events.push_back({ { source, a, b, d } });
    return kOk;
}
uint32_t NewQueue(uint64_t key, int size) { return s_queues.Add({ Order::Priority, key, size_t(size), {}, {} }); }
uint32_t QueueWithKey(uint64_t key) // 0: none
{
    for (const auto& [id, q] : s_queues.all)
        if (q.key == key) return id;
    return 0;
}

namespace
{
uint32_t PortCreate(uint32_t answer, uint32_t type, uint64_t name)
{
    if (type != 1 && type != 3) return kInvalid;
    const uint32_t id = s_ports.Add({ name, 0 });
    if (name == 0) s_ports.Find(id)->name = uint64_t(1) << 32 | id; // the process's number and the port's (unsettled)
    Write<uint32_t>(answer, id);
    return kOk;
}
uint32_t PortDestroy(uint32_t id)
{
    const Port* const p = s_ports.Find(id);
    if (!p) return kNoSuchId;
    if (p->queue) return kBusy;
    s_ports.all.erase(id);
    return kOk;
}
uint32_t PortConnect(uint32_t id, uint32_t queue)
{
    Port* const p = s_ports.Find(id);
    if (!p || !s_queues.Find(queue)) return kNoSuchId;
    if (p->queue) return kBusy;
    p->queue = queue;
    return kOk;
}
uint32_t PortConnectByKey(uint32_t id, uint64_t key) { return PortConnect(id, key ? QueueWithKey(key) : 0); }
uint32_t PortDisconnect(uint32_t id)
{
    Port* const p = s_ports.Find(id);
    if (!p) return kNoSuchId;
    p->queue = 0;
    return kOk;
}
uint32_t PortSend(uint32_t id, uint64_t a, uint64_t b, uint64_t d)
{
    const Port* const p = s_ports.Find(id);
    if (!p || !p->queue) return kNoSuchId;
    return SendEvent(p->queue, p->name, a, b, d);
}

// ---------------------------------------------------------------- the system library's light mutexes and conditions
// The program owns the memory: who has it, attributes, how many times over, and the number of our object.
constexpr uint32_t kNobody = 0; // in the owner's place when it is free (unsettled)
constexpr uint32_t kLwOwner = 0, kLwAttribute = 8, kLwCount = 12, kLwQueue = 16;
Table<Mutex, 0x95> s_light_mutexes;
Table<Condition, 0x97> s_light_conditions;

Mutex* LightMutex(uint32_t at) { return Memory_Usable(at, 24) ? s_light_mutexes.Find(Read<uint32_t>(at + kLwQueue)) : nullptr; }
void ShowLight(uint32_t at, const Mutex& m) // the program's copy
{
    Write<uint32_t>(at + kLwOwner, m.owner ? m.owner : kNobody);
    Write<uint32_t>(at + kLwCount, m.owner ? m.count : 0);
}
uint32_t LightCreate(uint32_t at, uint32_t attributes)
{
    if (!Memory_Usable(attributes, 16) || !Memory_Usable(at, 24)) return kBadAddress;
    const uint32_t protocol = Read<uint32_t>(attributes), recursive = Read<uint32_t>(attributes + 4);
    if (!KnownProtocol(protocol) || (recursive != 0x10 && recursive != 0x20)) return kInvalid;
    Mutex m;
    m.order = OrderOf(protocol);
    m.recursive = recursive == 0x10;
    Write<uint64_t>(at, 0);
    Write<uint32_t>(at + kLwAttribute, protocol | recursive);
    Write<uint32_t>(at + kLwQueue, s_light_mutexes.Add(m));
    ShowLight(at, m);
    return kOk;
}
uint32_t LightDestroy(uint32_t at)
{
    const Mutex* const m = LightMutex(at);
    if (!m) return kInvalid;
    if (m->owner || m->returning) return kBusy;
    s_light_mutexes.all.erase(Read<uint32_t>(at + kLwQueue));
    Write<uint32_t>(at + kLwQueue, 0);
    return kOk;
}
uint32_t LightLock(uint32_t at, uint64_t timeout)
{
    Mutex* const m = LightMutex(at);
    if (!m) return kInvalid;
    const uint32_t e = LockMutex(*m, After(timeout), false);
    // (a thread that waited in vain has nothing that keeps it: it may be gone, or another one in its place)
    if (const Mutex* const still = LightMutex(at)) ShowLight(at, *still);
    return e;
}
uint32_t LightTryLock(uint32_t at)
{
    Mutex* const m = LightMutex(at);
    if (!m) return kInvalid;
    const uint32_t e = LockMutex(*m, 0, true);
    ShowLight(at, *m);
    return e;
}
uint32_t LightUnlock(uint32_t at)
{
    Mutex* const m = LightMutex(at);
    if (!m) return kInvalid;
    const uint32_t e = UnlockMutex(*m);
    ShowLight(at, *m);
    return e;
}

Condition* LightCondition(uint32_t at) { return Memory_Usable(at, 8) ? s_light_conditions.Find(Read<uint32_t>(at + 4)) : nullptr; }
Order LightOrder(uint32_t at)
{
    const Mutex* const m = LightMutex(Read<uint32_t>(at));
    return m ? m->order : Order::Priority;
}
uint32_t LightCondCreate(uint32_t at, uint32_t mutex, uint32_t)
{
    if (!Memory_Usable(at, 8)) return kBadAddress;
    if (!LightMutex(mutex)) return kNoSuchId;
    Write<uint32_t>(at, mutex);
    Write<uint32_t>(at + 4, s_light_conditions.Add({}));
    return kOk;
}
uint32_t LightCondDestroy(uint32_t at)
{
    const Condition* const c = LightCondition(at);
    if (!c) return kNoSuchId;
    if (!c->waiting.empty()) return kBusy;
    s_light_conditions.all.erase(Read<uint32_t>(at + 4));
    return kOk;
}
uint32_t LightCondWait(uint32_t at, uint64_t timeout)
{
    Condition* const c = LightCondition(at);
    if (!c) return kNoSuchId;
    const uint32_t mutex = Read<uint32_t>(at);
    Mutex* const m = LightMutex(mutex);
    if (!m) return kNoSuchId;
    if (m->owner != Self().id) return kNotAllowed;
    m->returning++; // nobody may destroy it meanwhile
    const uint32_t count = m->count;
    HandOver(*m);
    ShowLight(mutex, *m);
    const uint32_t e = Wait(c->waiting, After(timeout));
    LockMutex(*m, kNever, false, count);
    m->returning--;
    ShowLight(mutex, *m);
    return e;
}
uint32_t LightCondSignal(uint32_t at)
{
    Condition* const c = LightCondition(at);
    if (!c) return kNoSuchId;
    if (Thread* const t = First(c->waiting, LightOrder(at))) Wake(*t);
    return kOk;
}
uint32_t LightCondSignalTo(uint32_t at, uint64_t thread)
{
    Condition* const c = LightCondition(at);
    if (!c) return kNoSuchId;
    for (Thread* const t : c->waiting)
        if (t->id == thread) return Wake(*t), kOk;
    return kNotAllowed; // (as the system call does: it doesn't wait here)
}
uint32_t LightCondSignalAll(uint32_t at)
{
    Condition* const c = LightCondition(at);
    if (!c) return kNoSuchId;
    while (Thread* const t = First(c->waiting, LightOrder(at))) Wake(*t);
    return kOk;
}

// ---- spin locks: one word, 0 when free
uint32_t SpinInitialize(uint32_t at)
{
    Write<uint32_t>(at, 0);
    return kOk;
}
uint32_t SpinTryLock(uint32_t at)
{
    if (Read<uint32_t>(at)) return kBusy;
    Write<uint32_t>(at, 1);
    return kOk;
}
uint32_t SpinLock(uint32_t at)
{
    // spinning costs guest time, or nobody else would ever get a turn; a short sleep also lets a thread of lower priority let go of it
    while (SpinTryLock(at) != kOk) Sleep(Now() + 1000);
    return kOk;
}
} // namespace

void Sync_Start()
{
    AddCalls({ { 100, LV2_CALL(MutexCreate) }, { 101, LV2_CALL(MutexDestroy) }, { 102, LV2_CALL(MutexLock) }, { 103, LV2_CALL(MutexTryLock) },
               { 104, LV2_CALL(MutexUnlock) }, { 105, LV2_CALL(CondCreate) }, { 106, LV2_CALL(CondDestroy) }, { 107, LV2_CALL(CondWait) },
               { 108, LV2_CALL(CondSignal) }, { 109, LV2_CALL(CondSignalAll) }, { 110, LV2_CALL(CondSignalTo) }, { 90, LV2_CALL(SemCreate) },
               { 91, LV2_CALL(SemDestroy) }, { 92, LV2_CALL(SemWait) }, { 93, LV2_CALL(SemTryWait) }, { 94, LV2_CALL(SemPost) },
               { 114, LV2_CALL(SemGetValue) }, { 128, LV2_CALL(QueueCreate) }, { 129, LV2_CALL(QueueDestroy) }, { 130, QueueReceive },
               { 133, LV2_CALL(QueueDrain) }, { 134, LV2_CALL(PortCreate) }, { 135, LV2_CALL(PortDestroy) }, { 136, LV2_CALL(PortConnect) },
               { 137, LV2_CALL(PortDisconnect) }, { 138, LV2_CALL(PortSend) }, { 140, LV2_CALL(PortConnectByKey) } });
    AddLibrary({ { "sysPrxForUser", 0x2F85C0EF, LV2_CALL(LightCreate) }, { "sysPrxForUser", 0xC3476D0C, LV2_CALL(LightDestroy) },
                 { "sysPrxForUser", 0x1573DC3F, LV2_CALL(LightLock) }, { "sysPrxForUser", 0xAEB78725, LV2_CALL(LightTryLock) },
                 { "sysPrxForUser", 0x1BC200F4, LV2_CALL(LightUnlock) }, { "sysPrxForUser", 0xDA0EB71A, LV2_CALL(LightCondCreate) },
                 { "sysPrxForUser", 0x1C9A942C, LV2_CALL(LightCondDestroy) }, { "sysPrxForUser", 0x2A6D9D51, LV2_CALL(LightCondWait) },
                 { "sysPrxForUser", 0xEF87A695, LV2_CALL(LightCondSignal) }, { "sysPrxForUser", 0xE9A1BD84, LV2_CALL(LightCondSignalAll) }, { "sysPrxForUser", 0x52AADADF, LV2_CALL(LightCondSignalTo) },
                 { "sysPrxForUser", 0x8C2BB498, LV2_CALL(SpinInitialize) }, { "sysPrxForUser", 0xA285139D, LV2_CALL(SpinLock) },
                 { "sysPrxForUser", 0x722A0254, LV2_CALL(SpinTryLock) }, { "sysPrxForUser", 0x5267CB35, LV2_CALL(SpinInitialize) } });
}
} // namespace ps3::lv2
