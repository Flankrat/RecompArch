// SPDX-License-Identifier: GPL-3.0-or-later
// MenuHandSteadying is derived from Free Riders Recompiled (src/pose_stability.h and
// src/pose_stability.cpp, class MenuHandSteadying, commit e2ea76b3),
// Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled contributors,
// licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 9 prep): on motion::Joints, the radius a member
// instead of FRR's environment / launcher switch. PoseSmoother is RecompArch's own.
#pragma once

#include "motion/motion_types.h"

namespace motion
{
// Eases a posed body from one pose to the next instead of jumping there in one frame: a person
// takes a moment to crouch or lean, and a body that teleports looks like a tracking glitch to a
// game that watches how joints MOVE. Each joint follows its target with a time constant
// (`seconds` for about 63 % of the way); 0 turns it off. The race actions themselves
// (RaMotionRace) are never smoothed: only the picture of the body is.
class PoseSmoother
{
public:
    explicit PoseSmoother(float timeConstant = 0.06f) : m_tau(timeConstant) {}
    const Joints& Step(const Joints& target, float seconds);
    void Reset() { m_known = false; }
    void SetTimeConstant(float seconds) { m_tau = seconds; }

private:
    float m_tau;
    bool m_known = false;
    Joints m_now{};
};

// In menus the hands are a cursor, and the game moves it about 2600 pixels for a metre of hand:
// a hand held still on a button still wanders a few millimetres between pictures (a shaky mouse
// or finger, later a real sensor), which is a cursor that will not settle, and a single wrong
// picture throws it across the screen. Each hand is taken relative to the shoulders and:
//   - inside a small circle around where the cursor rests, nothing moves;
//   - beyond it, the rest point is dragged along behind the hand, so a slow movement starts at
//     once and lags by no more than that circle;
//   - a fast movement is followed exactly, with no lag at all;
//   - a single picture farther than a hand moves is ignored, unless the next one agrees.
class MenuHandSteadying
{
public:
    static constexpr float kDefaultRestRadius = 0.008f;   // metres: about 20 cursor pixels
    static constexpr float kFollowRadius = 0.03f;
    static constexpr float kMaxJump = 0.25f;               // metres in one picture
    static constexpr uint32_t kMaxIgnoredInARow = 1;

    explicit MenuHandSteadying(float restRadius = kDefaultRestRadius) : m_rest(restRadius) {}
    // Steadies the two hands (and their wrists) in place when inMenu; racing passes them through
    // and starts again on the next menu. hands: which hands to steady (bit 0 left, bit 1 right).
    void Steady(Joints& joints, bool inMenu, uint32_t hands = 3);
    void Forget() { m_hands = {}; }
    void ForgetHand(std::size_t side) { if (side < m_hands.size()) m_hands[side] = {}; }

private:
    struct Hand
    {
        bool known = false;
        std::array<float, 2> rest{}, last{};   // x and y relative to the shoulders
        uint32_t ignored = 0;
    };
    float m_rest;
    std::array<Hand, 2> m_hands{};
};
}  // namespace motion
