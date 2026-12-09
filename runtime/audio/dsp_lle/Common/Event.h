// SPDX-License-Identifier: GPL-2.0-or-later
// RecompArch: Dolphin's Common::Event (Common/Event.h), which its DSP core keeps for its
// debugger's single stepping. Never waited on here (the DSP always runs), but kept working.
#pragma once
#include <condition_variable>
#include <mutex>

namespace Common
{
class Event
{
public:
    void Set()
    {
        std::lock_guard lk(m_mutex);
        m_flag = true;
        m_cv.notify_one();
    }
    void Wait()
    {
        std::unique_lock lk(m_mutex);
        m_cv.wait(lk, [this] { return m_flag; });
        m_flag = false;
    }
    void Reset()
    {
        std::lock_guard lk(m_mutex);
        m_flag = false;
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_flag = false;
};
}   // namespace Common
