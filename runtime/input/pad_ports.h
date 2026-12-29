// SPDX-License-Identifier: GPL-3.0-or-later
// Which of the four ports a controller has. The port is the player, on every console: port 1 is
// player 1. So a controller keeps its port until it goes away itself: nobody moves up when
// another one is unplugged, or makes room when another one arrives. One that comes back gets
// the port it had, if nobody took it meanwhile.
#pragma once
#include <string>

class PadPorts
{
public:
    // `id` tells controllers apart: "model\nwhich one of them". The second half may differ after a
    // controller was plugged in again (the system may give it another path); then the model
    // decides. `wish`: the port to take if it is free (-1: none). `allowed`: a bit per port that
    // may be given. Returns the port, or -1 when none is free.
    int Arrive(const std::string& id, int wish = -1, unsigned allowed = 0xF)
    {
        if (int has = PortOf(id); has >= 0) return has;
        const auto free = [&](int p) { return p >= 0 && p < 4 && m_now[p].empty() && (allowed >> p & 1); };
        const std::string model = id.substr(0, id.find('\n') + 1);   // (none: nothing is the same model)
        int port = -1;
        for (int p = 3; p >= 0; p--)
            if (free(p)) port = p;
        for (int p = 3; p >= 0 && !model.empty(); p--)
            if (free(p) && m_last[p].compare(0, model.size(), model) == 0) port = p;
        if (free(wish)) port = wish;
        for (int p = 0; p < 4; p++)
            if (free(p) && m_last[p] == id) port = p;
        if (port >= 0) m_now[port] = m_last[port] = id;
        return port;
    }
    void Leave(const std::string& id)
    {
        if (int p = PortOf(id); p >= 0) m_now[p].clear();
    }
    int PortOf(const std::string& id) const
    {
        for (int p = 0; p < 4; p++)
            if (!id.empty() && m_now[p] == id) return p;
        return -1;
    }

private:
    std::string m_now[4], m_last[4];   // who has the port, and who had it last
};
