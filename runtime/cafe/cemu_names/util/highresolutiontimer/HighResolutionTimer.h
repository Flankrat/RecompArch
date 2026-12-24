// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Time on the PC in nanoseconds
using HRTick = uint64;
class HighResolutionTimer
{
public:
    static HighResolutionTimer now()
    {
        HighResolutionTimer t;
        t.m_tick = (uint64)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        return t;
    }
    HRTick getTick() const { return m_tick; }
    static HRTick getFrequency() { return 1000000000; }
    static HRTick microsecondsToTicks(uint64 us) { return us * 1000; }
    static uint64 ticksToMicroseconds(HRTick t) { return t / 1000; }
    static double getTimeDiff(HRTick from, HRTick to) { return (double)(to - from) / 1e9; }

private:
    uint64 m_tick = 0;
};
struct FrameBenchmarkHelper { static void FrameEnd() {} };
class BenchmarkTimer
{
public:
    void Start() { m_start = HighResolutionTimer::now().getTick(); }
    void Stop() { m_stop = HighResolutionTimer::now().getTick(); }
    double GetElapsedMilliseconds() const { return (double)(m_stop - m_start) / 1e6; }

private:
    HRTick m_start = 0, m_stop = 0;
};
