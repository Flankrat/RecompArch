// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the game reads from the time base (mftb: cpu.cpp ppc_mftb). Guest time can stand still for a moment (Timebase_Freeze, while
// the game waits for a shader; Timebase_Repay, until real time has caught up), but a console's clock has always moved on between two
// calls, and games count on it: the SDK's OSSetPeriodicAlarm puts an alarm that starts "now" at now + period only when it finds the
// clock past the start, else at the start itself, which is due at once. With time standing still it found neither, and the alarm
// went off again and again until time moved: Metroid Prime Trilogy counted ten of its seconds in a moment, took itself for hung
// and reset. So no reading is the same as the one before, or earlier: each is a tick later.
// A game that waits by reading the clock over and over must not run through the standstill that way (Timebase_Freeze is there so that
// its time-outs don't run down): after `most` ticks the clock stands still for it as well, until time has passed that.
#include <cstdint>

struct GameClock
{
    uint64_t last = 0;    // what the game read last
    uint64_t added = 0;   // the ticks added since time last moved on by itself
    uint64_t Read(uint64_t now, uint64_t most)
    {
        if (now > last) last = now, added = 0;
        else if (added < most) last++, added++;
        return last;
    }
    void Set(uint64_t to) { if (to < last) last = added = 0; }   // (the time base was set: back, perhaps)
};
