// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/pose_smoothing.cpp and src/pose_stability.cpp, commit
// e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled
// contributors, licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 14): see pose_filter.h.
#include "motion/pose_filter.h"

#include <cmath>
#include <cstdlib>
#include <numbers>

namespace motion
{
namespace
{
// the weight a low-pass gives the newest value, for a cutoff in Hz over an interval in seconds
float SmoothingFactor(float cutoff, double interval)
{
    const double corner = 2.0 * std::numbers::pi * double(cutoff) * interval;
    return float(corner / (corner + 1.0));
}
float ReadNumber(const char* name, float fallback)
{
    const char* text = std::getenv(name);
    if (!text || !*text) return fallback;
    char* end = nullptr;
    const double v = std::strtod(text, &end);
    return end != text && v >= 0 ? float(v) : fallback;
}
// the speed is itself measured between two noisy pictures: low-passed at 1 Hz (the paper's value)
constexpr float kSpeedCutoff = 1.0f;
}  // namespace

PoseSmoothing::PoseSmoothing(float cutoffAtRest, float speedCoefficient) : m_cutoff(cutoffAtRest), m_beta(speedCoefficient) {}

PoseSmoothing PoseSmoothing::FromEnvironment()
{
    return PoseSmoothing(ReadNumber("RECOMP_POSE_SMOOTHING", 1.0f), ReadNumber("RECOMP_POSE_SMOOTHING_BETA", 0.05f));
}

void PoseSmoothing::Forget()
{
    for (auto& p : m_points)
        for (auto& a : p) a.started = false;
    for (auto& p : m_world)
        for (auto& a : p) a.started = false;
}

void PoseSmoothing::SmoothAxis(Axis& axis, float& value, double interval, float speedCoefficient)
{
    if (!std::isfinite(value))
    {
        axis.started = false;
        return;
    }
    if (!axis.started)
    {
        axis = {value, 0.0f, true};
        return;
    }
    const float speed = float((double(value) - double(axis.value)) / interval);
    if (!std::isfinite(speed))
    {
        axis = {value, 0.0f, true};
        return;
    }
    axis.speed += SmoothingFactor(kSpeedCutoff, interval) * (speed - axis.speed);
    const float cutoff = m_cutoff + speedCoefficient * std::fabs(axis.speed);
    axis.value += SmoothingFactor(cutoff, interval) * (value - axis.value);
    value = axis.value;
}

void PoseSmoothing::Smooth(PoseLandmarks& landmarks, double interval)
{
    if (m_cutoff <= 0) return;
    // a gap: the player was away or the camera stalled; what was remembered says nothing now
    if (!std::isfinite(interval) || interval <= 0 || interval > 0.5)
    {
        Forget();
        if (!std::isfinite(interval) || interval <= 0) return;
    }
    for (uint32_t i = 0; i < pose_point::count; ++i)
    {
        PoseLandmark& p = landmarks[i];
        SmoothAxis(m_points[i][0], p.x, interval, m_beta);
        SmoothAxis(m_points[i][1], p.y, interval, m_beta);
        bool valid = p.has_world && std::isfinite(p.score) && p.score > 0;
        for (const float v : p.world) valid = valid && std::isfinite(v) && std::fabs(v) <= 10.0f;
        if (!valid)
        {
            for (auto& a : m_world[i]) a.started = false;
            p.has_world = false;
            continue;
        }
        for (uint32_t a = 0; a < 3; ++a) SmoothAxis(m_world[i][a], p.world[a], interval, m_beta * 250.0f);
    }
}

PoseStabilizer PoseStabilizer::FromEnvironment()
{
    const char* text = std::getenv("RECOMP_POSE_STABILIZE");
    return PoseStabilizer(!(text && *text == '0'));
}

void PoseStabilizer::Forget()
{
    for (auto& m : m_memory)
    {
        // the player's bones stay the player's: only where they were is forgotten
        const float bone = m.bone;
        const uint32_t samples = m.boneSamples;
        m = {};
        m.bone = bone;
        m.boneSamples = samples;
    }
    m_held = 0;
}

void PoseStabilizer::Stabilize(PoseLandmarks& landmarks, double interval)
{
    m_held = 0;
    if (!m_enabled) return;
    if (!std::isfinite(interval) || interval <= 0 || interval > 0.5)
    {
        Forget();
        if (!std::isfinite(interval) || interval <= 0) return;
    }
    using namespace pose_point;
    const bool world = landmarks[shoulder_left].has_world;
    // picture-only models measure in shoulder widths, so near and far players move alike
    const float span = std::hypot(landmarks[shoulder_left].x - landmarks[shoulder_right].x, landmarks[shoulder_left].y - landmarks[shoulder_right].y);
    if (!world && !(span >= 1.0f)) return;
    const auto offsetOf = [&](uint32_t p, uint32_t parent) {
        return std::array<float, 2>{landmarks[p].x - landmarks[parent].x, landmarks[p].y - landmarks[parent].y};
    };
    const auto worldOffsetOf = [&](uint32_t p, uint32_t parent) {
        const auto& a = landmarks[p].world;
        const auto& b = landmarks[parent].world;
        return std::array<float, 3>{a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    };
    const auto length = [&](const std::array<float, 2>& o, const std::array<float, 3>& w) {
        return world ? std::hypot(w[0], w[1], w[2]) : std::hypot(o[0], o[1]) / span;
    };
    // parents before children (elbows before wrists): a held elbow is where its wrist is measured from
    for (size_t i = 0; i < kLimbs.size(); ++i)
    {
        const Limb limb = kLimbs[i];
        Memory& m = m_memory[i];
        PoseLandmark& point = landmarks[limb.point];
        const auto offset = offsetOf(limb.point, limb.parent);
        const auto worldOffset = world ? worldOffsetOf(limb.point, limb.parent) : std::array<float, 3>{};
        const float bone = length(offset, worldOffset);

        bool believed = std::isfinite(bone);
        if (world && !(point.score >= kMinScore)) believed = false;
        if (believed && m.boneSamples >= 5 && bone > m.bone * kMaxStretch) believed = false;
        // a point given up on was following the model's guesses: its return is not a jump
        if (believed && m.known && !m.givenUp)
        {
            const std::array<float, 2> moved{offset[0] - m.offset[0], offset[1] - m.offset[1]};
            const std::array<float, 3> worldMoved{worldOffset[0] - m.worldOffset[0], worldOffset[1] - m.worldOffset[1],
                                                  worldOffset[2] - m.worldOffset[2]};
            if (length(moved, worldMoved) > (world ? kMaxJumpMetres : kMaxJumpSpans) && m.rejected < kMaxRejectedInARow) believed = false;
        }
        if (!believed && m.known && !m.givenUp && m.heldFor + interval <= kMaxHoldSeconds)
        {
            // held against its parent, carried on by its speed, which dies away
            m.heldFor += interval;
            ++m.rejected;
            m.holding = true;
            const float carried = float(kSpeedDecaySeconds * (1.0 - std::exp(-interval / kSpeedDecaySeconds)));
            const float slowing = float(std::exp(-interval / kSpeedDecaySeconds));
            for (int a = 0; a < 2; ++a) m.offset[a] += m.offsetSpeed[a] * carried, m.offsetSpeed[a] *= slowing;
            for (int a = 0; a < 3; ++a) m.worldOffset[a] += m.worldSpeed[a] * carried, m.worldSpeed[a] *= slowing;
            point.x = landmarks[limb.parent].x + m.offset[0];
            point.y = landmarks[limb.parent].y + m.offset[1];
            if (world)
                for (int a = 0; a < 3; ++a) point.world[a] = landmarks[limb.parent].world[a] + m.worldOffset[a];
            ++m_held;
            continue;
        }
        // believed, or held as long as it may be: the model's point it is
        if (m.known && !m.holding && !m.givenUp)
        {
            for (int a = 0; a < 2; ++a) m.offsetSpeed[a] = float((offset[a] - m.offset[a]) / interval);
            for (int a = 0; a < 3; ++a) m.worldSpeed[a] = float((worldOffset[a] - m.worldOffset[a]) / interval);
        }
        else
        {
            m.offsetSpeed = {};
            m.worldSpeed = {};
        }
        m.offset = offset;
        m.worldOffset = worldOffset;
        m.known = std::isfinite(bone);
        m.givenUp = !believed && m.known;
        m.holding = false;
        m.heldFor = 0;
        m.rejected = 0;
        // the usual length learns from sure points: the first few set it, then it moves slowly
        const bool sure = (!world || point.score >= 0.7f) && bone > 0;
        if (believed && sure)
        {
            if (m.boneSamples < 5)
            {
                m.bone = (m.bone * float(m.boneSamples) + bone) / float(m.boneSamples + 1);
                ++m.boneSamples;
            }
            else if (bone < m.bone * kMaxStretch)
                m.bone += 0.05f * (bone - m.bone);
        }
        else if (!believed && sure && m.boneSamples >= 5)
            m.bone += 0.2f * (bone - m.bone);   // the usual length may be wrong: it gives way to what keeps being measured
    }
}
}  // namespace motion
