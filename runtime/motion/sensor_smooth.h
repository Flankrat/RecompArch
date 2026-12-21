// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/nui_transform_smooth.h, src/kinect_smoothing.h,
// commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled
// contributors, licensed GPL-3.0-or-later.
// https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 13): in namespace motion::sensor, on motion::Body;
// the guest-memory entry point (nui_transform_smooth_guest) is left out.
//
// NuiTransformSmooth, the Kinect library's skeleton filter (Holt's double exponential smoothing of
// each joint, with a jitter radius and a cap on how far the prediction may lead), as FRR read it
// from the game's own code. A real sensor's skeletons go through it once, here: the game's own
// call of the library's filter (Free Riders 827701A0) is answered by the hook without running it,
// because the library was never opened (the hook stands in for the whole NUI library). The
// game's own parameters aren't visible to the host, so the library's defaults are used.
#pragma once

#include "motion/motion_slots.h"

#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace motion::sensor
{
struct SmoothParameters
{
    float smoothing = 0.5f, correction = 0.5f, prediction = 0.5f;
    float jitter_radius = 0.05f, max_deviation_radius = 0.04f;   // metres
};
struct SmoothJoint
{
    Vec3 raw{}, filtered{}, trend{};
    uint32_t frames = 0;   // 0, 1, then 2 for good
};
using SmoothSkeleton = std::array<SmoothJoint, kJoints>;

// One joint of one frame (state: RA_NUI_* of the joint; inferred joints get twice the radii).
Vec3 SmoothJointStep(SmoothJoint& history, Vec3 measured, uint32_t state, const SmoothParameters& p);

// Every body of a frame in place, by tracking id; a body seen for the first time starts from its
// own measurement, bodies that left are forgotten.
class BodySmoother
{
public:
    explicit BodySmoother(SmoothParameters p = {}) : m_p(p) {}
    void Apply(std::vector<Body>& bodies);
    void Reset() { m_bodies.clear(); }

private:
    SmoothParameters m_p;
    std::unordered_map<uint32_t, SmoothSkeleton> m_bodies;
};
}  // namespace motion::sensor
