// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/camera_player.h and src/camera_input.h, commit
// e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled
// contributors, licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 14): started by the host (no SFR_CAMERA variable); the
// camera and the model are opened on its own worker thread (the game never waits for them); the
// capture and the estimator can be replaced (tests: recorded or synthetic pictures, no camera);
// the camera gate's indicator and off switch; a preview copy for the hub's settings page; the
// picture-only "camera image to the game" mode and the tuner are left out.
//
// The camera standing in for the Kinect sensor for player 1: it reads the camera and runs the pose
// model on a thread of its own and hands the motion service the newest skeleton
// (motion_service.h SetCamera). No picture leaves this object: the preview copy goes only to the
// hub's own settings page in the same process; nothing is written to disk or sent.
#pragma once

#include "motion/camera_capture.h"
#include "motion/motion_types.h"
#include "motion/pose_estimator.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace motion
{
struct CameraBody
{
    Joints joints{};
    uint64_t sequence = 0;   // the picture's number (0: none yet)
    double ageMs = -1;       // since that picture was read (-1: none)
};

class CameraPlayer
{
public:
    struct Options
    {
        std::string device;     // the camera by name ("" the first; Android: the front one)
        bool mirrored = false;  // the camera hands over a mirrored picture
        uint32_t width = 640, height = 480;
        // tests: what stands in for the camera / the model (null: the real ones)
        std::function<std::unique_ptr<CameraCapture>(std::string& why)> openCapture;
        std::function<std::unique_ptr<PoseEstimator>(std::string& why)> openEstimator;
    };
    explicit CameraPlayer(Options options);
    ~CameraPlayer();   // stops the thread and closes the camera at once

    // The newest skeleton found (CameraBody.sequence 0 while there's none).
    CameraBody Latest() const;
    // The menus (hands are a cursor there) or a race.
    void SetInMenu(bool inMenu) { m_inMenu = inMenu; }
    // Opening, running, or failed (why).
    enum class State
    {
        opening,
        running,
        failed,
        stopped
    };
    State GetState() const { return m_state.load(); }
    std::string Why() const;
    // The settings page's preview: while on, each picture is copied for Preview (in this process only).
    void SharePreview(bool on) { m_sharing = on; }
    bool Preview(PoseImage& image, PoseLandmarks& body, bool& found) const;
    // Pictures read and bodies found so far (for the log and tests).
    uint64_t Pictures() const { return m_pictures.load(); }
    uint64_t Found() const { return m_found.load(); }
    // Stop now (the badge, the hotkey, "camera-off"): the camera closes before this returns.
    void Stop();

private:
    void Run(std::stop_token stop);
    Options m_options;
    std::atomic<State> m_state{State::opening};
    std::atomic<bool> m_inMenu{true}, m_sharing{false};
    std::atomic<uint64_t> m_pictures{0}, m_found{0};
    mutable std::mutex m_lock;
    std::string m_why;
    Joints m_joints{};
    uint64_t m_sequence = 0;
    std::chrono::steady_clock::time_point m_at{};
    PoseImage m_preview;
    PoseLandmarks m_previewBody{};
    bool m_previewFound = false;
    std::jthread m_worker;
};

// The game's body input setting (config.ini [Input] body_input) -> the camera player, or null.
// "controller" (the default) and anything unknown: null, and nothing camera-related runs (no
// device listing, no permission, no model). "webcam": a camera player (it opens the camera and
// the model on its own thread). Batch 13 adds "kinect1" / "kinect2" (its own sensors).
bool BodyInputUsesWebcam(const std::string& bodyInput);
std::shared_ptr<CameraPlayer> StartCameraFor(const std::string& bodyInput, CameraPlayer::Options options);

// Who drives player 1 (FRR's CameraInputSelection): the camera, unless a control was touched in
// the last 1.5 s (the pad takes over while touched) or the camera's body is older than half a second.
class CameraInputSelection
{
public:
    bool Update(const Pad& pad, double poseAgeMs, double nowSeconds);

private:
    double m_lastController = -1e9;
};
}  // namespace motion
