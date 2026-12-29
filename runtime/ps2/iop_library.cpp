// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch; what the calls do in odd cases follows Play! (BSD-2-Clause), whose notice is kept:
// Copyright (c) 2006-2026, Jean-Philip Desjardins (Play!)
//
// See iop_modules.h. This file: the functions a module on the second processor finds, by library and number. Each gives false when there is no such
// function here; that is written down once and the module gets -1.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

#include "disc/disc_files.h"
#include "iop.h"
#include "iop_processor.h"
#include "iop_words.h"

namespace iop
{
namespace
{
const char* const NAMES[] = {"", "sysmem", "loadcore", "modload", "thbase", "thsemap", "thevent", "thmsgbx", "thfpool", "thvpool", "intrman", "timrman", "vblank", "dmacman", "sysclib", "stdio", "ioman",
                             "sifman", "sifcmd", "cdvdman", "heaplib"};
// The console's own, too, but nothing here answers their functions to modules: pads and cards are answered to the main program (iop.cpp).
const char* const REFUSED[] = {"secrman", "sio2man", "padman", "mcman", "mcserv", "mtapman", "excepman", "ssbusc"};
constexpr int32_t BAD_THREAD = -407, BAD_SEMAPHORE = -408, BAD_EVENT = -409, BAD_BOX = -410, BAD_POOL = -411, NO_MEMORY = -400, RELEASED = -418, DELETED = -425;
constexpr uint32_t REQUEST_END = 0x80000008, BIND = 0x80000009, CALL = 0x8000000A;
constexpr uint32_t MOST_TEXT = 1024;
constexpr size_t MOST_OF_EACH = 1024;

template <class T> uint32_t NewOf(std::vector<T>& all, const T& t) // its number; 0: no room
{
    auto free = std::find_if(all.begin() + 1, all.end(), [](const T& x) { return !x.used; });
    if (free == all.end())
    {
        if (all.size() > MOST_OF_EACH)
            return 0;
        all.emplace_back(), free = all.end() - 1;
    }
    *free = t, free->used = true;
    return (uint32_t)(free - all.begin());
}
} // namespace

int Modules::LibraryOf(const std::string& name)
{
    for (int n = 1; n < (int)L_REFUSED; n++)
        if (name == NAMES[n])
            return n;
    return Refused(name) ? (int)L_REFUSED : -1;
}
bool Modules::Refused(const std::string& name) { return std::any_of(std::begin(REFUSED), std::end(REFUSED), [&](const char* x) { return name == x; }); }

void Modules::Answer(uint32_t code)
{
    const uint32_t library = code >> 10 & 0xFF, n = code & 0x3FF;
    uint32_t v = 0;
    bool there = true;
    const uint32_t told[4] = {A(0), A(1), A(2), A(3)}; // (for the trace)
    switch (library)
    {
    case OURS:
        if (n == OUR_THREAD_END && current_)
        {
            const uint32_t result = cpu_->s.r[2], id = current_;
            auto ended = std::exchange(threads_[id].ended, {});
            EndThread(id);
            if (ended)
                ended(result);
        }
        else if (n == OUR_CALL_END && in_call_)
        {
            const uint32_t result = cpu_->s.r[2];
            const auto after = std::exchange(after_call_, {});
            in_call_ = false;
            LoadFrom(under_call_);
            if (after)
                after(result);
        }
        else if (n == OUR_REQUEST_DONE) // (server, answer)
        {
            const uint32_t server = A(0), answer = A(1);
            if (const auto w = served_.find(server); w != served_.end())
            {
                const std::vector<uint32_t> packet = w->second;
                served_.erase(w);
                std::vector<uint8_t> a((std::min(packet[11], Processor::RAM) + 3) & ~3u);
                for (uint32_t k = 0; k < a.size() / 4; k++)
                    Set(a, k, Word(answer + k * 4));
                side_.Finish(packet.data(), a);
            }
        }
        return; // (v0 stays, or belongs to another thread by now)
    case L_SYSMEM: there = Sysmem(n, v); break;
    case L_LOADCORE: there = Loadcore(n, v); break;
    case L_MODLOAD: there = Modload(n, v); break;
    case L_THBASE: there = ThreadBase(n, v); break;
    case L_THSEMAP: there = Semaphores(n, v); break;
    case L_THEVENT: there = Events(n, v); break;
    case L_THMSGBX: there = Boxes(n, v); break;
    case L_THFPOOL: there = Pools(n, v, true); break;
    case L_THVPOOL: there = Pools(n, v, false); break;
    case L_INTRMAN: there = Interrupts(n, v); break;
    case L_TIMRMAN: there = Timers(n, v); break;
    case L_VBLANK: there = PicturePause(n, v); break;
    case L_DMACMAN: there = Transfers(n, v); break;
    case L_SYSCLIB: there = Texts(n, v); break;
    case L_STDIO: there = Print(n, v); break;
    case L_IOMAN: there = Files(n, v); break;
    case L_SIFMAN: there = Wire(n, v); break;
    case L_SIFCMD: there = Commands(n, v); break;
    case L_CDVDMAN: there = Drive(n, v); break;
    case L_HEAPLIB: there = Heaps(n, v); break;
    default: there = false;
    }
    if (!there)
    {
        side_.Miss(std::string("a module calls ") + (library < L_REFUSED ? NAMES[library] : "a library of the console's own") + ", function " + std::to_string(n));
        v = ~0u;
    }
    if (side_.trace && (library == L_CDVDMAN || library == L_IOMAN || library == L_MODLOAD || library == L_SIFCMD || (library == L_THBASE && n < 11) || !there))
    {
        char t[160];
        std::snprintf(t, sizeof t, "module: thread %u, %s %u (%x, %x, %x, %x) = %x", current_, library < L_REFUSED ? NAMES[library] : "?", n, told[0], told[1], told[2], told[3], v);
        side_.trace(t);
    }
    // (Who waits now, or was ended, gets its answer when it goes on. SaveTo has the registers already.)
    if (in_call_ || current_)
        cpu_->s.r[2] = v;
}

// --- memory, loading ---
bool Modules::Sysmem(uint32_t n, uint32_t& v)
{
    switch (n)
    {
    case 4: v = side_.Take(A(1), A(0), A(2)); return true;
    case 5: v = side_.Give(A(0)) ? 0 : ~0u; return true;
    case 6: v = Processor::RAM; return true;
    case 7: v = side_.Room(true); return true;
    case 8: v = side_.Room(false); return true;
    case 9: case 10: // which piece this address lies in, how big it is
        v = ~0u;
        for (const auto& [at, size] : side_.heap_)
            if (A(0) >= at && A(0) - at < size)
                v = n == 9 ? at : size;
        return true;
    case 14: return Print(4, v);
    case 15: return true;
    }
    return false;
}
bool Modules::Heaps(uint32_t n, uint32_t& v)
{
    // (A heap is only a name here: its pieces come from the memory itself.)
    switch (n)
    {
    case 4: v = side_.Take(256, 0, 0); return true;
    case 5: v = side_.Give(A(0)) ? 0 : ~0u; return true;
    case 6: v = side_.Take(A(1), 0, 0); return true;
    case 7: v = side_.Give(A(1)) ? 0 : ~0u; return true;
    case 8: v = side_.Room(true); return true;
    }
    return false;
}
bool Modules::Loadcore(uint32_t n, uint32_t& v)
{
    switch (n)
    {
    case 4: case 5: // forget the instructions, the data: there are no caches
        return true;
    case 6: // here is a library of mine: a mark, 0, its version, its name, then the functions
    {
        const uint32_t at = A(0);
        std::string name = TextAt(at + 12, 8);
        if (Word(at) != 0x41C00000 || name.empty())
            return v = ~0u, true;
        std::erase_if(libraries_, [&](const Library& l) { return l.name == name; });
        libraries_.push_back({name, (uint16_t)Word(at + 8), at});
        return true;
    }
    case 7:
        v = std::erase_if(libraries_, [&](const Library& l) { return l.table == A(0); }) ? 0 : ~0u;
        return true;
    case 12: case 13: case 27: // how it was started; what happens to a library at a restart
        return true;
    }
    return false;
}
bool Modules::Modload(uint32_t n, uint32_t& v)
{
    const auto bytes = [&](uint32_t size, uint32_t at) {
        std::vector<uint8_t> a(std::min(size, 1024u));
        for (uint32_t k = 0; k < a.size(); k++)
            a[k] = Byte(at + k);
        return a;
    };
    const auto begin = [&](const std::string& name, uint32_t size, uint32_t arguments, uint32_t result, const std::function<int32_t(std::function<void(int32_t, uint32_t)>)>& load) {
        (void)name, (void)size, (void)arguments;
        const uint32_t who = current_;
        const int32_t id = load([this, who, result](int32_t number, uint32_t back) {
            if (result)
                PutWord(result, back);
            if ((threads_[who].status & WAIT) && threads_[who].why == STARTED)
                MakeReady(who, (uint32_t)number);
        });
        v = (uint32_t)id;
        if (id >= 0 && side_.starts_)
            Wait(STARTED);
    };
    switch (n)
    {
    case 7: // load and start (name, size of the arguments, arguments, where its answer goes)
    {
        const std::string name = TextAt(A(0));
        const std::vector<uint8_t> arguments = bytes(A(1), A(2));
        begin(name, A(1), A(2), A(3), [&](auto done) { return side_.LoadModule(name, arguments, done); });
        return true;
    }
    case 22:
        v = (uint32_t)Find(TextAt(A(0)));
        return true;
    case 17: // what is known of one
    {
        const uint32_t k = A(0) - FIRST_MODULE, to = A(1);
        if (k >= modules_.size() || !modules_[k].there)
            return v = (uint32_t)-202, true;
        const Loaded& m = modules_[k];
        for (uint32_t c = 0; c < 56; c++)
            PutByte(to + c, c < m.name.size() ? (uint8_t)m.name[c] : 0);
        const uint32_t w[8] = {m.version, A(0), m.entry, m.gp, m.at, m.size, 0, 0};
        for (uint32_t c = 0; c < 8; c++)
            PutWord(to + 56 + c * 4, w[c]);
        return true;
    }
    case 13: case 14: case 15: // checks of encrypted modules and programs on a card: there are none
    case 30: // whether one may be taken out again
        return true;
    }
    return false;
}

// --- threads ---
bool Modules::ThreadBase(uint32_t n, uint32_t& v)
{
    const uint32_t id = A(0) ? A(0) : current_;
    const bool ok = id < threads_.size() && threads_[id].status;
    switch (n)
    {
    case 4: // (attributes, option, function, stack, priority)
        v = (uint32_t)NewThread(Word(A(0)), Word(A(0) + 4), Word(A(0) + 8), Word(A(0) + 12), Word(A(0) + 16));
        return true;
    case 5:
        v = !ok ? (uint32_t)BAD_THREAD : threads_[id].status != DORMANT ? (uint32_t)-414 : 0;
        if (!v)
            side_.Give(threads_[id].stack), threads_[id] = {};
        return true;
    case 6: v = (uint32_t)Start(A(0), A(1), 0, nullptr); return true;
    case 7:
    {
        std::vector<uint8_t> a(std::min(A(1), 4096u));
        for (uint32_t k = 0; k < a.size(); k++)
            a[k] = Byte(A(2) + k);
        v = (uint32_t)Start(A(0), A(1), 0, &a);
        return true;
    }
    case 8: case 9: // end, end and be forgotten
        if (const uint32_t me = current_; me && !in_call_)
        {
            const auto ended = std::exchange(threads_[me].ended, {});
            EndThread(me);
            if (n == 9)
                side_.Give(threads_[me].stack), threads_[me] = {};
            if (ended)
                ended(0);
        }
        return true;
    case 10: case 11: // end another one
        v = !ok ? (uint32_t)BAD_THREAD : id == current_ ? (uint32_t)-406 : threads_[id].status == DORMANT ? (uint32_t)-413 : 0;
        if (!v)
            EndThread(id);
        return true;
    case 12: case 13: // no change of threads for now (nothing asks for it but the console's own)
        return false;
    case 14: case 15:
        if (!ok || A(1) < 1 || A(1) > 126)
            return v = (uint32_t)(ok ? -403 : BAD_THREAD), true;
        threads_[id].priority = A(1);
        if (threads_[id].status == READY)
            Unqueue(id), ready_[A(1)].push_back(id);
        return true;
    case 16: case 17: // the next one of this priority
    {
        const uint32_t priority = A(0) ? A(0) : current_ ? threads_[current_].priority : 0;
        if (current_ && !in_call_ && threads_[current_].priority == priority && !ready_[priority].empty())
        {
            const uint32_t me = current_;
            cpu_->s.r[2] = 0;
            SaveTo(threads_[me].regs);
            threads_[me].status = READY, ready_[priority].push_back(me), current_ = 0;
        }
        else if (auto& q = ready_[priority]; q.size() > 1)
            q.push_back(q.front()), q.pop_front();
        return true;
    }
    case 18: case 19: // let go of what it waits for
        v = !ok ? (uint32_t)BAD_THREAD : !(threads_[id].status & WAIT) ? (uint32_t)-416 : 0;
        if (!v)
            MakeReady(id, (uint32_t)RELEASED);
        return true;
    case 20:
        v = in_call_ ? (uint32_t)-100 : current_;
        return true;
    case 22: case 23:
    {
        if (!ok)
            return v = (uint32_t)BAD_THREAD, true;
        const Thread& t = threads_[id];
        const uint32_t w[] = {t.attr, t.option, t.status, t.entry, t.stack, t.stack_size, t.gp, t.first_priority, t.priority, (uint32_t)t.why, t.id, t.wakeups, 0, 0, 0, 0, 0};
        for (uint32_t k = 0; k < 17; k++)
            PutWord(A(1) + k * 4, w[k]);
        return true;
    }
    case 24:
        if (current_ && threads_[current_].wakeups)
            threads_[current_].wakeups--;
        else
            Wait(SLEEP);
        return true;
    case 25: case 26: v = (uint32_t)Wake(A(0)); return true;
    case 27: case 28:
        v = ok ? std::exchange(threads_[id].wakeups, 0) : (uint32_t)BAD_THREAD;
        return true;
    case 29: case 30: // stand still
        if (!ok || threads_[id].status == DORMANT || (threads_[id].status & SUSPENDED))
            return v = (uint32_t)(ok ? -415 : BAD_THREAD), true;
        if (id == current_)
            cpu_->s.r[2] = 0, SaveTo(threads_[id].regs), current_ = 0, threads_[id].status = SUSPENDED;
        else if (threads_[id].status == READY)
            Unqueue(id), threads_[id].status = SUSPENDED;
        else
            threads_[id].status |= SUSPENDED;
        return true;
    case 31: case 32:
        if (!ok || !(threads_[id].status & SUSPENDED))
            return v = (uint32_t)(ok ? -417 : BAD_THREAD), true;
        if ((threads_[id].status &= ~(uint32_t)SUSPENDED) == 0)
            threads_[id].status = READY, ready_[threads_[id].priority].push_back(id);
        return true;
    case 33: // so many millionths of a second
        if (const uint32_t me = current_; me && !in_call_)
            Wait(DELAY), threads_[me].due = cpu_->s.cycles + std::max<int64_t>(1, (int64_t)A(0) * CYCLES_A_SECOND / 1000000);
        return true;
    case 34:
        PutWord(A(0), (uint32_t)cpu_->s.cycles), PutWord(A(0) + 4, (uint32_t)(cpu_->s.cycles >> 32));
        return true;
    case 35: case 36: // (time, function, argument): what it gives back is the time to the next, 0: that was all
        if (alarms_.size() >= MOST_OF_EACH)
            return v = (uint32_t)NO_MEMORY, true;
        alarms_.push_back({cpu_->s.cycles + (int64_t)std::min<uint64_t>(Word(A(0)) | (uint64_t)Word(A(0) + 4) << 32, 1ull << 60), A(1), A(2), cpu_->s.r[28]});
        return true;
    case 37: case 38:
        v = std::erase_if(alarms_, [&](const Alarm& a) { return a.func == A(0) && a.arg == A(1); }) ? 0 : (uint32_t)-105;
        return true;
    case 39: // millionths of a second to cycles
    {
        const uint64_t c = (uint64_t)A(0) * (uint64_t)CYCLES_A_SECOND / 1000000;
        PutWord(A(1), (uint32_t)c), PutWord(A(1) + 4, (uint32_t)(c >> 32));
        return true;
    }
    case 40: // and back: seconds, millionths
    {
        const uint64_t c = Word(A(0)) | (uint64_t)Word(A(0) + 4) << 32;
        PutWord(A(1), (uint32_t)(c / CYCLES_A_SECOND)), PutWord(A(2), (uint32_t)(c % CYCLES_A_SECOND * 1000000 / CYCLES_A_SECOND));
        return true;
    }
    case 42: v = current_ ? threads_[current_].priority : (uint32_t)-100; return true;
    case 43: v = (uint32_t)cpu_->s.cycles; return true;
    }
    return false;
}
bool Modules::Semaphores(uint32_t n, uint32_t& v)
{
    if (n == 4) // (attributes, option, first count, most)
    {
        Semaphore s;
        s.attr = Word(A(0)), s.option = Word(A(0) + 4), s.first = s.count = (int32_t)Word(A(0) + 8), s.most = (int32_t)Word(A(0) + 12);
        v = NewOf(semaphores_, s), v = v ? v : (uint32_t)NO_MEMORY;
        return true;
    }
    const uint32_t id = A(0);
    if (n < 13 && (id >= semaphores_.size() || !semaphores_[id].used))
        return v = (uint32_t)BAD_SEMAPHORE, true;
    switch (n)
    {
    case 5:
        semaphores_[id].used = false;
        for (uint32_t t = 1; t < threads_.size(); t++)
            if ((threads_[t].status & WAIT) && threads_[t].why == SEMAPHORE && threads_[t].id == id)
                MakeReady(t, (uint32_t)DELETED);
        return true;
    case 6: case 7: v = (uint32_t)SignalSemaphore(id); return true;
    case 8: case 9:
        if (semaphores_[id].count > 0)
            semaphores_[id].count--;
        else if (n == 9)
            v = (uint32_t)-419;
        else
            Wait(SEMAPHORE, id);
        return true;
    case 11: case 12:
    {
        const Semaphore& s = semaphores_[id];
        const auto waiting = std::count_if(threads_.begin(), threads_.end(), [&](const Thread& t) { return (t.status & WAIT) && t.why == SEMAPHORE && t.id == id; });
        const uint32_t w[] = {s.attr, s.option, (uint32_t)s.first, (uint32_t)s.most, (uint32_t)s.count, (uint32_t)waiting};
        for (uint32_t k = 0; k < 6; k++)
            PutWord(A(1) + k * 4, w[k]);
        return true;
    }
    }
    return false;
}
bool Modules::Events(uint32_t n, uint32_t& v)
{
    if (n == 4) // (attributes, option, bits)
    {
        Event e;
        e.attr = Word(A(0)), e.option = Word(A(0) + 4), e.first = e.bits = Word(A(0) + 8);
        v = NewOf(events_, e), v = v ? v : (uint32_t)NO_MEMORY;
        return true;
    }
    const uint32_t id = A(0);
    if (n < 15 && (id >= events_.size() || !events_[id].used))
        return v = (uint32_t)BAD_EVENT, true;
    switch (n)
    {
    case 5:
        events_[id].used = false;
        for (uint32_t t = 1; t < threads_.size(); t++)
            if ((threads_[t].status & WAIT) && threads_[t].why == EVENT && threads_[t].id == id)
                MakeReady(t, (uint32_t)DELETED);
        return true;
    case 6: case 7: v = (uint32_t)SetEvent(id, A(1)); return true;
    case 8: case 9: events_[id].bits &= A(1); return true;
    case 10: case 11: // (number, bits, how, where the bits go)
    {
        const uint32_t bits = A(1), mode = A(2), to = A(3), me = current_;
        uint32_t seen = 0;
        if (!bits)
            v = (uint32_t)-423;
        else if (Matches(events_[id], bits, mode, seen))
        {
            if (to)
                PutWord(to, seen);
        }
        else if (n == 11)
            v = (uint32_t)-421;
        else if (me && !in_call_)
            Wait(EVENT, id), threads_[me].bits = bits, threads_[me].mode = mode, threads_[me].to = to;
        return true;
    }
    case 13: case 14:
    {
        const Event& e = events_[id];
        const auto waiting = std::count_if(threads_.begin(), threads_.end(), [&](const Thread& t) { return (t.status & WAIT) && t.why == EVENT && t.id == id; });
        const uint32_t w[] = {e.attr, e.option, e.first, e.bits, (uint32_t)waiting};
        for (uint32_t k = 0; k < 5; k++)
            PutWord(A(1) + k * 4, w[k]);
        return true;
    }
    }
    return false;
}
bool Modules::Boxes(uint32_t n, uint32_t& v)
{
    if (n == 4)
    {
        Box b;
        b.attr = Word(A(0)), b.option = Word(A(0) + 4);
        v = NewOf(boxes_, b), v = v ? v : (uint32_t)NO_MEMORY;
        return true;
    }
    const uint32_t id = n == 8 || n == 9 ? A(1) : A(0);
    if (n < 13 && (id >= boxes_.size() || !boxes_[id].used))
        return v = (uint32_t)BAD_BOX, true;
    Box& b = boxes_[n < 13 ? id : 0];
    switch (n)
    {
    case 5:
        b = {};
        for (uint32_t t = 1; t < threads_.size(); t++)
            if ((threads_[t].status & WAIT) && threads_[t].why == MESSAGE && threads_[t].id == id)
                MakeReady(t, (uint32_t)DELETED);
        return true;
    case 6: case 7: // send: the message is a place in memory; its first word is the box's, then its priority
    {
        uint32_t t = 0;
        if (FirstWaiting(MESSAGE, id, b.attr & 1, t))
            return PutWord(threads_[t].to, A(1)), MakeReady(t), true;
        if (b.messages.size() >= 65536)
            return v = (uint32_t)NO_MEMORY, true;
        auto at = b.messages.end();
        if (b.attr & 4) // by the messages' own priority
            at = std::find_if(b.messages.begin(), b.messages.end(), [&](uint32_t m) { return Byte(m + 4) > Byte(A(1) + 4); });
        b.messages.insert(at, A(1));
        return true;
    }
    case 8: case 9: // take one (where it goes, box)
        if (!b.messages.empty())
            PutWord(A(0), b.messages.front()), b.messages.pop_front();
        else if (n == 9)
            v = (uint32_t)-424;
        else if (const uint32_t me = current_; me && !in_call_)
            Wait(MESSAGE, id), threads_[me].to = A(0);
        return true;
    case 11: case 12:
    {
        const uint32_t w[] = {b.attr, b.option, 0, (uint32_t)b.messages.size(), b.messages.empty() ? 0 : b.messages.front(), 0, 0};
        for (uint32_t k = 0; k < 7; k++)
            PutWord(A(1) + k * 4, w[k]);
        return true;
    }
    }
    return false;
}
uint32_t Modules::TakeFrom(Pool& p, uint32_t size)
{
    size = p.block ? p.block : (std::max(size, 1u) + 7) & ~7u;
    uint32_t at = 0;
    for (const auto& [where, taken] : p.taken)
    {
        if (where - at >= size)
            break;
        at = where + taken;
    }
    if (size > p.size || at > p.size - size)
        return 0;
    p.taken[at] = size;
    return p.at + at;
}
void Modules::TryPools(uint32_t id, Why why)
{
    for (uint32_t t = 0; FirstWaiting(why, id, pools_[id].attr & 1, t);)
    {
        const uint32_t at = TakeFrom(pools_[id], threads_[t].bits);
        if (!at)
            return;
        MakeReady(t, at);
    }
}
bool Modules::Pools(uint32_t n, uint32_t& v, bool equal)
{
    if (n == 4) // (attributes, option, size) or (attributes, option, size of each, how many)
    {
        Pool p;
        p.attr = Word(A(0)), p.option = Word(A(0) + 4), p.size = Word(A(0) + 8);
        if (equal)
            p.block = (std::min(p.size, Processor::RAM) + 3) & ~3u, p.size = (uint32_t)std::min<uint64_t>((uint64_t)p.block * Word(A(0) + 12), Processor::RAM);
        p.at = p.size ? side_.Take(p.size, p.attr & 0x200 ? 1 : 0, 0) : 0;
        v = p.at ? NewOf(pools_, p) : 0;
        if (!v)
            side_.Give(p.at), v = (uint32_t)NO_MEMORY;
        return true;
    }
    const uint32_t id = A(0);
    const Why why = equal ? BLOCKS : POOL;
    if (n < 13 && (id >= pools_.size() || !pools_[id].used || (pools_[id].block != 0) != equal))
        return v = (uint32_t)(equal ? -412 : BAD_POOL), true;
    switch (n)
    {
    case 5:
        side_.Give(pools_[id].at), pools_[id] = {};
        for (uint32_t t = 1; t < threads_.size(); t++)
            if ((threads_[t].status & WAIT) && threads_[t].why == why && threads_[t].id == id)
                MakeReady(t, (uint32_t)DELETED);
        return true;
    case 6: case 7: case 8:
        v = TakeFrom(pools_[id], A(1));
        if (!v && n == 6 && current_ && !in_call_)
        {
            const uint32_t me = current_, size = A(1);
            Wait(why, id), threads_[me].bits = size;
        }
        return true;
    case 9: case 10:
        v = pools_[id].taken.erase(A(1) - pools_[id].at) ? 0 : (uint32_t)-426;
        TryPools(id, why);
        return true;
    case 11: case 12:
    {
        const Pool& p = pools_[id];
        uint32_t taken = 0;
        for (const auto& t : p.taken)
            taken += t.second;
        const uint32_t w[] = {p.attr, p.option, equal ? p.block : p.size, equal ? p.size / p.block : p.size - taken, equal ? (p.size - taken) / p.block : 0, 0, 0, 0};
        for (uint32_t k = 0; k < 8; k++)
            PutWord(A(1) + k * 4, w[k]);
        return true;
    }
    }
    return false;
}

// --- interrupts, timers, the pause between pictures ---
bool Modules::Interrupts(uint32_t n, uint32_t& v)
{
    uint32_t& status = cpu_->s.cop0[MIPS_C0_STATUS];
    const int line = (int)(A(0) & 63);
    switch (n)
    {
    case 4: // (line, mode, function, argument)
        if (handlers_.contains(line))
            return v = (uint32_t)-104, true;
        handlers_[line] = {A(2), A(3), cpu_->s.r[28]};
        return true;
    case 5:
        v = handlers_.erase(line) ? 0 : (uint32_t)-105;
        return true;
    case 6:
        line_on_ |= 1ull << line;
        if (line_waits_ >> line & 1)
            Interrupt(line);
        return true;
    case 7:
        v = line_on_ >> line & 1 ? 0 : (uint32_t)-103;
        if (A(1))
            PutWord(A(1), v ? v : (uint32_t)line);
        line_on_ &= ~(1ull << line);
        line_waits_ &= ~(1ull << line);
        return true;
    case 8: v = status & 1 ? 0 : (uint32_t)-102, status &= ~1u; return true;
    case 9: status |= in_call_ ? 0 : 1; return true;
    case 17:
        v = status & 1 ? 0 : (uint32_t)-102;
        if (A(0))
            PutWord(A(0), status & 1);
        status &= ~1u;
        return true;
    case 18: status = (status & ~1u) | (A(0) && !in_call_ ? 1 : 0); return true;
    case 23: v = in_call_; return true;
    case 24: v = cpu_->s.r[31] != 0; return true;
    }
    return false;
}
bool Modules::Timers(uint32_t n, uint32_t& v)
{
    constexpr struct { uint32_t sources, bits, scale; } KINDS[6] = {{0xB, 16, 1}, {0xD, 16, 1}, {1, 16, 8}, {5, 32, 1}, {1, 32, 256}, {1, 32, 256}};
    constexpr uint32_t LINES[6] = {4, 5, 6, 14, 15, 16};
    if (n == 4) // (clock, bits, how slow): the plainest that can do it
    {
        v = (uint32_t)-150;
        for (int k = 5; k >= 0; k--)
            if (!timers_[k].taken && (KINDS[k].sources & A(0)) && KINDS[k].bits == A(1) && KINDS[k].scale >= A(2))
            {
                timers_[k] = {}, timers_[k].taken = true, timers_[k].source = A(0), timers_[k].scale = std::max(A(2), 1u);
                return v = (uint32_t)k + 1, true;
            }
        return true;
    }
    if (n == 5)
        return true;
    if (A(0) < 1 || A(0) > 6 || !timers_[A(0) - 1].taken)
        return v = (uint32_t)-151, true;
    Timer& t = timers_[A(0) - 1];
    const auto stop = [&] { t.held = TimerCount(t), t.since = cpu_->s.cycles, t.runs = false; };
    switch (n)
    {
    case 6: t = {}; return true;
    case 7: WriteChip((A(0) < 4 ? 0x1F801100 : 0x1F801480 - 0x30) + (A(0) - 1) * 16 + 4, A(1), 4); return true;
    case 8: v = t.mode, t.mode &= ~0x1800u; return true;
    case 9: TimerSet(t, A(1)); return true;
    case 10: v = TimerCount(t); return true;
    case 11: TimerSet(t, TimerCount(t)), t.target = A(0) < 4 ? A(1) & 0xFFFF : A(1); return true;
    case 12: v = t.target; return true;
    case 16: v = LINES[A(0) - 1]; return true;
    case 20: t.target = A(0) < 4 ? A(1) & 0xFFFF : A(1), t.at_target = {A(2), A(3), cpu_->s.r[28]}; return true;
    case 21: t.at_end = {A(1), A(2), cpu_->s.r[28]}; return true;
    case 22: t.source = A(1), t.scale = std::max(A(3), 1u); return true; // (gates, A(2), aren't here)
    case 23: t.mode |= t.at_target.func ? 8 : 0, t.runs = true, TimerSet(t, 0); return true;
    case 24: stop(); return true;
    }
    return false;
}
bool Modules::PicturePause(uint32_t n, uint32_t& v)
{
    switch (n)
    {
    case 4: case 6: Wait(PICTURE_BEGIN); return true;
    case 5: case 7: Wait(PICTURE_END); return true;
    case 8: // (begin or end, order, function, argument)
        if (picture_handlers_.size() >= 64)
            return v = (uint32_t)NO_MEMORY, true;
        picture_handlers_.push_back({A(0), A(1), A(2), A(3), cpu_->s.r[28]});
        std::stable_sort(picture_handlers_.begin(), picture_handlers_.end(), [](const PictureHandler& a, const PictureHandler& b) { return a.priority < b.priority; });
        return true;
    case 9:
        v = std::erase_if(picture_handlers_, [&](const PictureHandler& h) { return h.end == A(0) && h.func == A(1); }) ? 0 : (uint32_t)-105;
        return true;
    }
    return false;
}
bool Modules::Transfers(uint32_t n, uint32_t& v)
{
    switch (n)
    {
    case 14: case 16: case 18: transfer_control_[(n - 14) / 2] = A(0); return true;
    case 15: case 17: case 19: v = transfer_control_[(n - 15) / 2]; return true;
    case 33: case 34: case 35: return true; // which channels are on: all
    }
    const uint32_t channel = A(0), at = channel < 7 ? 0x1F801080 + channel * 16 : 0x1F801500 + (channel - 7) * 16;
    if (n == 28 && channel < 13) // (channel, address, words in a piece, pieces, which way)
    {
        WriteChip(at, A(1), 4), WriteChip(at + 4, A(3) << 16 | (A(2) & 0xFFFF), 4), transfers_[channel].control = A(4) & 1;
        return v = 1, true;
    }
    if (n == 32 && channel < 13)
        return WriteChip(at + 8, 0x01000200 | (transfers_[channel].control & 1), 4), true;
    return false;
}

// --- texts and memory (the C library's functions) ---
std::string Modules::Format(uint32_t format, const std::function<uint32_t()>& next) const
{
    std::string out;
    for (uint32_t at = format, count = 0; count < MOST_TEXT && out.size() < 4096; count++)
    {
        const char c = (char)Byte(at++);
        if (!c)
            break;
        if (c != '%')
        {
            out += c;
            continue;
        }
        std::string flags = "%";
        int width = 0, places = -1;
        char k = (char)Byte(at++);
        for (; k && std::strchr("-+ #0", k); k = (char)Byte(at++))
            flags += k;
        if (k == '*')
            width = (int32_t)next(), k = (char)Byte(at++);
        else
            for (; k >= '0' && k <= '9'; k = (char)Byte(at++))
                width = std::min(width * 10 + k - '0', 1000);
        if (k == '.')
        {
            places = 0, k = (char)Byte(at++);
            if (k == '*')
                places = (int32_t)next(), k = (char)Byte(at++);
            else
                for (; k >= '0' && k <= '9'; k = (char)Byte(at++))
                    places = std::min(places * 10 + k - '0', 1000);
        }
        for (; k == 'l' || k == 'h'; k = (char)Byte(at++))
            ;
        width = std::clamp(width, -1000, 1000), places = std::clamp(places, -1, 1000);
        char t[2100];
        const std::string head = flags + "*.*";
        if (k == 'd' || k == 'i')
            std::snprintf(t, sizeof t, (head + "d").c_str(), width, places, (int)next());
        else if (k == 'u' || k == 'x' || k == 'X' || k == 'o')
            std::snprintf(t, sizeof t, (head + k).c_str(), width, places, next());
        else if (k == 'p')
            std::snprintf(t, sizeof t, "%08x", next());
        else if (k == 'c')
            t[0] = (char)next(), t[1] = 0;
        else if (k == 's')
            std::snprintf(t, sizeof t, (head + "s").c_str(), width, places, TextAt(next(), MOST_TEXT).c_str());
        else if (k == '%')
            t[0] = '%', t[1] = 0;
        else if (!k)
            break;
        else
            t[0] = k, t[1] = 0;
        out += t;
    }
    return out;
}
bool Modules::Print(uint32_t n, uint32_t& v)
{
    if (n != 4 && n != 7) // printf, puts
        return false;
    int k = 1;
    const std::string t = n == 7 ? TextAt(A(0), MOST_TEXT) + "\n" : Format(A(0), [&] { return A(k++); });
    if (side_.print)
        side_.print(t);
    v = (uint32_t)t.size();
    return true;
}
bool Modules::Texts(uint32_t n, uint32_t& v)
{
    const uint32_t a = A(0), b = A(1), c = A(2);
    const auto length = [&](uint32_t at) { uint32_t k = 0; while (k < Processor::RAM && Byte(at + k)) k++; return k; };
    const auto put = [&](uint32_t to, const std::string& t) { for (uint32_t k = 0; k <= t.size(); k++) PutByte(to + k, k < t.size() ? (uint8_t)t[k] : 0); };
    const uint32_t most = std::min(c, Processor::RAM);
    const auto copy = [&](uint32_t to, uint32_t from, uint32_t size) { // also when they overlap
        size = std::min(size, Processor::RAM);
        std::vector<uint8_t> d(size);
        for (uint32_t k = 0; k < size; k++)
            d[k] = Byte(from + k);
        for (uint32_t k = 0; k < size; k++)
            PutByte(to + k, d[k]);
    };
    const auto compare = [&](uint32_t size, bool text) {
        for (uint32_t k = 0; k < size; k++)
            if (const int d = (int)Byte(a + k) - (int)Byte(b + k); d || (text && !Byte(a + k)))
                return (uint32_t)d;
        return 0u;
    };
    // What a letter is: 1 capital, 2 small, 4 digit, 8 space, 16 mark, 32 control, 64 a to f, 128 blank.
    const auto kind = [](uint32_t x) -> uint8_t {
        return x >= 'A' && x <= 'Z' ? (x <= 'F' ? 0x41 : 1) : x >= 'a' && x <= 'z' ? (x <= 'f' ? 0x42 : 2) : x >= '0' && x <= '9' ? 4 : x == ' ' ? 0x88 : x >= 9 && x <= 13 ? 0x28 : x < 32 || x == 127 ? 0x20 : x < 127 ? 0x10 : 0;
    };
    const auto number = [&](bool sign) { // (text, where its end goes, base)
        uint32_t at = a, base = c, value = 0;
        if (base == 1 || base > 36) // no such base: no number (and what isn't a digit must never count as one)
        {
            if (b)
                PutWord(b, a);
            return 0u;
        }
        while (kind(Byte(at)) & 8)
            at++;
        const bool minus = Byte(at) == '-';
        at += minus || Byte(at) == '+';
        if ((base == 0 || base == 16) && Byte(at) == '0' && (Byte(at + 1) | 32) == 'x')
            at += 2, base = 16;
        base = base ? base : Byte(at) == '0' ? 8 : 10;
        const uint32_t first = at;
        for (;; at++)
        {
            const uint8_t x = Byte(at);
            const uint32_t d = x >= '0' && x <= '9' ? x - '0' : (x | 32) >= 'a' && (x | 32) <= 'z' ? (x | 32) - 'a' + 10u : 99;
            if (d >= base)
                break;
            value = value * base + d;
        }
        if (b)
            PutWord(b, at == first ? a : at);
        (void)sign;
        return minus ? 0u - value : value;
    };
    MipsState& s = cpu_->s;
    switch (n)
    {
    case 4: // setjmp: s0 to s7, sp, fp, ra, gp
    {
        const int regs[12] = {31, 29, 30, 16, 17, 18, 19, 20, 21, 22, 23, 28};
        for (uint32_t k = 0; k < 12; k++)
            PutWord(a + k * 4, s.r[regs[k]]);
        return true;
    }
    case 5: // longjmp
    {
        const int regs[12] = {31, 29, 30, 16, 17, 18, 19, 20, 21, 22, 23, 28};
        for (uint32_t k = 0; k < 12; k++)
            s.r[regs[k]] = Word(a + k * 4);
        s.pc = s.r[31], s.npc = s.pc + 4;
        return v = b, true;
    }
    case 6: v = kind(a & 0xFF) & 2 ? a - 32 : a; return true;
    case 7: v = kind(a & 0xFF) & 1 ? a + 32 : a; return true;
    case 8: v = kind(a & 0xFF); return true;
    case 9: // the table of it
        for (uint32_t k = 0; k < 256; k++)
            PutByte(LETTERS + k, kind(k));
        return v = LETTERS, true;
    case 10: // memchr
        for (uint32_t k = 0; k < most && !v; k++)
            v = Byte(a + k) == (uint8_t)b ? a + k : 0;
        return true;
    case 11: case 15: v = compare(most, false); return true;
    case 12: case 13: copy(a, b, c); return v = a, true;
    case 14:
        for (uint32_t k = 0; k < most; k++)
            PutByte(a + k, (uint8_t)b);
        return v = a, true;
    case 16: copy(b, a, c); return true;
    case 17:
        for (uint32_t k = 0; k < std::min(b, Processor::RAM); k++)
            PutByte(a + k, 0);
        return true;
    case 19:
    {
        int k = 2;
        const std::string t = Format(b, [&] { return A(k++); });
        put(a, t);
        return v = (uint32_t)t.size(), true;
    }
    case 42: // vsprintf (to, format, list)
    {
        uint32_t at = c;
        const std::string t = Format(b, [&] { return at += 4, Word(at - 4); });
        put(a, t);
        return v = (uint32_t)t.size(), true;
    }
    case 20: copy(a + length(a), b, length(b) + 1); return v = a, true;
    case 21: case 25:
        for (uint32_t k = 0, end = length(a); k <= end && !v; k++)
            v = Byte(a + k) == (uint8_t)b ? a + k : 0;
        return true;
    case 22: v = compare(Processor::RAM, true); return true;
    case 23: copy(a, b, length(b) + 1); return v = a, true;
    case 27: v = length(a); return true;
    case 28: // strncat
    {
        const uint32_t size = std::min(length(b), most), end = a + length(a);
        copy(end, b, size), PutByte(end + size, 0);
        return v = a, true;
    }
    case 29: v = compare(most, true); return true;
    case 30:
        for (uint32_t k = 0, end = 0; k < most; k++)
        {
            const uint8_t x = end ? 0 : Byte(b + k);
            end |= !x, PutByte(a + k, x);
        }
        return v = a, true;
    case 32: case 26:
        for (uint32_t k = length(a) + 1; k-- > 0 && !v;)
            v = Byte(a + k) == (uint8_t)b ? a + k : 0;
        return true;
    case 34:
    {
        const std::string in = TextAt(a, 65536), what = TextAt(b, 65536);
        const size_t at = in.find(what);
        return v = at == std::string::npos ? 0 : a + (uint32_t)at, true;
    }
    case 35: // strtok
    {
        const std::string marks = TextAt(b);
        uint32_t at = a ? a : token_;
        while (Byte(at) && marks.find((char)Byte(at)) != std::string::npos)
            at++;
        if (!Byte(at))
            return token_ = at, true;
        v = at;
        while (Byte(at) && marks.find((char)Byte(at)) == std::string::npos)
            at++;
        token_ = Byte(at) ? at + 1 : at;
        PutByte(at, 0);
        return true;
    }
    case 36: case 38: v = number(n == 36); return true;
    case 40: copy(a, b, c); return v = a, true;
    case 41:
        for (uint32_t k = 0; k < most / 4; k++)
            PutWord(a + k * 4, b);
        return v = a, true;
    }
    return false;
}

// --- files ---
bool Modules::Files(uint32_t n, uint32_t& v)
{
    // The same files the main program sees; only what is read goes to this side's memory.
    std::vector<uint8_t> a(0x4000);
    const auto name = [&](uint32_t word, uint32_t at) { const std::string t = TextAt(at, 255); std::memcpy(&a[word * 4], t.c_str(), t.size() + 1); };
    const auto call = [&](uint32_t function) {
        const auto write = std::exchange(side_.write_main, [this](uint32_t to, const void* in, uint32_t size) {
            if ((to & 0x1FFFFFFF) > Processor::RAM || size > Processor::RAM - (to & 0x1FFFFFFF))
                return false;
            return std::memcpy(cpu_->ram + (to & 0x1FFFFFFF), in, size), true;
        });
        const auto read = std::exchange(side_.read_main, [this](uint32_t from, void* out, uint32_t size) {
            if ((from & 0x1FFFFFFF) > Processor::RAM || size > Processor::RAM - (from & 0x1FFFFFFF))
                return false;
            return std::memcpy(out, cpu_->ram + (from & 0x1FFFFFFF), size), true;
        });
        side_.Files(function, a, (uint32_t)a.size());
        side_.write_main = write, side_.read_main = read;
        v = U(a, 0);
        return true;
    };
    switch (n)
    {
    case 4: Set(a, 0, A(1)), name(1, A(0)); return call(0);
    case 5: Set(a, 0, A(0)); return call(1);
    case 6: Set(a, 0, A(0)), Set(a, 1, A(1)), Set(a, 2, A(2)); return call(2);
    case 7: Set(a, 0, A(0)), Set(a, 1, A(1)), Set(a, 2, A(2)); return call(3);
    case 8: Set(a, 0, A(0)), Set(a, 1, A(1)), Set(a, 2, A(2)); return call(4);
    case 10: name(0, A(0)); return call(6);
    case 11: name(0, A(0)); return call(7);
    case 12: name(0, A(0)); return call(8);
    case 13: name(0, A(0)); return call(9);
    case 14: Set(a, 0, A(0)); return call(10);
    case 15: Set(a, 0, A(0)), Set(a, 1, A(1)); return call(11);
    case 16: Set(a, 0, A(1)), name(1, A(0)); return call(12);
    case 20: // a device of the module's own: names of it can't be opened yet
        side_.Miss("a device a module brings: " + TextAt(Word(A(0)), 32));
        return true;
    case 21: return true;
    }
    return false;
}

// --- the wire ---
void Modules::SendPacket(uint32_t at, uint32_t size)
{
    std::vector<uint32_t> w(std::clamp((size + 3) / 4, 4u, 32u));
    for (uint32_t k = 0; k < w.size(); k++)
        w[k] = Word(at + k * 4);
    Post(std::move(w));
}
void Modules::Post(std::vector<uint32_t> packet) // to the main processor; nobody may fill its queue without end
{
    side_.flooded = side_.flooded || side_.to_main.size() >= 1024;
    if (!side_.flooded)
        side_.to_main.push_back(std::move(packet));
}
void Modules::SendDma(uint32_t list, uint32_t count)
{
    for (uint32_t k = 0; k < std::min(count, 32u); k++)
    {
        const uint32_t from = Word(list + k * 16) & 0x1FFFFFFF, to = Word(list + k * 16 + 4), size = Word(list + k * 16 + 8), how = Word(list + k * 16 + 12);
        if (how & 4) // and tell it: it is a packet
            SendPacket(from, size);
        else if (from < Processor::RAM && size <= Processor::RAM - from && size && side_.write_main)
            side_.write_main(to, cpu_->ram + from, (size + 15) & ~15u && size + 15 <= Processor::RAM - from ? (size + 15) & ~15u : size);
    }
}
bool Modules::Wire(uint32_t n, uint32_t& v)
{
    switch (n)
    {
    case 4: case 5: case 6: return true;
    case 7: SendDma(A(0), A(1)); return v = 1, true;
    case 8: v = ~0u; return true; // that transfer is through
    case 10: case 11: case 12: case 13: case 14: case 15: case 16: case 17: case 18: case 19: case 20: case 21: case 22: case 23: case 24: case 25: case 26: case 27: case 28:
        return false; // (the wire's registers: the library's functions stand for them)
    case 29: v = 1; return true;
    case 32: // the same as 7, then a function(argument) is called
        SendDma(A(0), A(1)), CallBack(A(2), cpu_->s.r[28], A(3));
        return v = 1, true;
    }
    return false;
}
bool Modules::Commands(uint32_t n, uint32_t& v)
{
    const auto send = [&](uint32_t what, std::vector<uint32_t> words) {
        words.insert(words.begin(), {(uint32_t)(16 + words.size() * 4), 0, what, 0});
        Post(std::move(words));
    };
    MipsState& s = cpu_->s;
    switch (n)
    {
    case 4: case 5: return true; // begin, end
    case 6: v = A(0) < 32 ? registers_[A(0)] : 0; return true;
    case 7:
        if (A(0) < 32)
            registers_[A(0)] = A(1);
        return true;
    case 8: v = std::exchange(listener_table_, A(0)); return true; // (its table for handlers: they are kept here)
    case 9: return true;
    case 10:
        if (listeners_.size() < MOST_OF_EACH || listeners_.contains(A(0)))
            listeners_[A(0)] = {A(1), A(2), s.r[28]};
        return true;
    case 11: listeners_.erase(A(0)); return true;
    case 12: case 13: case 28: case 29: // (what, packet, its size, data, where it goes, how much; then a function and its argument)
    {
        const uint32_t packet = A(1), size = A(2);
        PutWord(packet, (size & 0xFF) | A(5) << 8), PutWord(packet + 4, A(4)), PutWord(packet + 8, A(0));
        if (const uint32_t from = A(3) & 0x1FFFFFFF; A(5) && from < Processor::RAM && A(5) <= Processor::RAM - from && side_.write_main)
            side_.write_main(A(4), cpu_->ram + from, A(5));
        SendPacket(packet, size);
        if (n >= 28)
            CallBack(A(6), s.r[28], A(7));
        return v = 1, true;
    }
    case 14: return true;
    case 15: // find a service of the main program's (its client data, number, how)
    {
        const uint32_t client = A(0);
        PutWord(client, 1), PutWord(client + 36, 0); // under way; no server yet
        send(BIND, {0, client, 1, client, A(1)});
        if (!(A(2) & 1))
        {
            const uint32_t me = current_;
            Wait(SEMAPHORE, 0x80000000 | client), PutWord(client + 8, me);
        }
        else
            PutWord(client + 8, 0);
        return true;
    }
    case 16: // call it (client, number, how, data, size, answer, its size, function at the end, argument)
    {
        const uint32_t client = A(0), from = A(3) & 0x1FFFFFFF, size = A(4);
        PutWord(client, 1), PutWord(client + 28, A(7)), PutWord(client + 32, A(8)), PutWord(client + 8, 0);
        if (size && from < Processor::RAM && size <= Processor::RAM - from && side_.write_main)
            side_.write_main(Word(client + 20), cpu_->ram + from, size);
        send(CALL, {0, client, 1, client, A(1), size, A(5), A(6), 1, Word(client + 36)});
        if (!(A(2) & 1))
        {
            const uint32_t me = current_;
            Wait(SEMAPHORE, 0x80000000 | client), PutWord(client + 8, me);
        }
        return true;
    }
    case 17: // a service (server data, number, function, buffer, function to break off, its buffer, queue)
    {
        const uint32_t server = A(0);
        const uint32_t w[17] = {A(1), A(2), A(3), 0, A(4), A(5), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, A(6)};
        for (uint32_t k = 0; k < 17; k++)
            PutWord(server + k * 4, w[k]);
        std::erase_if(servers_, [&](const Server& x) { return x.at == server; });
        if (servers_.size() < MOST_OF_EACH)
            servers_.push_back({A(1), server});
        if (A(6))
            PutWord(A(6) + 12, server);
        return true;
    }
    case 18: v = Word(A(0)) != 0; return true; // is a call still under way?
    case 19: // a queue (its data, the thread that serves)
    {
        const uint32_t w[6] = {A(1), 0, 0, 0, 0, 0};
        for (uint32_t k = 0; k < 6; k++)
            PutWord(A(0) + k * 4, w[k]);
        requests_.erase(A(0));
        return true;
    }
    case 20: // the next request
    {
        const auto q = requests_.find(A(0));
        if (q == requests_.end() || q->second.empty())
            return v = 0, true;
        const std::vector<uint32_t> w = q->second.front();
        q->second.pop_front();
        const uint32_t server = w[13];
        PutWord(server + 12, w[9]), PutWord(server + 28, w[7]), PutWord(server + 32, w[5]), PutWord(server + 36, w[8]), PutWord(server + 40, w[10]), PutWord(server + 44, w[11]), PutWord(server + 48, w[12]), PutWord(server + 52, w[4]);
        served_[server] = w;
        return v = server, true;
    }
    case 21: s.pc = STUB_SERVE, s.npc = s.pc + 4; return v = 0, true;                   // serve it
    case 22: s.r[31] = STUB_THREAD_END, s.pc = STUB_LOOP, s.npc = s.pc + 4; return true; // serve for ever
    case 23: // memory of the main processor's (request data, from, to, size, how)
    {
        std::vector<uint8_t> d(std::min(A(3), Processor::RAM));
        const uint32_t to = A(2) & 0x1FFFFFFF;
        if (side_.read_main && to < Processor::RAM && d.size() <= Processor::RAM - to && side_.read_main(A(1), d.data(), (uint32_t)d.size()))
            std::memcpy(cpu_->ram + to, d.data(), d.size());
        else
            v = ~0u;
        PutWord(A(0), 0); // through
        return true;
    }
    case 24: v = std::erase_if(servers_, [&](const Server& x) { return x.at == A(0); }) ? A(0) : 0; return true;
    case 25: requests_.erase(A(0)); return v = A(0), true;
    }
    return false;
}
bool Modules::Serves(uint32_t service, uint32_t* server, uint32_t* buffer, uint32_t* other) const
{
    for (const Server& s : servers_)
        if (s.service == service)
            return *server = s.at, *buffer = Word(s.at + 8), *other = Word(s.at + 20), true;
    return false;
}
bool Modules::Request(const uint32_t* w)
{
    const auto s = std::find_if(servers_.begin(), servers_.end(), [&](const Server& x) { return x.at == w[13]; });
    if (s == servers_.end())
        return false;
    const uint32_t queue = Word(s->at + 64);
    auto& q = requests_[queue];
    if (q.size() >= 256)
        return side_.flooded = true, true;
    q.emplace_back(w, w + 16);
    Wake(Word(queue));
    return true;
}
bool Modules::Command(uint32_t at)
{
    const uint32_t what = Word(at + 8);
    if (what == 0x80000001) // a register of the library's
    {
        if (const uint32_t n = Word(at + 16); n < 32)
            registers_[n] = Word(at + 20);
        return true;
    }
    const auto l = listeners_.find(what);
    if (l == listeners_.end())
        return false;
    const uint32_t to = LISTEN_PACKETS + (packet_slot_++ & 15) * 128; // (the place it came to is used again by the next one)
    for (uint32_t k = 0; k < 128; k += 4)
        PutWord(to + k, Word(at + k));
    CallBack(l->second.func, l->second.gp, to, l->second.arg);
    return true;
}
void Modules::Ended(const uint32_t* w)
{
    const uint32_t client = w[7];
    if (w[8] == BIND)
        PutWord(client + 36, w[9]), PutWord(client + 20, w[10]), PutWord(client + 24, w[11]);
    else if (const uint32_t func = Word(client + 28))
        CallBack(func, cpu_->s.r[28], Word(client + 32));
    PutWord(client, 0);
    if (const uint32_t t = Word(client + 8); t && t < threads_.size() && threads_[t].why == SEMAPHORE && threads_[t].id == (0x80000000 | client))
        MakeReady(t);
}

// --- the drive ---
uint32_t Modules::StartDrive(uint32_t reason, int64_t cycles)
{
    drive_reason_ = reason, drive_due_ = cpu_->s.cycles + std::max<int64_t>(cycles, 1);
    return 1;
}
bool Modules::Drive(uint32_t n, uint32_t& v)
{
    // A DVD at four times its speed: 5.3 MB a second, and some time to get there.
    constexpr int64_t SECTOR = CYCLES_A_SECOND / 2600, SEEK = CYCLES_A_SECOND / 100;
    enum : uint32_t { READ = 1, SEEKED = 4, STANDBY = 5, STOPPED = 6, RESTED = 7 };
    switch (n)
    {
    case 4: return v = 1, true;
    case 5: case 7: case 15: case 38: // turn, go to a sector, stand still, rest
        if (drive_due_)
            return v = 0, true;
        return v = StartDrive(n == 5 ? STANDBY : n == 7 ? SEEKED : n == 15 ? STOPPED : RESTED, n == 7 ? SEEK : SECTOR), true;
    case 6: // (sector, how many, where to, how)
    {
        if (drive_due_)
            return v = 0, true;
        const uint32_t form = A(3) ? Byte(A(3) + 2) : 0;
        drive_error_ = side_.DiscToMemory(A(0), A(1), A(2) & 0x1FFFFFFF, form < 3 ? form : 0, true);
        const bool on = A(0) == stream_at_; // it goes on where it was: no way to go
        stream_at_ = A(0) + A(1);
        return v = StartDrive(READ, SECTOR * std::max(A(1), 1u) + (on ? 0 : SEEK)), true;
    }
    case 8: v = drive_error_; return true;
    case 10: case 84: // where is a file: sector, size, name (16), date (8)
    {
        DiscFile f;
        std::string path = TextAt(A(1));
        if (!side_.disc || side_.FindOnDisc(path.substr(path.find(':') + 1), f) != 0)
            return v = 0, true;
        const std::string name = f.folder ? f.name : f.name + ";1";
        PutWord(A(0), (uint32_t)f.sector), PutWord(A(0) + 4, f.size);
        for (uint32_t k = 0; k < 24; k++)
            PutByte(A(0) + 8 + k, k < std::min<size_t>(name.size(), 15) ? (uint8_t)name[k] : 0);
        return v = 1, true;
    }
    case 11: // wait for it (even), or is it busy (odd)?
        if (A(0) & 1)
            v = drive_due_ != 0;
        else if (drive_due_)
            Wait(DRIVE);
        return true;
    case 12: { std::vector<uint8_t> a(64); side_.Drive(Side::S_DRIVE_SYSTEM, 3, a, 0); return v = U(a, 0), true; }
    case 13: v = drive_due_ ? 6 : side_.disc ? 2 : 6; return true;
    case 14:
        if (A(1))
            PutWord(A(1), 0);
        return v = 1, true;
    case 24: { std::vector<uint8_t> a(64); side_.Drive(Side::S_DRIVE_SYSTEM, 1, a, 0); for (uint32_t k = 0; k < 8; k++) PutByte(A(0) + k, a[4 + k]); return v = 1, true; }
    case 28: v = drive_due_ ? 6 : 0x0A; return true;
    case 37: v = std::exchange(drive_callback_, A(0)), drive_callback_gp_ = cpu_->s.r[28]; return true;
    case 39: drive_due_ = drive_due_ ? cpu_->s.cycles : 0; return v = 1, true; // break off
    case 44: v = drive_due_ && drive_reason_ == READ ? 2048 : 0; return true;
    // A film or a song, read bit by bit: every sector is there when it is asked for.
    case 56: stream_store_ = A(0); return v = 1, true;
    case 57:
        drive_error_ = side_.DiscToMemory(stream_at_, A(0), A(1) & 0x1FFFFFFF, 0, true);
        if (A(3))
            PutWord(A(3), drive_error_);
        stream_at_ += drive_error_ ? 0 : A(0);
        return v = drive_error_ ? 0 : A(0), true;
    case 58: case 59: case 77: stream_at_ = A(0); return v = 1, true;
    case 60: v = stream_store_; return true;
    case 61: case 62: case 67: case 68: return v = 1, true;
    case 75: return v = 1, true;
    case 83: PutWord(A(0), 0), PutWord(A(1), 0); return v = 1, true;
    }
    return false;
}
} // namespace iop
