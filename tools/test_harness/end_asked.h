// SPDX-License-Identifier: GPL-3.0-or-later
// For tests of saves that consist of several steps (runtime/platform/save_gate.h): the program is asked to end, and nothing of the save
// may be held up by that.
//
//   EndAsked end;       from now on the gate is closed
//   end.HeldUp()        did somebody stand still at it? (He is let in after 20 s, so that the test goes on.) The gate is open again then
#pragma once

#include "platform/save_gate.h"

class EndAsked
{
public:
    EndAsked()
    {
        SaveGate_Close(g_saveGate);
        m_wait = std::thread([this] {
            for (int i = 0; i < 2000 && !m_done; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (!m_done) m_held = true;
            SaveGate_Open(g_saveGate);
        });
    }
    ~EndAsked() { HeldUp(); }
    bool HeldUp()
    {
        m_done = true;
        if (m_wait.joinable()) m_wait.join();
        return m_held;
    }

private:
    std::atomic<bool> m_done{ false }, m_held{ false };
    std::thread m_wait;
};
