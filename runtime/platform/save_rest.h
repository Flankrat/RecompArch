// SPDX-License-Identifier: GPL-3.0-or-later
// When a console's save memory is written to its file. For consoles whose games write into a memory (a battery, a flash chip), where
// nothing says that a save is complete: only that the memory has been left alone for a while.
//
//   while it runs    once per picture: if (watch.Due(mark)) write. That is after half a second of quiet. Some games use the memory for
//                    their work and never leave it alone: those are written every few seconds, in as long a pause as they make
//   at the end       Stop, a reset, closing the window: watch.Rest(...) runs the console on, unseen and silent, until the memory has
//                    rested, for two seconds at most (SavePatience). A save that is still being written then is not put over the good
//                    one; it is kept beside it (SaveUnfinished_Keep)
//
// Some games keep a counter, a clock or work data in the same memory, which never rests then. So at the end it matters where it changes
// (SavePlaces): a save writes place after place, a counter the same ones again and again.
//
// `mark`: a number that changes whenever the memory does. `read`: a copy of the memory. Only this header; the writing itself is
// platform/save_file.h.
#pragma once

#include "platform/save_file.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

// When Rest says Unfinished: what the memory holds goes into `backups` as unfinished_<save>_<time>, the newest five are kept. The answer
// is what the player is told. (Its own name, so that it takes no real backup's room)
inline std::string SaveUnfinished_Keep(const std::filesystem::path& backups, const std::filesystem::path& saveFile, const std::vector<uint8_t>& data)
{
    namespace fs = std::filesystem;
    const auto text = [](const fs::path& p) {
        const std::u8string u = p.u8string();
        return std::string(u.begin(), u.end());
    };
    std::string said = "The game was still saving when it was stopped, for longer than RecompArch waits. The save from before that stays the game's save. ";
    if (data.empty()) return said;
    std::error_code ec;
    fs::create_directories(backups, ec);
    char when[32] = {};
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    std::strftime(when, sizeof(when), "%Y%m%d_%H%M%S", &tm);
    fs::path stem = "unfinished_";
    stem += saveFile.stem();
    stem += "_";
    const auto name = [&](int n) {   // (several in one second: _02, _03...)
        fs::path p = backups / stem;
        p += when + (n == 1 ? std::string() : (n < 10 ? "_0" : "_") + std::to_string(n));
        return p += saveFile.extension();
    };
    int last = 98;   // (after the last one there is, not in a gap: by name the newest comes last)
    while (last && !fs::exists(fs::symlink_status(name(last), ec))) last--;
    const fs::path file = name(last + 1);
    std::string why;
    if (!SaveFile_Replace(file, data, &why, { .wait_ms = 100 })) return said + "What there was of the new one couldn't be kept: " + why;
    std::vector<fs::path> old;
    for (fs::directory_iterator it(backups, ec), end; !ec && it != end; it.increment(ec))
        if (std::error_code e; it->is_regular_file(e) && text(it->path().filename()).starts_with(text(stem)) && !SaveFile_IsHelper(it->path())) old.push_back(it->path());
    std::sort(old.begin(), old.end());
    for (size_t i = 0; i + 5 < old.size(); i++) fs::remove(old[i], ec);
    return said + "What there was of the new one is kept as " + text(file) + ". If progress is missing, close the game and copy that file over " + text(saveFile.filename()) +
           " in its save folder (keep a copy of that one first).";
}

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

// Where the memory changes. A place that has changed three times already, never more than half a second apart, is a counter's: it says
// nothing about a save. The memory is settled when nothing else has changed for half a second. A save under way reaches new places all
// the time. (Three times: erasing a flash chip and writing it are two.) Memories of over 256 KB are looked at in blocks
class SavePlaces
{
public:
    static constexpr uint32_t kQuiet = 30;

    void Clear() { *this = SavePlaces(); }
    // Once per picture. In play a memory of over a megabyte isn't compared: that is done only at the end
    template <class Read>
    void Look(uint64_t mark, Read&& read, bool playing)
    {
        m_now++;
        if (m_known && mark == m_mark) return Same();
        if (playing && m_large) return Lose();
        std::vector<uint8_t> memory = read();
        m_mark = mark;
        if (!m_known || memory.empty() || memory.size() != m_memory.size())
        {
            Lose();
            m_known = !memory.empty();
            m_large = memory.size() > (1u << 20);
            m_memory = std::move(memory);
            m_block = std::max<size_t>(1, (m_memory.size() + kPlaces - 1) / kPlaces);
            m_places.assign((m_memory.size() + m_block - 1) / m_block, 0);
            return;
        }
        m_changed.clear();
        const size_t size = memory.size(), part = m_block * 256;
        for (size_t a = 0; a < size; a += part)
        {
            const size_t end = std::min(size, a + part);
            if (!std::memcmp(&memory[a], &m_memory[a], end - a)) continue;
            for (size_t b = a; b < end; b += m_block)
                if (std::memcmp(&memory[b], &m_memory[b], std::min(end - b, m_block))) m_changed.push_back((uint32_t)(b / m_block));
        }
        m_memory = std::move(memory);
        if (m_changed.empty()) return Same();   // (the same bytes written again)
        size_t fresh = 0;   // the new places come first in m_changed
        for (const uint32_t p : m_changed)
        {
            const uint32_t times = Recent(p) ? m_places[p] & 3 : 0;
            if (times < 3) m_changed[fresh++] = p;
            m_places[p] = m_now << 2 | std::min(3u, times + 1);
        }
        for (size_t i = 0; i < fresh; i++)
            if (!Beside(m_changed[i]) || ++m_carried > 3) return Restart();
        m_pause = 0;
        Calm();
    }
    // Settled, and in a pause about as long as the longest lately: a small save made again and again looks like a counter too
    bool Settled() const { return m_known && m_calm >= kQuiet && m_pause * 4 >= std::max(m_longest, m_before) * 3 && Few(); }
    bool Known() const { return m_known; }   // it has a memory to compare with
    // It has been settled within this many pictures: what is changing now is a save, not work data
    bool Settles(uint32_t pictures) const { return m_settled && m_now - m_settled <= pictures; }

private:
    static constexpr size_t kPlaces = 1 << 18;
    bool Recent(uint32_t p) const { return m_now - (m_places[p] >> 2) <= kQuiet; }
    bool Counter(uint32_t p) const { return (m_places[p] & 3) == 3 && Recent(p); }
    // A counter's next byte, which changes only now and then
    bool Beside(uint32_t p) const
    {
        const uint32_t reach = (uint32_t)std::max<size_t>(1, 4 / m_block);
        for (uint32_t q = p < reach ? 0 : p - reach; q <= p + reach && q < m_places.size(); q++)
            if (q != p && Counter(q)) return true;
        return false;
    }
    // (many places again and again aren't a counter: a program that writes one block of a card over and over changes all of it within
    // half a second too, and that would be torn)
    bool Few() const
    {
        const size_t most = std::clamp<size_t>(m_places.size() / 8, 16, 256);
        size_t n = 0;
        for (uint32_t p = 0; p < m_places.size() && n <= most; p++) n += Counter(p);
        return n <= most;
    }
    void Same()
    {
        m_longest = std::max(m_longest, ++m_pause);
        Calm();
    }
    void Calm()
    {
        if (++m_calm % kQuiet) return;
        m_before = std::exchange(m_longest, m_pause);
        m_carried = 0;
        if (Few()) m_settled = m_now;
    }
    void Restart() { m_calm = m_pause = m_longest = m_before = m_carried = 0; }
    void Lose() { m_known = false, Restart(); }

    std::vector<uint8_t> m_memory;       // as it was at the last picture
    std::vector<uint32_t> m_places;      // for each: the picture of its last change * 4 + how often it has changed (3: or more)
    std::vector<uint32_t> m_changed;
    size_t m_block = 1;
    uint64_t m_mark = 0;
    uint32_t m_now = 100, m_calm = 0, m_settled = 0, m_carried = 0;
    uint32_t m_pause = 0, m_longest = 0, m_before = 0;   // pictures without any change: now, the longest of these 30 and of the 30 before
    bool m_known = false, m_large = false;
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
        m_places.Clear();
    }
    // Once per picture in play, before Due: the end needs to know what had been changing before
    template <class Read>
    void Look(uint64_t mark, Read&& read) { m_places.Look(mark, read, true); }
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
        if (m_quiet != kQuiet)
        {
            // (with a counter alone in it, what else is changing now is a save: that is waited for)
            const bool counter = m_places.Settles(m_first);
            const bool pause = counter ? m_places.Settled() : Pausing(m_pause);
            if (m_unsaved < Longest() || (!pause && m_unsaved < Longest() + (counter ? m_first : kPauseWait))) return false;
        }
        m_busy = m_quiet < kQuiet;
        m_gap = m_pause;
        m_unsaved = 0;
        return true;
    }

    enum class End
    {
        Nothing,      // the file has it all
        Write,        // at rest now but for a counter, or a memory that never is
        Unfinished,   // still being written: not to be put over the good file
    };
    // The end of a session or a reset. (Only play shows that a memory never rests: a fast computer gets through half a minute of the
    // console's time here, and what isn't at rest by then would be half a save all the same.) run(): one more picture, unseen, silent, with no button held
    template <class Mark, class Read, class Run>
    End Rest(Mark&& mark, Read&& read, Run&& run, int ms)
    {
        const auto look = [&] {
            See(mark());
            m_places.Look(m_seen, read, false);
        };
        // (the last picture of play has been looked at already: counted twice, it would shift what comes back every 30 pictures)
        if (!m_places.Known() || (uint64_t)mark() != m_seen) look();
        if (m_seen == m_saved) return End::Nothing;
        const bool endless = m_busy && !m_places.Settles(m_first);   // (work data: with a counter alone, what else changes is a save)
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (m_quiet < kQuiet && !m_places.Settled() && !(endless && Pausing(m_gap)))
        {
            if (std::chrono::steady_clock::now() >= until) return endless ? End::Write : End::Unfinished;
            run();
            look();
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
    SavePlaces m_places;
};
