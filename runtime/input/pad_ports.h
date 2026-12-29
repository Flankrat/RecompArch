// SPDX-License-Identifier: GPL-3.0-or-later
// Which of the four ports a controller has. The port is the player, on every console: port 1 is
// player 1. So a controller keeps its port until it goes away itself: nobody moves up when
// another one is unplugged, or makes room when another one arrives. One that comes back gets
// the port it had, if nobody took it meanwhile; one that wasn't there before gets the lowest free
// one. Nothing is guessed: only its serial number or the place where it is plugged in says that a
// controller was here before, never its model alone.
//
// The hub and its game are two programs that look at the same controllers. They agree so:
//  - The hub hands its numbers to the game it starts (--pad-ports): with only controller 2
//    plugged in, that one is player 2 there too, and nobody is player 1.
//  - The numbers say which controllers were there. The game may find another one first, switched on
//    while it started: that one waits while the port it would get is still expected to be taken.
//  - While the game plays, its numbers count: it tells the hub each change, and again now and then
//    ("@@hub pads", "@@hub remotes"), and the hub takes them, so that the next game has them too.
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>

class PadPorts
{
public:
    // `id` tells controllers apart: "model\nserial number\nwhere it is plugged in" (either of the
    // last two may be empty). `allowed`: a bit per port that may be given. Returns the port, or -1
    // when it has none for now: all are taken, or it has to wait (ask again).
    int Arrive(const std::string& id, unsigned allowed = 0xF)
    {
        std::lock_guard<std::mutex> lock(m_lock);
        if (int has = Find(id); has >= 0) return has;
        const auto free = [&](int p) { return m_now[p].empty() && (allowed >> p & 1); };
        int port = -1;
        for (int alike = 2; alike > 0 && port < 0; alike--)
            for (int p = 3; p >= 0; p--)
                if (free(p) && Alike(id, m_last[p]) == alike) port = p;
        for (int p = 0; p < 4 && port < 0; p++)
            if (free(p)) port = p;
        if (port < 0 || (m_last[port] != id && Expected(port))) return -1;
        for (int p = 0; p < 4; p++)
            if (m_last[p] == id) m_expected[p] = false;   // (it was expected in a port it may not have now)
        m_now[port] = m_last[port] = id;
        m_expected[port] = false;
        return port;
    }
    // It went away. `back`: only for this program, which lets go of it for another one (the hub's
    // Wii Remotes): it is expected again
    void Leave(const std::string& id, bool back = false)
    {
        std::lock_guard<std::mutex> lock(m_lock);
        const int p = Find(id);
        if (p < 0) return;
        m_now[p].clear();
        if (back) m_expected[p] = true, m_looked = {};
    }
    // Everything that is plugged in has been looked at (each time). What is expected and wasn't
    // found gets a little longer, as some controllers take a moment to answer; then it is gone.
    void Looked()
    {
        std::lock_guard<std::mutex> lock(m_lock);
        if (m_looked == Clock::time_point{}) m_looked = Clock::now();
    }
    static inline std::atomic<int> s_waitMs{ 2000 };   // that little (the tests set it: they don't depend on speed)
    // No controller is expected any more: these are the true numbers
    bool Settled() const
    {
        std::lock_guard<std::mutex> lock(m_lock);
        return !Expected(0) && !Expected(1) && !Expected(2) && !Expected(3);
    }
    int PortOf(const std::string& id) const
    {
        std::lock_guard<std::mutex> lock(m_lock);
        return Find(id);
    }
    // Whether it had a port before, or has one
    bool Knows(const std::string& id) const
    {
        std::lock_guard<std::mutex> lock(m_lock);
        for (const std::string& last : m_last)
            if (Alike(id, last)) return true;
        return false;
    }
    // Who had each port last, and whether it is there (1) or gone (0), as text without blanks ("" when
    // nobody had any)
    std::string Text() const
    {
        std::lock_guard<std::mutex> lock(m_lock);
        std::string out;
        bool any = false;
        for (int p = 0; p < 4; p++)
        {
            if (p) out += ',';
            if (m_last[p].empty()) continue;
            any = true;
            out += !m_now[p].empty() || Expected(p) ? '1' : '0';
            for (unsigned char c : m_last[p]) out += "0123456789abcdef"[c >> 4], out += "0123456789abcdef"[c & 15];
        }
        return any ? out : std::string();
    }
    // Takes the other program's numbers. A controller that has a port here gets the one it has there
    // (Moves counts it, for who keeps things by port); one that isn't known there keeps its own, if
    // that is free, or else gets the lowest free one. Those that are only there are expected here.
    void Take(const std::string& text)
    {
        std::lock_guard<std::mutex> lock(m_lock);
        const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 0; };
        std::string had[4];
        for (int p = 0; p < 4; p++) had[p].swap(m_now[p]), m_last[p].clear(), m_expected[p] = false;
        m_looked = {};
        size_t at = 0;
        for (int p = 0; p < 4 && at <= text.size(); p++, at++)
        {
            const size_t end = std::min(text.find(',', at), text.size());
            const bool there = at < end && text[at] == '1';
            for (at++; at + 1 < end; at += 2) m_last[p] += (char)(digit(text[at]) << 4 | digit(text[at + 1]));
            m_expected[p] = there && !m_last[p].empty();
            at = end;
        }
        bool moved = false;
        for (int h = 0; h < 4; h++)
            for (int p = 0; p < 4 && !had[h].empty(); p++)
                if (m_now[p].empty() && m_last[p] == had[h])
                {
                    moved |= p != h;
                    m_now[p].swap(had[h]);
                    m_expected[p] = false;
                }
        for (int h = 0; h < 4; h++)
        {
            if (had[h].empty()) continue;
            int port = m_now[h].empty() && !m_expected[h] ? h : -1;
            for (int p = 0; p < 4 && port < 0; p++)
                if (m_now[p].empty() && !m_expected[p]) port = p;
            moved |= port != h;
            if (port >= 0) m_now[port] = m_last[port] = had[h];
        }
        if (moved) m_moves++;
    }
    unsigned Moves() const
    {
        std::lock_guard<std::mutex> lock(m_lock);
        return m_moves;
    }

private:
    using Clock = std::chrono::steady_clock;
    bool Expected(int p) const
    {
        return m_expected[p] && (m_looked == Clock::time_point{} || Clock::now() - m_looked < std::chrono::milliseconds(s_waitMs));
    }
    int Find(const std::string& id) const
    {
        for (int p = 0; p < 4; p++)
            if (!id.empty() && m_now[p] == id) return p;
        return -1;
    }
    static int Alike(const std::string& a, const std::string& b)   // 2 the same, 1 model and serial number, 0 no
    {
        if (b.empty()) return 0;
        if (a == b) return 2;
        const size_t model = a.find('\n'), number = a.find('\n', model + 1);
        if (model == std::string::npos || number == std::string::npos) return 0;
        return number > model + 1 && b.compare(0, number + 1, a, 0, number + 1) == 0 ? 1 : 0;
    }
    mutable std::mutex m_lock;
    std::string m_now[4], m_last[4];   // who has the port, and who had it last
    bool m_expected[4] = {};           // who had it last is there, but this program hasn't found it yet
    Clock::time_point m_looked{};      // when this program had looked at everything for the first time
    unsigned m_moves = 0;
};

// This program's: the PC controllers' (platform/*/input.cpp) and the real Wii Remotes' (wiimote_real.cpp)
inline PadPorts g_padPorts, g_remotePorts;
// The hub's numbers for the game's command line ("" when there are none yet), and the game's side of it
inline std::string PadPorts_HandOver()
{
    const std::string pads = g_padPorts.Text(), remotes = g_remotePorts.Text();
    return pads.empty() && remotes.empty() ? std::string() : (pads.empty() ? ",,," : pads) + "/" + remotes;
}
inline void PadPorts_TakeOver(const std::string& text)
{
    const size_t slash = text.find('/');
    g_padPorts.Take(text.substr(0, slash));
    g_remotePorts.Take(slash == std::string::npos ? std::string() : text.substr(slash + 1));
}
