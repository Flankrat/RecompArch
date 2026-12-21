// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/pose_smoothing.h and src/pose_stability.h, commit
// e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled
// contributors, licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 14): namespace motion and RecompArch's names; the
// switches are RECOMP_POSE_SMOOTHING / _BETA / RECOMP_POSE_STABILIZE; the menu-hand steadying is
// motion_smooth.h's (batch 9), not repeated here.
//
// The pose model reads every picture on its own, so a still point wanders a pixel or two, and a
// hidden limb gets a guessed place. Two filters, in this order, on the model's points:
//   PoseStabilizer  a limb point (elbow, wrist, knee, ankle) the body can't have reached -- low
//                   confidence, a bone suddenly half as long again, a jump further than a hand
//                   moves in a picture -- is held where it was against its parent, carried on by
//                   its speed, for at most a quarter second.
//   PoseSmoothing   the 1-Euro filter (Casiez, Roussel and Vogel, 2012): a low-pass whose cutoff
//                   rises with speed, so a still body settles and a real movement doesn't lag.
#pragma once

#include "motion/pose_estimator.h"

#include <array>
#include <cstdint>

namespace motion
{
class PoseSmoothing
{
public:
    // Hz at rest, and Hz per pixel a second (world points: the same at 250 pixels a metre). A
    // cutoff of 0 passes the points through. Default 1 Hz / 0.05 (FRR's tested values).
    static PoseSmoothing FromEnvironment();
    PoseSmoothing(float cutoffAtRest = 1.0f, float speedCoefficient = 0.05f);
    // In place; interval: seconds since the picture before (a first picture, or after a gap of
    // more than half a second, starts again).
    void Smooth(PoseLandmarks& landmarks, double intervalSeconds);
    void Forget();

private:
    struct Axis
    {
        float value = 0, speed = 0;
        bool started = false;
    };
    void SmoothAxis(Axis& axis, float& value, double interval, float speedCoefficient);
    float m_cutoff, m_beta;
    std::array<std::array<Axis, 2>, pose_point::count> m_points{};
    std::array<std::array<Axis, 3>, pose_point::count> m_world{};
};

class PoseStabilizer
{
public:
    static PoseStabilizer FromEnvironment();
    explicit PoseStabilizer(bool enabled = true) : m_enabled(enabled) {}
    void Stabilize(PoseLandmarks& landmarks, double intervalSeconds);
    void Forget();
    uint32_t Held() const { return m_held; }   // points held in the last picture

    static constexpr float kMinScore = 0.5f;          // a world model's visibility below this isn't believed
    static constexpr float kMaxStretch = 1.6f;        // a bone longer than usual by this much is a wrong point
    static constexpr float kMaxJumpMetres = 0.45f;    // in one picture (13 m/s at 30 a second: faster than a punch)
    static constexpr float kMaxJumpSpans = 1.25f;     // (picture-only models: shoulder widths)
    static constexpr uint32_t kMaxRejectedInARow = 2; // a jump still there after this many is a movement
    static constexpr double kMaxHoldSeconds = 0.25, kSpeedDecaySeconds = 0.1;

private:
    struct Limb
    {
        uint32_t point, parent;
    };
    struct Memory
    {
        bool known = false, holding = false, givenUp = false;
        double heldFor = 0;
        uint32_t rejected = 0;
        std::array<float, 2> offset{}, offsetSpeed{};
        std::array<float, 3> worldOffset{}, worldSpeed{};
        float bone = 0;
        uint32_t boneSamples = 0;
    };
    static constexpr std::array<Limb, 8> kLimbs{{
        {pose_point::elbow_left, pose_point::shoulder_left},
        {pose_point::elbow_right, pose_point::shoulder_right},
        {pose_point::wrist_left, pose_point::elbow_left},
        {pose_point::wrist_right, pose_point::elbow_right},
        {pose_point::knee_left, pose_point::hip_left},
        {pose_point::knee_right, pose_point::hip_right},
        {pose_point::ankle_left, pose_point::knee_left},
        {pose_point::ankle_right, pose_point::knee_right},
    }};
    bool m_enabled;
    std::array<Memory, kLimbs.size()> m_memory{};
    uint32_t m_held = 0;
};
}  // namespace motion
