// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/pose_estimator.h and src/camera_capture.h, struct
// CameraFrame, commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders
// Recompiled contributors, licensed GPL-3.0-or-later.
// https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 13): in namespace motion; the picture type is
// PoseImage; the RTMPose SimCC decode is left out; the estimator is opened through
// PoseEstimator::Open(), which the webcam batch (14) fills in.
//
// THE ONE POSE PIPELINE. Two inputs need a body from a colour picture: a webcam (batch 14) and a
// Kinect on its open driver (batch 13: libfreenect / libfreenect2 give only the cameras, no
// skeleton, so the skeleton is built from this model's landmarks placed on the depth picture,
// sensor_depth.h). Both use this one interface and the same model, ONNX Runtime and the
// MediaPipe pose models (owner ruling K1); nothing here loads either. Until batch 14 lands its
// estimator, Open() finds none and a Kinect gives the game its depth picture with nobody in it
// (sensor_kinect.h says so in the log and to the hub).
//
// Rules (FRR-STUDY 5.2, owner rulings K1/K2): an estimator is opened only after the player chose a
// camera or Kinect mode; it never keeps or sends a picture.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace motion
{
// The seventeen body points, in the order COCO numbers them.
namespace pose_point
{
constexpr uint32_t nose = 0, eye_left = 1, eye_right = 2, ear_left = 3, ear_right = 4;
constexpr uint32_t shoulder_left = 5, shoulder_right = 6, elbow_left = 7, elbow_right = 8;
constexpr uint32_t wrist_left = 9, wrist_right = 10, hip_left = 11, hip_right = 12;
constexpr uint32_t knee_left = 13, knee_right = 14, ankle_left = 15, ankle_right = 16;
constexpr uint32_t count = 17;
}  // namespace pose_point

// One point, in the picture's pixels, with the model's confidence (0..1).
struct PoseLandmark
{
    float x = 0, y = 0, score = 0;
    // Hip-relative metres, oriented like the picture: +X right, +Y down, +Z away from the
    // camera (MediaPipe's world landmarks). A model without them leaves has_world false.
    std::array<float, 3> world{};
    bool has_world = false;
};
using PoseLandmarks = std::array<PoseLandmark, pose_point::count>;

// A colour picture: BGRA, 4 bytes a pixel, rows top first, no padding.
struct PoseImage
{
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> bgra;
    uint64_t number = 0;   // counts up with each new picture
};

// Finds one body in a picture. One model, one session, one thread: estimate() runs on the
// camera's (or sensor's) own worker thread, never on the game's.
class PoseEstimator
{
public:
    virtual ~PoseEstimator();
    // False when the model found nobody it is sure of.
    virtual bool Estimate(const PoseImage& image, PoseLandmarks& landmarks) = 0;

    // The model, ready to use; null (why says it) when there is none: no runtime, no model file,
    // or this build has no estimator yet (before batch 14).
    static std::unique_ptr<PoseEstimator> Open(std::string& why);

    // Tests: what Open() gives instead (null factory: back to the real one).
    using Factory = std::function<std::unique_ptr<PoseEstimator>(std::string& why)>;
    static void SetFactoryForTest(Factory factory);
    // How many times Open() was called (the off-by-default test: none while the mode is
    // Controller).
    static uint32_t OpenCalls();
};
}  // namespace motion
