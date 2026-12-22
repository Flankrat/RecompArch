// SPDX-License-Identifier: GPL-3.0-or-later
// Easier ways to press a mapped button, chosen per control in the mapping window (mapping.h):
// for players who can't or don't want to press fast or hold a button for long. The game gets
// ordinary presses. Without a choice nothing changes.
#pragma once

#include <cstdint>

enum class PressMode : uint8_t
{
    Normal,
    Repeat,   // held: the game sees it pressed again and again
    Keep,     // pressed once it stays held, pressed again it is let go
};

struct PressState
{
    bool down = false;    // the player's own button
    bool on = false;      // Keep: held for the game
    double since = 0;     // when down began (seconds)
};

// Repeat: 10 presses a second; 50 ms down and 50 up are seen by a 30 fps game too
inline constexpr double kPressHalf = 0.05;

// What the game gets (0..1) for the input's value now. May be asked several times a frame.
inline float PressMode_Apply(PressMode mode, PressState& s, float value, double now)
{
    if (mode == PressMode::Normal) return value;
    const bool down = value > 0.5f;
    if (down && !s.down)
    {
        s.since = now;
        s.on = !s.on;
    }
    s.down = down;
    if (mode == PressMode::Keep) return s.on ? 1.0f : 0.0f;
    return down && (int64_t)((now - s.since) / kPressHalf) % 2 == 0 ? value : 0.0f;
}
