// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/nui_race.h and src/nui_race.cpp, commit e2ea76b3),
// Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled contributors,
// licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 9 prep): FRR writes these values straight into the
// game's body record; here they become the game-neutral RaMotionRace of family.h (the per-title
// hook writes the game's fields), and the actions FRR answers inside its detector hooks (fly,
// shake every third of a second, paddle every half second, wipe, hold hands, reach) are worked
// out here too, from the same pad table. Added: the air-trick window with a short pre-roll and
// the take-off turn the bike trick needs (FRR keeps those in its hooks).
//
// The pad mapping is FRR's, tested by its players through whole races:
//   left stick     lean (steer); round in circles = a spin (tricks); up = lean forward
//   A              hold: crouch (and fly with fly gear); release: jump
//   X              press: start the kick; release: kick dash; held: paddle (swimming)
//   B              hold: brake and grab
//   Y              switch stance (regular / goofy)
//   LB / RB        power skill left / right
//   RT             item; held: shake; with the right stick: wipe the screen
//   right stick    up: raise both hands; left / right: reach for the rings at the sides
//   LT             hold hands (tag race)
#pragma once

#include "family/family.h"
#include "motion/motion_types.h"

namespace motion
{
// The reach the right stick asks for: -1 left, 1 right (past 0.3 either way), 0 otherwise.
int32_t RaceReach(float rightX);

// A bike's air trick comes from a hand raised on one side, not from turning; for a pad the turn
// since take-off picks the hand: 1 for a turn past +50 degrees, 2 past -50, 0 not yet (50
// degrees is the turn at which the game starts a board's trick).
uint32_t BikeTrickHand(float turnDegrees);

class RaceInput
{
public:
    // How long after take-off tricks can start, and how much of the turn just BEFORE take-off
    // still counts (a player who starts the spin a little early gets the trick anyway).
    static constexpr float kAirTrickWindow = 0.25f, kPreRoll = 0.25f;

    // One sensor frame of pad input (seconds since the last). takeoff: the game says the rider
    // just left the ground; a jump (A let go) counts as one when the game doesn't say.
    void Update(const Pad& pad, float seconds, bool takeoff);
    const RaMotionRace& Actions() const { return m_out; }
    void Reset() { *this = RaceInput(); }

private:
    RaMotionRace m_out{};
    uint16_t m_previous = 0;
    // Spin detection: the stick's last angle (when deflected), the turn swept one way so far,
    // how long the stick has been still.
    float m_lastAngle = 0, m_sweep = 0, m_stillSeconds = 0;
    bool m_hadAngle = false;
    float m_shakeTime = 0, m_paddleTime = 0;
    // The air-trick window: the turn in the last kPreRoll seconds (a small ring of frames), the
    // time since take-off (< 0: no take-off yet).
    struct Turn { float seconds, degrees; };
    std::array<Turn, 32> m_recent{};
    uint32_t m_recentNext = 0;
    float m_sinceTakeoff = -1;
};
}  // namespace motion
