// SPDX-License-Identifier: GPL-3.0-or-later
// When a console's save memory is written to its file. For consoles whose games write into a memory (a battery, a flash chip), where
// nothing says that a save is complete: only that the memory has been left alone for a while.
//
//   while it runs    once per picture: if (watch.Due(mark)) write. That is after half a second of quiet. Some games use the memory for
//                    their work and never leave it alone: those are written every few seconds, in as long a pause as they make
//   at the end       Stop, a reset, closing the window: watch.Rest(...) runs the console on, unseen and silent, until the memory has
//                    rested, for two seconds at most (SavePatience). A save that is still being written then is not put over the good one
//
// `mark`: a number that changes whenever the memory does. Only this header; the writing itself is platform/save_file.h.
#pragma once

#include <chrono>
#include <cstdint>

// For the player, when Rest says Unfinished
inline const char* const kSaveUnfinished =
    "The game was still saving when it was stopped, for longer than RecompArch waits. That save isn't kept; the one from before it is.";

// How long a write may wait for another program that has the save open (SaveFileOptions::wait_ms). While the game runs: a second, and a
// moment once that didn't help. At the end of a session, running on and this waiting have two seconds together
class SavePatience
{
public:
    void Ending() { m_ending = true, m_until = std::chrono::steady_clock::now() + std::chrono::seconds(2); }
    void GoesOn() { m_ending = false; }   // (it was only a reset)
    int Left() const                      // milliseconds of the two seconds
    {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(m_until - std::chrono::steady_clock::now()).count();
        return left > 0 ? (int)left : 0;
    }
    int Wait(bool failed) const
    {
        const int wait = failed ? 100 : 1000;
        return m_ending && Left() < wait ? Left() : wait;
    }

private:
    bool m_ending = false;
    std::chrono::steady_clock::time_point m_until{};
};

class SaveWatch
{
public:
    static constexpr uint32_t kQuiet = 30;   // pictures without a change until a save counts as complete, in play and at the end alike:
                                             // some games pause for a third of a second in the middle of one

    // Pictures until a memory that never rests is written: the first time, and after that. A long save looks the same at first, so
    // `first` must be longer than any game of this console saves
    SaveWatch(uint32_t first, uint32_t again) : m_first(first), m_again(again) {}

    // The memory is what the file holds
    void Begin(uint64_t mark)
    {
        m_saved = m_seen = mark;
        m_quiet = m_unsaved = 0;
        m_busy = false;
    }
    void Want() { m_saved = m_seen - 1; }              // it isn't, though nothing changed: write it soon
    void Written(uint64_t mark) { m_saved = mark, m_unsaved = 0; }   // mark: from before the memory was read
    bool Changed(uint64_t mark) const { return mark != m_saved; }
    uint32_t Quiet() const { return m_quiet; }         // pictures since the last change

    // Once per picture: is it time to write? (a write that failed is asked for again)
    bool Due(uint64_t mark)
    {
        See(mark);
        if (m_quiet >= kQuiet) m_busy = false;
        if (mark == m_saved) return m_unsaved = 0, false;
        if (!m_unsaved++) m_pause = 0;
        if (m_quiet != kQuiet && (m_unsaved < Longest() || (!Pausing(m_pause) && m_unsaved < Longest() + kPauseWait))) return false;
        m_busy = m_quiet < kQuiet;
        m_gap = m_pause;
        m_unsaved = 0;
        return true;
    }

    enum class End
    {
        Nothing,      // the file has it all
        Write,        // at rest now, or a memory that never is
        Unfinished,   // still being written: not to be put over the good file
    };
    // The end of a session or a reset. (Only play shows that a memory never rests: a fast computer gets through half a minute of the
    // console's time here, and what isn't at rest by then would be half a save all the same.) run(): one more picture, unseen, silent, with no button held
    template <class Mark, class Run>
    End Rest(Mark&& mark, Run&& run, int ms)
    {
        See(mark());
        if (m_seen == m_saved) return End::Nothing;
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (m_quiet < kQuiet && !(m_busy && Pausing(m_gap)))
        {
            if (std::chrono::steady_clock::now() >= until) return m_busy ? End::Write : End::Unfinished;
            run();
            See(mark());
        }
        return m_seen == m_saved ? End::Nothing : End::Write;
    }

private:
    static constexpr uint32_t kPauseWait = 300;   // pictures at most until such a pause comes again

    uint32_t Longest() const { return m_busy ? m_again : m_first; }
    // A program that saves again and again leaves the memory alone longer between two saves than within one. So it is written when a
    // pause is about as long as the longest one lately (0: it makes none)
    bool Pausing(uint32_t longest) const { return m_quiet * 4 >= longest * 3; }
    void See(uint64_t mark)
    {
        m_quiet = mark == m_seen ? m_quiet + 1 : 0;
        m_seen = mark;
        if (m_quiet > m_pause) m_pause = m_quiet;
    }
    uint32_t m_first, m_again, m_quiet = 0, m_unsaved = 0;
    uint32_t m_pause = 0, m_gap = 0;   // the longest pause since the last write, and before it
    uint64_t m_saved = 0, m_seen = 0;
    bool m_busy = false;   // the last write was one of a memory that never rests
};
