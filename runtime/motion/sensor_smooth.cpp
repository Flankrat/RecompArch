// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/nui_transform_smooth.cpp, src/kinect_smoothing.cpp,
// commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled
// contributors, licensed GPL-3.0-or-later.
// https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 13): see sensor_smooth.h.
#include "motion/sensor_smooth.h"

#include <cmath>
#include <unordered_set>

namespace motion::sensor
{
namespace
{
Vec3 Scale(Vec3 a, float s) { return a * s; }
// a * s + b, as the library's vmaddfp
Vec3 Madd(Vec3 a, float s, Vec3 b) { return a * s + b; }
float Length(Vec3 a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
constexpr float kMinimumJitterRadius = 0.0001f;   // the library's smallest (820C12D8)
}  // namespace

Vec3 SmoothJointStep(SmoothJoint& h, Vec3 measured, uint32_t state, const SmoothParameters& p)
{
    float jitter = p.jitter_radius < kMinimumJitterRadius ? kMinimumJitterRadius : p.jitter_radius;
    float deviation = p.max_deviation_radius;
    if (state == RA_NUI_POSITION_ONLY)   // (a joint's "inferred")
    {
        jitter *= 2.0f;
        deviation *= 2.0f;
    }
    // A joint at the origin has no position: its history starts again.
    if (measured.x == 0.0f && measured.y == 0.0f && measured.z == 0.0f) h.frames = 0;
    Vec3 filtered, trend;
    if (h.frames == 0)
    {
        filtered = measured;
        trend = {};
        h.frames = 1;
    }
    else if (h.frames == 1)
    {
        filtered = Scale(measured + h.raw, 0.5f);
        trend = Madd(filtered - h.filtered, p.correction, Scale(h.trend, 1.0f - p.correction));
        h.frames = 2;
    }
    else
    {
        Vec3 pulled = measured;
        const float moved = Length(measured - h.filtered);
        if (!(moved > jitter))
        {
            const float t = moved / jitter;
            pulled = Madd(measured, t, Scale(h.filtered, 1.0f - t));
        }
        filtered = Madd(pulled, 1.0f - p.smoothing, Scale(h.filtered + h.trend, p.smoothing));
        trend = Madd(filtered - h.filtered, p.correction, Scale(h.trend, 1.0f - p.correction));
    }
    Vec3 predicted = Madd(trend, p.prediction, filtered);
    const float lead = Length(predicted - measured);
    if (lead > deviation)
    {
        const float t = deviation / lead;
        predicted = Madd(predicted, t, Scale(measured, 1.0f - t));
    }
    h.raw = measured;
    h.filtered = filtered;
    h.trend = trend;
    return predicted;
}

void BodySmoother::Apply(std::vector<Body>& bodies)
{
    std::unordered_set<uint32_t> seen;
    for (Body& b : bodies)
    {
        if (!b.tracking_id) continue;
        seen.insert(b.tracking_id);
        SmoothSkeleton& h = m_bodies[b.tracking_id];
        for (uint32_t j = 0; j < kJoints; j++) b.joints[j] = SmoothJointStep(h[j], b.joints[j], b.states[j], m_p);
    }
    for (auto it = m_bodies.begin(); it != m_bodies.end();)
        it = seen.count(it->first) ? std::next(it) : m_bodies.erase(it);
}
}  // namespace motion::sensor
