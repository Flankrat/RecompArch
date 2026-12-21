// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/nui_race.cpp, commit e2ea76b3),
// Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled contributors,
// licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026): see motion_race.h (game-neutral output, the detector-level
// actions and the air-trick window worked out here).
#include "motion/motion_race.h"

#include <algorithm>
#include <cmath>

namespace motion
{
float StickAxis(int16_t value, int16_t deadZone)
{
    const float v = float(value);
    if (std::fabs(v) <= deadZone) return 0.0f;
    const float span = 32767.0f - deadZone;
    return std::clamp((v - std::copysign(float(deadZone), v)) / span, -1.0f, 1.0f);
}

int32_t RaceReach(float rightX)
{
    if (rightX < -0.3f) return -1;
    if (rightX > 0.3f) return 1;
    return 0;
}

uint32_t BikeTrickHand(float turnDegrees)
{
    constexpr float start = 50.0f;   // the game's own start threshold for a board's trick
    if (turnDegrees > start) return 1;
    if (turnDegrees < -start) return 2;
    return 0;
}

void RaceInput::Update(const Pad& pad, float seconds, bool takeoff)
{
    namespace bt = button;
    const uint16_t held = pad.connected ? pad.buttons : 0;
    const uint16_t pressed = held & ~m_previous, released = m_previous & ~held;
    m_previous = held;
    RaMotionRace& r = m_out;
    const float lx = pad.connected ? StickAxis(pad.lx, kLeftDead) : 0.0f;
    const float ly = pad.connected ? StickAxis(pad.ly, kLeftDead) : 0.0f;
    const float rx = pad.connected ? StickAxis(pad.rx, kRightDead) : 0.0f;
    const float ry = pad.connected ? StickAxis(pad.ry, kRightDead) : 0.0f;
    r.stick_x = lx, r.stick_y = ly;

    // A spin: the stick swept 270 degrees or more one way without stopping. Steering from one
    // side to the other through the top sweeps at most 180. It ends once the stick has been
    // still (or centred) for a fifth of a second. (FRR: a spin still leans and steers.)
    constexpr float spinDegrees = 270.0f, stillEnd = 0.2f, stillRate = 60.0f;   // degrees a second
    const bool deflected = lx * lx + ly * ly >= 0.25f;
    float delta = 0;
    if (deflected)
    {
        const float angle = std::atan2(ly, lx) * 57.29578f;
        if (m_hadAngle)
        {
            delta = angle - m_lastAngle;
            if (delta > 180.0f) delta -= 360.0f;
            else if (delta < -180.0f) delta += 360.0f;
        }
        m_lastAngle = angle;
    }
    m_hadAngle = deflected;
    if (seconds > 0 && std::fabs(delta) >= stillRate * seconds)
    {
        m_stillSeconds = 0;
        m_sweep = (m_sweep != 0 && (m_sweep > 0) != (delta > 0)) ? delta : m_sweep + delta;
        if (std::fabs(m_sweep) >= spinDegrees) r.spinning = 1;
    }
    else
    {
        m_stillSeconds += seconds;
        if (m_stillSeconds >= stillEnd) r.spinning = 0, m_sweep = 0;
    }
    // The trick detector's total: every turn of the stick while it is out of the middle.
    r.trick_turn_degrees += delta;

    // Lean: the stick as held, no smoothing (a pad needs none, and the game's own smoothing,
    // made for a real body, lags at low frame rates: steer_direct tells the hook to skip it).
    // (+ 0.0f turns a -0 into +0: FRR found that the sign bit of a negative zero reads as a lean
    // to one side in the game. +1 is a lean to the player's right.)
    r.lean = lx + 0.0f;
    r.lean_forward = std::max(ly, 0.0f);
    r.steer_direct = 1;

    r.crouch = r.fly = (held & bt::a) ? 1 : 0;
    r.jump = (released & bt::a) ? 1 : 0;
    r.kick_start = (pressed & bt::x) ? 1 : 0;
    r.kick_release = (released & bt::x) ? 1 : 0;
    r.kick_held_seconds = (held & bt::x) ? r.kick_held_seconds + seconds : 0.0f;
    // Paddling: a stroke every half second while X is held.
    r.paddle = 0;
    if (held & bt::x)
    {
        m_paddleTime += seconds;
        if (m_paddleTime >= 0.5f) m_paddleTime = 0, r.paddle = 1;
    }
    else m_paddleTime = 0;
    r.brake_grab = (held & bt::b) ? 1 : 0;
    r.grab_held_seconds = r.brake_grab ? r.grab_held_seconds + seconds : 0.0f;
    r.stance_switch = (pressed & bt::y) ? 1 : 0;
    r.power_left = (pressed & bt::lb) ? 1 : 0;
    r.power_right = (pressed & bt::rb) ? 1 : 0;
    r.item = pad.connected && pad.rt > 30 ? 1 : 0;
    // Shaking: every third of a second while the item is held.
    r.shake = 0;
    if (r.item)
    {
        m_shakeTime += seconds;
        if (m_shakeTime >= 1.0f / 3.0f) m_shakeTime = 0, r.shake = 1;
    }
    else m_shakeTime = 0;
    r.wipe_x = r.item ? rx : 0.0f;
    r.wipe_y = r.item ? ry : 0.0f;
    r.raise_hands = ry > 0.5f ? 1 : 0;
    // Reach: wanted at any moment, whatever the rider is doing (FRR issue #339: the game's own
    // state filters dropped many reaches; the hook adds it to the final answer).
    r.reach = RaceReach(rx);
    r.hold_hands = pad.connected && pad.lt > 30 ? 1 : 0;
    // A real body shows both hands while crouching or braking, or with the stick pulled back.
    r.hands_tracked = (ly <= -0.75f || r.crouch || r.brake_grab) ? 1 : 0;

    // The air-trick window. The game starts a trick only within about a quarter second after
    // take-off, from the turn made since then, which is short for a thumb: the turn of the last
    // quarter second before take-off counts as well.
    m_recent[m_recentNext] = {seconds, delta};
    m_recentNext = (m_recentNext + 1) % (uint32_t)m_recent.size();
    if (takeoff || r.jump)
    {
        float before = 0, t = 0;
        for (uint32_t i = 1; i <= m_recent.size(); i++)   // newest first, back kPreRoll seconds
        {
            const Turn& turn = m_recent[(m_recentNext + m_recent.size() - i) % m_recent.size()];
            if (t >= kPreRoll || turn.seconds <= 0) break;
            t += turn.seconds;
            before += turn.degrees;
        }
        r.turn_since_takeoff_degrees = before;
        m_sinceTakeoff = 0;
    }
    else if (m_sinceTakeoff >= 0)
    {
        m_sinceTakeoff += seconds;
        r.turn_since_takeoff_degrees += delta;
    }
    r.air_trick_window = m_sinceTakeoff >= 0 && m_sinceTakeoff < kAirTrickWindow ? 1 : 0;
    r.bike_trick_hand = m_sinceTakeoff >= 0 ? BikeTrickHand(r.turn_since_takeoff_degrees) : 0;
}
}  // namespace motion
