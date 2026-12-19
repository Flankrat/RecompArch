// SPDX-License-Identifier: GPL-3.0-or-later
// The hang watchdog's verdict on a look with no new frame (runtime/kernel/crash.h
// Crash_JudgeFramelessLook): "guest time stood still" (the game waits for the host on purpose)
// only when a previous look exists and guest time moved less than 0.1 s since it; otherwise a
// frameless (hang) report. The first look has nothing to compare with.
#include "kernel_test.h"
#include "kernel/crash.h"

void WatchdogSuite()
{
    constexpr uint64_t f = 60750000;   // (a timebase rate: the Wii's, 243 MHz / 4)
    constexpr auto still = WatchdogLook::TimeStoodStill, frameless = WatchdogLook::Frameless;
    // the first look after start: frameless, whatever the guest time (still under 0.1 s while
    // frozen from boot, or well past it)
    CHECK_EQ(Crash_JudgeFramelessLook(false, 0, 0, f) == frameless, true);
    CHECK_EQ(Crash_JudgeFramelessLook(false, 0, f / 20, f) == frameless, true);
    CHECK_EQ(Crash_JudgeFramelessLook(false, 0, f * 30, f) == frameless, true);
    // later looks: under 0.1 s on since the previous one stood still; 0.1 s or more did not
    const uint64_t prev = f * 100;
    CHECK_EQ(Crash_JudgeFramelessLook(true, prev, prev, f) == still, true);
    CHECK_EQ(Crash_JudgeFramelessLook(true, prev, prev + f / 10 - 1, f) == still, true);
    CHECK_EQ(Crash_JudgeFramelessLook(true, prev, prev + f / 10, f) == frameless, true);
    CHECK_EQ(Crash_JudgeFramelessLook(true, prev, prev + f * 3, f) == frameless, true);
    // ... also at a small guest time (a look made while time was still frozen near boot)
    CHECK_EQ(Crash_JudgeFramelessLook(true, 0, f / 20, f) == still, true);
}
