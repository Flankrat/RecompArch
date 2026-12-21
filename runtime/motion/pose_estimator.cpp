// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/pose_estimator.cpp and src/pose_estimator_none.cpp,
// commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled
// contributors, licensed GPL-3.0-or-later.
// https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 13): see pose_estimator.h. The estimator itself (ONNX
// Runtime + the MediaPipe models) is batch 14's: until it lands, Open() answers "no pose model".
#include "motion/pose_estimator.h"
#ifdef RECOMP_HAS_POSE
#include "motion/pose_onnx.h"
#endif

#include <atomic>
#include <mutex>

namespace motion
{
namespace
{
std::mutex s_lock;
PoseEstimator::Factory s_testFactory;
std::atomic<uint32_t> s_openCalls{0};

// Batch 14 (webcam pose) replaces this with its ONNX Runtime estimator; the Kinect backends
// (sensor_kinect.cpp) call Open() and need nothing else.
std::unique_ptr<PoseEstimator> OpenBuiltIn(std::string& why)
{
#ifdef RECOMP_HAS_POSE
    return OpenOnnxPose(why);   // (batch 14: ONNX Runtime + the MediaPipe models, pose_onnx.h)
#else
    why = "no-pose-model (this build has no pose estimator: ONNX Runtime's headers weren't downloaded)";
    return nullptr;
#endif
}
}  // namespace

PoseEstimator::~PoseEstimator() = default;

std::unique_ptr<PoseEstimator> PoseEstimator::Open(std::string& why)
{
    s_openCalls++;
    Factory test;
    {
        std::lock_guard g(s_lock);
        test = s_testFactory;
    }
    return test ? test(why) : OpenBuiltIn(why);
}

void PoseEstimator::SetFactoryForTest(Factory factory)
{
    std::lock_guard g(s_lock);
    s_testFactory = std::move(factory);
}

uint32_t PoseEstimator::OpenCalls() { return s_openCalls.load(); }
}  // namespace motion
