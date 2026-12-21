// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/pose_skeleton.cpp and src/pose_nui_joints.h, commit
// e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled
// contributors, licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 14): see pose_skeleton.h.
#include "motion/pose_skeleton.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace motion
{
namespace
{
Vec3 Middle(Vec3 a, Vec3 b) { return (a + b) * 0.5f; }
Vec3 Between(Vec3 from, Vec3 to, float part) { return from + (to - from) * part; }
}  // namespace

void PoseNuiJoints(const std::array<Vec3, pose_point::count>& points, const std::array<uint32_t, pose_point::count>& states,
                   Joints& joints, std::array<uint32_t, kJoints>& jointStates)
{
    const auto set = [&](uint32_t to, uint32_t from) {
        joints[to] = points[from];
        jointStates[to] = states[from];
    };
    set(joint::shoulder_right, pose_point::shoulder_right);
    set(joint::shoulder_left, pose_point::shoulder_left);
    set(joint::elbow_right, pose_point::elbow_right);
    set(joint::elbow_left, pose_point::elbow_left);
    set(joint::hand_right, pose_point::wrist_right);
    set(joint::hand_left, pose_point::wrist_left);
    set(joint::hip_right, pose_point::hip_right);
    set(joint::hip_left, pose_point::hip_left);
    set(joint::knee_right, pose_point::knee_right);
    set(joint::knee_left, pose_point::knee_left);
    set(joint::ankle_right, pose_point::ankle_right);
    set(joint::ankle_left, pose_point::ankle_left);
    set(joint::head, pose_point::nose);
    const auto made = [&](uint32_t to, Vec3 at, uint32_t a, uint32_t b) {
        joints[to] = at;
        jointStates[to] = std::min(jointStates[a], jointStates[b]);
    };
    made(joint::wrist_right, Between(joints[joint::elbow_right], joints[joint::hand_right], 0.9f), joint::elbow_right, joint::hand_right);
    made(joint::wrist_left, Between(joints[joint::elbow_left], joints[joint::hand_left], 0.9f), joint::elbow_left, joint::hand_left);
    const auto foot = [](Vec3 ankle) { return Vec3{ankle.x, ankle.y - 0.05f, ankle.z - 0.08f}; };
    made(joint::foot_right, foot(joints[joint::ankle_right]), joint::ankle_right, joint::ankle_right);
    made(joint::foot_left, foot(joints[joint::ankle_left]), joint::ankle_left, joint::ankle_left);
    made(joint::hip_center, Middle(joints[joint::hip_left], joints[joint::hip_right]), joint::hip_left, joint::hip_right);
    made(joint::shoulder_center, Middle(joints[joint::shoulder_left], joints[joint::shoulder_right]), joint::shoulder_left,
         joint::shoulder_right);
    made(joint::spine, Between(joints[joint::hip_center], joints[joint::shoulder_center], 0.5f), joint::hip_center, joint::shoulder_center);
}

bool PoseToJoints(const PoseLandmarks& given, uint32_t width, uint32_t height, Joints& joints, bool mirrored)
{
    if (!width || !height) return false;
    using namespace pose_point;
    PoseLandmarks landmarks = given;
    // world points come together: a partial or broken pose is no pose
    for (const auto& p : landmarks)
    {
        if (!p.has_world || !std::isfinite(p.score)) return false;
        for (const float axis : p.world)
            if (!std::isfinite(axis) || std::fabs(axis) > 10.0f) return false;
    }
    if (mirrored)
    {
        // every point to the other side, and the sides swap names (a model shown a mirrored person
        // calls their right hand the left)
        for (auto& p : landmarks)
        {
            p.x = float(width) - p.x;
            p.world[0] = -p.world[0];
        }
        for (const auto& pair : {std::pair{shoulder_left, shoulder_right}, {elbow_left, elbow_right}, {wrist_left, wrist_right},
                                 {hip_left, hip_right}, {knee_left, knee_right}, {ankle_left, ankle_right}, {eye_left, eye_right},
                                 {ear_left, ear_right}})
            std::swap(landmarks[pair.first], landmarks[pair.second]);
    }
    // the torso decides whether there is a body at all (limbs at the picture's edge are guesses)
    const float torso = std::min(std::min(landmarks[shoulder_left].score, landmarks[shoulder_right].score),
                                 std::min(landmarks[hip_left].score, landmarks[hip_right].score));
    if (torso <= 0) return false;
    const auto& l = landmarks[shoulder_left].world;
    const auto& r = landmarks[shoulder_right].world;
    const float span = std::hypot(l[0] - r[0], l[1] - r[1], l[2] - r[2]);
    if (span < 0.05f || span > 2.0f) return false;   // a collapsed or impossible body

    // one scale: the shoulders as wide as the standing player's. The model's X is the picture's
    // right and Y its down; the sensor's +x is the player's right (the picture's left) and +y up.
    const float metres = kPoseShoulderHalfWidth * 2.0f / span;
    const auto& hl = landmarks[hip_left].world;
    const auto& hr = landmarks[hip_right].world;
    const float cx = (hl[0] + hr[0]) * 0.5f, cy = (hl[1] + hr[1]) * 0.5f, cz = (hl[2] + hr[2]) * 0.5f;
    std::array<Vec3, count> points{};
    std::array<uint32_t, count> states{};
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto& w = landmarks[i].world;
        points[i] = {(cx - w[0]) * metres, (cy - w[1]) * metres, kPoseDistance + (w[2] - cz) * metres};
        states[i] = 2;   // (a camera's points are all taken as tracked)
    }
    std::array<uint32_t, kJoints> jointStates{};
    PoseNuiJoints(points, states, joints, jointStates);
    return true;
}
}  // namespace motion
