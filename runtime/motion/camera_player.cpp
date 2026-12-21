// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/camera_player.cpp and src/camera_input.h, commit
// e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled
// contributors, licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 14): see camera_player.h.
#include "motion/camera_player.h"
#include "motion/camera_gate.h"
#include "motion/pose_filter.h"
#include "motion/pose_skeleton.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace motion
{
CameraPlayer::CameraPlayer(Options options) : m_options(std::move(options))
{
    m_worker = std::jthread([this](std::stop_token stop) { Run(stop); });
}

CameraPlayer::~CameraPlayer() { Stop(); }

void CameraPlayer::Stop()
{
    if (m_worker.joinable())
    {
        m_worker.request_stop();
        m_worker.join();   // (the worker closes the camera on its way out)
    }
}

std::string CameraPlayer::Why() const
{
    std::lock_guard g(m_lock);
    return m_why;
}

CameraBody CameraPlayer::Latest() const
{
    std::lock_guard g(m_lock);
    CameraBody b;
    b.joints = m_joints;
    b.sequence = m_sequence;
    b.ageMs = m_sequence ? std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - m_at).count() : -1;
    return b;
}

bool CameraPlayer::Preview(PoseImage& image, PoseLandmarks& body, bool& found) const
{
    std::lock_guard g(m_lock);
    if (!m_preview.number || m_preview.number == image.number) return false;
    image = m_preview;
    body = m_previewBody;
    found = m_previewFound;
    return true;
}

void CameraPlayer::Run(std::stop_token stop)
{
    const auto fail = [&](const std::string& why) {
        std::lock_guard g(m_lock);
        m_why = why;
        m_state = State::failed;
        CameraLogf("camera: not used: %s\n", why.c_str());
    };
    std::string why;
    std::unique_ptr<CameraCapture> camera =
        m_options.openCapture ? m_options.openCapture(why) : CameraCapture::Open(m_options.width, m_options.height, m_options.device, why);
    if (!camera) return fail(why.empty() ? "no camera" : why);
    CameraGate::Opened(camera->Name());
    std::unique_ptr<PoseEstimator> estimator = m_options.openEstimator ? m_options.openEstimator(why) : PoseEstimator::Open(why);
    if (!estimator)
    {
        camera.reset();
        CameraGate::Closed();
        return fail(why.empty() ? "no pose model" : why);
    }
    m_state = State::running;

    PoseSmoothing smoothing = PoseSmoothing::FromEnvironment();
    PoseStabilizer stabilizer = PoseStabilizer::FromEnvironment();
    CameraFrame frame;
    PoseLandmarks landmarks{};
    Joints mapped{};
    auto lastPicture = std::chrono::steady_clock::now(), reported = lastPicture;
    uint64_t estimates = 0, held = 0, foundCount = 0;
    double spent = 0;
    while (!stop.stop_requested())
    {
        if (!camera->Next(frame))
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        m_pictures++;
        const auto started = std::chrono::steady_clock::now();
        const double interval = std::chrono::duration<double>(started - lastPicture).count();
        lastPicture = started;
        bool body = estimator->Estimate(frame, landmarks);
        if (body)
        {
            // limb points the body can't have reached are held first, then everything is smoothed
            // where the model read it, before the picture becomes metres
            stabilizer.Stabilize(landmarks, interval);
            held += stabilizer.Held();
            smoothing.Smooth(landmarks, interval);
            body = PoseToJoints(landmarks, frame.width, frame.height, mapped, m_options.mirrored);
        }
        else
        {
            stabilizer.Forget();
            smoothing.Forget();
        }
        spent += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        ++estimates;
        {
            std::lock_guard g(m_lock);
            if (body)
            {
                m_joints = mapped;
                m_sequence = frame.number ? frame.number : m_sequence + 1;
                m_at = std::chrono::steady_clock::now();
                m_found++;
                foundCount++;
            }
            if (m_sharing)
            {
                m_preview = frame;
                m_previewBody = landmarks;
                m_previewFound = body;
            }
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - reported >= std::chrono::seconds(10))
        {
            CameraLogf("camera: %llu pictures, %llu with a body, %.1f ms each, %llu points held\n", (unsigned long long)estimates,
                         (unsigned long long)foundCount, estimates ? spent / double(estimates) : 0.0, (unsigned long long)held);
            reported = now;
            estimates = held = foundCount = 0;
            spent = 0;
        }
    }
    estimator.reset();
    camera.reset();   // (the camera's light goes off here)
    m_state = State::stopped;
    CameraGate::Closed();
}

bool BodyInputUsesWebcam(const std::string& bodyInput) { return bodyInput == "webcam"; }

std::shared_ptr<CameraPlayer> StartCameraFor(const std::string& bodyInput, CameraPlayer::Options options)
{
    if (!BodyInputUsesWebcam(bodyInput)) return nullptr;   // (Off: nothing camera-related runs)
    return std::make_shared<CameraPlayer>(std::move(options));
}

bool CameraInputSelection::Update(const Pad& pad, double poseAgeMs, double now)
{
    // the stick dead zone of the posed menu skeleton; the mapped pad includes the keyboard
    const auto moved = [](int16_t axis) { return std::abs(int(axis)) > kLeftDead; };
    if (pad.connected &&
        (pad.buttons || pad.lt > 30 || pad.rt > 30 || moved(pad.lx) || moved(pad.ly) || moved(pad.rx) || moved(pad.ry)))
        m_lastController = now;
    const bool controller = now - m_lastController < 1.5;
    return !controller && std::isfinite(poseAgeMs) && poseAgeMs >= 0 && poseAgeMs <= 500;
}
}  // namespace motion
