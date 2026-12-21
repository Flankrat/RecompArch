// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/pose_mediapipe.h, commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled contributors,
// licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 14): namespace motion, PoseImage, comments.
//
// The model-independent parts of the MediaPipe pose pipeline (no ONNX Runtime here, so the tests
// check them alone): the person detector's 2254 anchors and its decode into a crop, the model
// inputs cut from a picture, and the pose model's 39 landmarks (33 body points + 2 for the next
// crop...) decoded into pose_estimator.h's 17 COCO points with their world (hip-relative metres)
// positions.
#pragma once

#include "motion/pose_estimator.h"

#include <array>
#include <optional>
#include <span>
#include <vector>

namespace motion
{
// A square crop in picture pixels (centre, half side), turned by angle (radians) back to the
// picture; an upright person has angle 0.
struct PoseRegion
{
    float x = 0, y = 0, radius = 0, angle = 0;
};
constexpr size_t kPersonAnchors = 2254;
std::array<float, 2> PersonAnchor(size_t index);
// The best detection above threshold (scores are logits) as the crop the pose model wants.
std::optional<PoseRegion> DecodePerson(std::span<const float> boxes, std::span<const float> scores, uint32_t width,
                                       uint32_t height, float threshold);
// Detector input: 224x224 RGB NCHW in [-1, 1]; pose input: 256x256 RGB NHWC in [0, 1].
std::vector<float> MediaPipeInput(const PoseImage& image, const PoseRegion& region, bool detector);
// The pose model's outputs (195 = 39 x 5 image values, 117 = 39 x 3 world values, a confidence)
// into the 17 points; next: the crop for the next picture (tracking without the detector).
bool DecodeMediaPipe(std::span<const float> image, std::span<const float> world, float confidence, const PoseRegion& region,
                     float threshold, PoseLandmarks& out, std::optional<PoseRegion>& next);
}  // namespace motion
