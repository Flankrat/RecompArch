// SPDX-License-Identifier: GPL-3.0-or-later
// A real Kinect as the motion service's body source (batch 13). The worker's tracking (Tracker:
// the pose on each new colour picture placed by the newest depth, a body leaving after half a
// second unseen, the player cut out of each new depth picture; for a Kinect v2, its depth and
// skeleton moved into a virtual Kinect v1) is derived from Free Riders Recompiled
// (src/kinect_sensor_freenect.cpp FreenectKinect::track and src/kinect_sensor_freenect2.cpp
// FreenectKinectV2::run, commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the
// Free Riders Recompiled contributors, licensed GPL-3.0-or-later.
// https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 13): the device side is a separate library behind
// kinect_driver.h, so this part runs on a driver's frames (tests feed made-up ones); the
// skeleton goes out as motion::Body; FRR's depth-view settings (tuner) are not carried.
//
// THE CAMERA RULES (FRR-STUDY 5.2, owner rulings K1/K2), which this file keeps:
//   * nothing here runs until a game started with a Kinect mode chosen (the motion service makes a
//     KinectSensor only then): with Controller, the default, the driver library is never loaded,
//     no USB device is listed and the pose model is never opened;
//   * no picture is kept beyond the newest one, written anywhere or sent anywhere;
//   * Close() (the hub's one-click "off", a stop, a crash of the game's process ends it anyway)
//     stops the cameras at once.
// The microphone array of the Kinect is not opened at all.
#pragma once

#include "motion/kinect_driver.h"
#include "motion/motion_slots.h"
#include "motion/pose_estimator.h"
#include "motion/sensor_depth.h"
#include "motion/sensor_smooth.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace motion
{
// What the motion service reads from a sensor (a Kinect here; tests use their own).
class BodySensor
{
public:
    virtual ~BodySensor() = default;
    // The newest bodies (each with its sensor tracking id) and when they were seen (steady
    // microseconds, SensorNowUs); false before any.
    virtual bool Bodies(std::vector<Body>& out, uint64_t& seenUs) = 0;
    // The newest Kinect v1 depth-and-player picture (320x240 values, mm << 3 | player); false
    // before any.
    virtual bool Depth(std::vector<uint16_t>& out) = 0;
    // "Kinect v1" / "Kinect v2"
    virtual const char* Model() const = 0;
    // The sensor stopped (unplugged): why. Empty while it runs.
    virtual std::string Failure() const { return {}; }
};

// The steady clock the sensor stamps bodies with (microseconds)
uint64_t SensorNowUs();

// The game's [Input] body_input (config.h; batch 14's setting) as a sensor model: RK_MODEL_V1
// for "kinect1", RK_MODEL_V2 for "kinect2", 0 (no sensor) for anything else: the default
// "controller", "webcam" and an unset or unknown value included.
uint32_t KinectModelForSetting(const std::string& value);

namespace sensor
{
// One driver's frames -> bodies and the game's depth picture. Not thread-safe; the sensor's
// worker owns it.
class Tracker
{
public:
    explicit Tracker(uint32_t model) : m_model(model) {}
    // estimator may be null (no pose model): the depth picture still comes, with nobody in it.
    void Step(const RkFrame& frame, PoseEstimator* estimator, uint64_t nowUs);

    const std::vector<Body>& Bodies() const { return m_bodies; }
    uint64_t BodiesUs() const { return m_bodyUs; }
    const std::vector<uint16_t>& Depth() const { return m_depthOut; }
    uint64_t DepthCount() const { return m_depthCount; }
    uint64_t Poses() const { return m_poses; }
    uint32_t CutPixels() const { return m_cut; }
    // A Kinect v2's virtual v1 (the fit view; the same view moves its skeleton)
    const DepthView& View() const { return m_view; }

private:
    void PublishBody(uint64_t nowUs);
    uint32_t m_model;
    uint64_t m_depthSeen = 0, m_colourSeen = 0;
    DepthMillimetres m_depth;   // the newest depth (v1 320x240; v2 512x424)
    DepthCamera m_camera;       // its lens
    ColourDepthGrid m_grid;     // v2: colour -> depth
    PoseImage m_colour;
    SkeletonJoints m_joints{};
    JointStates m_states{};
    bool m_haveBody = false;
    uint64_t m_bodyAt = 0, m_bodyUs = 0, m_depthCount = 0, m_poses = 0;
    uint32_t m_trackingId = 0, m_nextId = 1, m_cut = 0;
    std::vector<Body> m_bodies;
    std::vector<uint8_t> m_index, m_bodyIndex;
    std::vector<float> m_points;
    std::vector<uint16_t> m_depthOut;
    DepthView m_view;
};
}  // namespace sensor

class KinectSensor final : public BodySensor
{
public:
    // Loads the driver library (the first time), opens the sensor (RK_MODEL_V1 / V2) and the pose
    // model, starts the worker. Null with why when any of it fails (nothing left open).
    static std::unique_ptr<KinectSensor> Open(uint32_t model, std::string& why);
    ~KinectSensor() override;   // stops the cameras

    bool Bodies(std::vector<Body>& out, uint64_t& seenUs) override;
    bool Depth(std::vector<uint16_t>& out) override;
    const char* Model() const override { return m_model == RK_MODEL_V2 ? "Kinect v2" : "Kinect v1"; }
    std::string Failure() const override;
    // Whether a skeleton can be made (a pose model was found)
    bool HasPose() const { return m_estimator != nullptr; }

    // Whether the driver library beside the program loads and is of this version (loads it; opens
    // no device). The library's file name, for the checks of a build.
    static bool DriverAvailable(std::string& why);
    static const char* DriverFileName();

    // Tests: the driver to use instead of the library (null: the library again), and how many
    // times a driver was asked for (the off-by-default test: none while the mode is Controller).
    using DriverLoader = std::function<const RkDriver*(std::string& why)>;
    static void SetDriverLoaderForTest(DriverLoader loader);
    static uint32_t DriverLoads();

private:
    KinectSensor(const RkDriver* driver, void* device, uint32_t model, std::unique_ptr<PoseEstimator> estimator);
    void Run();

    const RkDriver* m_driver;
    void* m_device;
    uint32_t m_model;
    std::unique_ptr<PoseEstimator> m_estimator;
    sensor::Tracker m_tracker;
    sensor::BodySmoother m_smoother;
    std::atomic<bool> m_stopping{false};
    std::thread m_worker;
    mutable std::mutex m_lock;
    std::vector<Body> m_bodies;
    uint64_t m_bodiesUs = 0;
    bool m_haveBodies = false;
    std::vector<uint16_t> m_depth;
    std::string m_failure;
};
}  // namespace motion
