// SPDX-License-Identifier: GPL-3.0-or-later
// Which of the four ports a controller has. The port is the player, on every console: port 1 is
// player 1. So a controller keeps its port until it goes away itself: nobody moves up when
// another one is unplugged, or makes room when another one arrives. One that comes back gets
// the port it had, if nobody took it meanwhile; one that wasn't there before gets the lowest free
// one. The hub hands its numbers to the game it starts (--pad-ports): with only controller 2
// plugged in, that one is player 2 there too, and nobody is player 1.
#pragma once
#include <cstdint>
#include <mutex>
#include <string>

class PadPorts
{
public:
    // `id` tells controllers apart: "model\nserial number\nwhere it is plugged in" (either of the
    // last two may be empty). One that was plugged in somewhere else is known by its number, or
    // else by its model: then it is the one that left last. `allowed`: a bit per port that may be
    // given. Returns the port, or -1 when none is free.
    int Arrive(const std::string& id, unsigned allowed = 0xF)
    {
        std::lock_guard<std::mutex> lock(m_lock);
        if (int has = Find(id); has >= 0) return has;
        int port = -1, best = -1;
        for (int p = 0; p < 4; p++)
        {
            if (!m_now[p].empty() || !(allowed >> p & 1)) continue;
            const int alike = Alike(id, m_last[p]);
            if (alike > best || (alike == best && alike > 0 && m_left[p] > m_left[port])) port = p, best = alike;
        }
        if (port >= 0) m_now[port] = m_last[port] = id;
        return port;
    }
    void Leave(const std::string& id)
    {
        std::lock_guard<std::mutex> lock(m_lock);
        if (int p = Find(id); p >= 0) m_now[p].clear(), m_left[p] = ++m_leaves;
    }
    int PortOf(const std::string& id) const
    {
        std::lock_guard<std::mutex> lock(m_lock);
        return Find(id);
    }
    // Who had each port last, as text without blanks ("" when nobody had any), and the same taken over
    std::string Text() const
    {
        std::lock_guard<std::mutex> lock(m_lock);
        std::string out;
        bool any = false;
        for (int p = 0; p < 4; p++)
        {
            if (p) out += ',';
            for (unsigned char c : m_last[p]) out += "0123456789abcdef"[c >> 4], out += "0123456789abcdef"[c & 15], any = true;
        }
        return any ? out : std::string();
    }
    void Take(const std::string& text)
    {
        std::lock_guard<std::mutex> lock(m_lock);
        const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 0; };
        for (std::string& id : m_last) id.clear();
        size_t at = 0;
        for (int p = 0; p < 4; p++, at++)
        {
            for (; at + 1 < text.size() && text[at] != ',' && text[at + 1] != ','; at += 2) m_last[p] += (char)(digit(text[at]) << 4 | digit(text[at + 1]));
            if (at < text.size() && text[at] != ',') return;   // (not ours)
        }
    }

private:
    int Find(const std::string& id) const
    {
        for (int p = 0; p < 4; p++)
            if (!id.empty() && m_now[p] == id) return p;
        return -1;
    }
    static int Alike(const std::string& a, const std::string& b)   // 3 the same, 2 model and number, 1 model, 0 no
    {
        if (b.empty()) return 0;
        if (a == b) return 3;
        const size_t model = a.find('\n'), number = a.find('\n', model + 1);
        if (model == std::string::npos || number == std::string::npos || !model || b.compare(0, model + 1, a, 0, model + 1) != 0) return 0;
        return number > model + 1 && b.compare(0, number + 1, a, 0, number + 1) == 0 ? 2 : 1;
    }
    mutable std::mutex m_lock;
    std::string m_now[4], m_last[4];   // who has the port, and who had it last
    uint64_t m_left[4] = {}, m_leaves = 0;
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
