// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/pose_skeleton.h and src/pose_nui_joints.h, commit
// e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled
// contributors, licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 14): motion_types.h's Joints and joint numbers; the
// picture-only (no world points) mapping is left out: the MediaPipe model always gives them.
//
// The twenty joints of a Kinect v1 skeleton (sensor space, metres: motion_types.h) from the pose
// model's seventeen points.
#pragma once

#include "motion/motion_types.h"
#include "motion/pose_estimator.h"

#include <array>
#include <cstdint>

namespace motion
{
// The distance the camera player stands at and the shoulder half-width the body is scaled to (a
// webcam can't measure either; FRR's standing pose, the same as motion_body's).
constexpr float kPoseDistance = 2.5f, kPoseShoulderHalfWidth = 0.18f;

// The 17 points ALREADY PLACED in sensor space (metres) -> the 20 joints: the model's wrists are
// the hands and its nose the head; the wrists are put most of the way down the forearm, the feet
// just past the ankles, the spine between hips and shoulders. A made joint is as sure (0 not
// tracked, 1 inferred, 2 tracked) as the least sure point it's made from. Batch 13's Kinect
// skeleton places the points on its depth picture and calls this too, so both name joints alike.
void PoseNuiJoints(const std::array<Vec3, pose_point::count>& points, const std::array<uint32_t, pose_point::count>& states,
                   Joints& joints, std::array<uint32_t, kJoints>& jointStates);

// A camera's points -> joints, from the model's world (hip-relative) points: hips pinned at
// kPoseDistance, one scale that makes the shoulders kPoseShoulderHalfWidth * 2 wide. False when
// the torso isn't believable (joints left alone). A camera faces the player, so the player's
// right hand is on the picture's left; a camera that hands over a mirrored picture (phone
// webcam apps often do; nothing in a picture tells) is turned back first when mirrored is set.
bool PoseToJoints(const PoseLandmarks& landmarks, uint32_t width, uint32_t height, Joints& joints, bool mirrored = false);
}  // namespace motion
