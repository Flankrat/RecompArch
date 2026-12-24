// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>

// The guest clocks of a console with several processor cores, and who may go on when.
//
// Each core has a clock of its own that counts what it has done (cycles, from the instructions its
// code went through), never the PC's time: what a game sees depends on the game alone, not on how
// fast or how busy the PC is. The core that is furthest behind goes next. That one rule serves both
// ways of running the cores:
//   taking turns   one host thread, Next(): the same game with the same input runs exactly the same
//                  every time (the hash shows it), so a fault can be repeated
//   side by side   one host thread per core, MayStart / MayGoOn / EventDue: no core gets further
//                  ahead of the slowest one than `window`
// A core with nothing to do has no say in the others' pace. Its clock jumps to the moment its next
// thread can start: for a thread another core woke that is `wakeDelay` after the wake-up, as on the
// console, where the starter of a thread always gets a little further before the thread begins. From
// the wake-up on, the others wait for that core as for a busy one: its host thread may take long to
// get going on a busy PC, and the game must not see that.
//
// Nothing here starts a thread, takes a lock or knows a console; the scheduler that uses it says which
// core is busy and when an idle one could start. Everything is written under that scheduler's lock but
// a core's own clock; Slowest, Behind, MayGoOn and Event may be read without it.
class CorePace
{
public:
    static constexpr int kMostCores = 8;
    static constexpr uint64_t Never = ~0ull;

    struct Settings
    {
        int cores = 1;
        uint64_t window = 25000;      // side by side: how far one core may be ahead of another, in cycles
        uint64_t slice = 10000;       // taking turns: how long one core goes before the next one's turn
        uint64_t wakeDelay = 1250;    // from a wake-up to the thread's start on another core
        uint64_t seed = 0;            // other than 0: slices of varying length, another order each time
    };

    void Reset(const Settings& settings)
    {
        m_settings = settings;
        for (Core& core : m_cores)
        {
            core.clock = 0;
            core.busy = false;
            core.start = Never;
        }
        m_event = Never;
        m_random = settings.seed;
        m_hash = 0xCBF29CE484222325ull;
        m_decisions = 0;
    }
    const Settings& Get() const { return m_settings; }

    // -- the cores --
    uint64_t Clock(int core) const { return m_cores[core].clock; }
    bool Busy(int core) const { return m_cores[core].busy; }
    void Spend(int core, uint64_t cycles) { m_cores[core].clock.store(m_cores[core].clock.load(std::memory_order_relaxed) + cycles); }
    // The core has a thread to run, from `at` on (a clock never goes back).
    void Begin(int core, uint64_t at)
    {
        m_cores[core].clock = std::max(m_cores[core].clock.load(), at);
        m_cores[core].busy = true;             // (before start goes: Behind must not miss it in between)
        m_cores[core].start = Never;
    }
    void Idle(int core) { m_cores[core].busy = false; }
    // When the idle core could start a thread that is ready for it (Never: there is none).
    void StartAt(int core, uint64_t at) { m_cores[core].start = at == Never ? Never : std::max(at, m_cores[core].clock.load()); }
    uint64_t Start(int core) const { return m_cores[core].start; }
    // When the next alarm, picture or finished host work is due (Never: nothing is).
    void EventAt(uint64_t at) { m_event = at; }
    uint64_t Event() const { return m_event; }

    // The slowest busy core's clock (Never: all are idle), and the same with the idle cores that have
    // something to start
    uint64_t Slowest() const
    {
        uint64_t slowest = Never;
        for (int i = 0; i < m_settings.cores; i++)
            if (m_cores[i].busy) slowest = std::min(slowest, m_cores[i].clock.load());
        return slowest;
    }
    uint64_t Behind() const
    {
        uint64_t behind = Never;
        for (int i = 0; i < m_settings.cores; i++)
            behind = std::min(behind, m_cores[i].busy ? m_cores[i].clock.load() : m_cores[i].start.load());
        return behind;
    }

    // -- taking turns --
    enum class What { Run, Event, Nothing };
    struct Turn { What what; int core; uint64_t at; };
    // What comes first in guest time: the event, or a core (of two at the same time, the first).
    // Nothing: no core has work and nothing will ever give one any.
    Turn Next() const
    {
        Turn turn{ m_event == Never ? What::Nothing : What::Event, -1, m_event };
        for (int i = 0; i < m_settings.cores; i++)
        {
            const uint64_t at = m_cores[i].busy ? m_cores[i].clock.load() : m_cores[i].start.load();
            if (at < turn.at) turn = { What::Run, i, at };
        }
        return turn;
    }
    // How long this turn lasts: up to the slice's end or the next event.
    uint64_t Length(int core)
    {
        uint64_t length = m_settings.slice;
        if (m_settings.seed) length = m_settings.slice / 4 + Random() % (m_settings.slice + 1);
        const uint64_t clock = m_cores[core].clock;
        if (m_event != Never && m_event > clock) length = std::min(length, m_event - clock);
        return std::max<uint64_t>(length, 1);
    }

    // -- side by side --
    // The idle core may start its thread: no busy core is still before that moment (the starter has got
    // that far, too), no other idle core has a thread that starts earlier (its host thread may be slower to
    // wake up, and what that thread does first would be missing), and no event comes first.
    bool MayStart(int core) const
    {
        const uint64_t start = m_cores[core].start;
        if (start == Never || start > Slowest() || start >= m_event) return false;
        for (int i = 0; i < m_settings.cores; i++)
            if (i != core && !m_cores[i].busy && m_cores[i].start < start) return false;
        return true;
    }
    bool EventDue() const
    {
        const uint64_t event = m_event;
        if (event == Never || event > Slowest()) return false;
        for (int i = 0; i < m_settings.cores; i++)
            if (!m_cores[i].busy && m_cores[i].start < event) return false;
        return true;
    }
    // How far the core furthest behind has to be for this busy one to go on
    uint64_t NeededToGoOn(int core) const
    {
        const uint64_t clock = m_cores[core].clock;
        return clock > m_settings.window ? clock - m_settings.window : 0;
    }
    bool MayGoOn(int core) const
    {
        const uint64_t needed = NeededToGoOn(core);
        return Behind() >= needed && m_event >= needed;
    }

    // -- repeating a run --
    // Notes a decision (who runs from when): two runs with the same hash went the same way.
    void Note(uint32_t what, uint32_t who, uint64_t at)
    {
        for (uint64_t value : { (uint64_t)what << 32 | who, at }) m_hash = (m_hash ^ value) * 0x100000001B3ull;
        m_decisions++;
    }
    uint64_t Hash() const { return m_hash; }
    uint64_t Decisions() const { return m_decisions; }
    // splitmix64: its own numbers, the same on every PC
    uint64_t Random()
    {
        uint64_t z = m_random += 0x9E3779B97F4A7C15ull;
        z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ z >> 27) * 0x94D049BB133111EBull;
        return z ^ z >> 31;
    }

private:
    struct alignas(64) Core
    {
        std::atomic<uint64_t> clock{0};
        std::atomic<bool> busy{false};
        std::atomic<uint64_t> start{Never};
    };
    Settings m_settings;
    Core m_cores[kMostCores];
    std::atomic<uint64_t> m_event{Never};
    uint64_t m_random = 0, m_hash = 0, m_decisions = 0;
};
