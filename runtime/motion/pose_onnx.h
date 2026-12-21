// SPDX-License-Identifier: GPL-3.0-or-later
// The pose estimator itself (pose_estimator.h's Open() uses it): ONNX Runtime with the MediaPipe
// person detector and pose model. RecompArch's own interface; pose_onnx.cpp is derived from Free
// Riders Recompiled (its header says how).
//
// Where things are (cmake/pose.cmake puts them there; the packages ship them):
//   Windows  <program folder>/pose/onnxruntime.dll (+ onnxruntime_providers_shared.dll)
//   Linux    <program folder>/pose/libonnxruntime.so.1
//   Android  libonnxruntime.so in the app's native library folder
//   models   <pose folder>/person_detection_mediapipe_2023mar.onnx, pose_estimation_mediapipe_2023mar.onnx
// The runtime is loaded by this code (never linked) and only by OpenOnnxPose, which runs only once
// the player picked a camera mode (owner ruling K1; camera_gate.h counts it).
#pragma once

#include "motion/pose_estimator.h"

#include <filesystem>
#include <memory>
#include <string>

namespace motion
{
std::unique_ptr<PoseEstimator> OpenOnnxPose(std::string& why);

// The folder with the models (and, on Windows and Linux, the runtime). Default: "pose" beside the
// program, or RECOMP_POSE_DIR. The host sets it (Android: the app's folder, where the app copies
// the models from its APK).
void SetPoseFolder(const std::filesystem::path& folder);
std::filesystem::path PoseFolder();

// Whether ONNX Runtime has been loaded into this process (the off-by-default test).
bool OnnxRuntimeLoaded();
}  // namespace motion
