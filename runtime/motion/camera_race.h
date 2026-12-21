// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/camera_race_motion.h, src/camera_arm_activity.h,
// src/camera_leg_activity.h and src/camera_overthrow.h, commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled contributors,
// licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 14): RecompArch's names and layout (one header, the
// bodies in camera_race.cpp); it reads the camera's Kinect v1 skeleton (motion_types.h's sensor
// space) instead of the game's body record, turned into FRR's axes on the way (CameraRaceInput);
// and its answers become family.h's RaMotionRace, the race actions batch 9's hooks already answer
// the game's detectors from (CameraRaceInput::Actions, RecompArch's own mapping).
//
// A webcam has no depth, so the game's depth-based lean / crouch / jump can't see a camera player.
// As FRR does, the race actions come from the pose itself: a lean is the torso's roll against the
// upright stance learnt in the first 0.6 s of standing still; a crouch the hips 20% lower than
// standing for 0.12 s, and its jump the rise back out of it; a lean forward (the board's speed-up)
// the torso pitched 18 degrees; a brake facing the camera square on for 0.2 s; a kick a deliberate
// leg sweep; an item throw a raised forearm swung forward (FRR's "overthrow").
#pragma once

#include "family/family.h"
#include "motion/motion_types.h"

#include <array>
#include <cstdint>
#include <deque>
#include <optional>

namespace motion
{
using P3 = std::array<float, 3>;

// arms that are doing something (raised or moving fast) for 0.3 s: not a brake, not a lean boost
class CameraArmActivity
{
public:
    struct Arm
    {
        P3 shoulder, elbow, wrist;
    };
    void Update(const std::array<Arm, 2>& arms, float dt);
    bool Active() const { return m_hold > 0; }

private:
    std::array<P3, 2> m_previous{};
    std::array<bool, 2> m_seen{};
    float m_hold = 0;
};

// a deliberate leg sweep (the kick), held 0.65 s
class CameraLegActivity
{
public:
    struct Leg
    {
        P3 hip, knee, ankle;
    };
    void Update(const std::array<Leg, 2>& legs, float dt, bool blocked = false);
    bool Active() const { return m_hold > 0; }

private:
    struct Sample
    {
        std::array<float, 2> ankle{}, knee{};
        float age = 0;
        bool stable = false;
    };
    void Reset();
    std::deque<Sample> m_history;
    float m_hold = 0, m_confirmed = 0;
    Sample m_anchor{};
    unsigned m_foot = 0, m_candidateFoot = 0;
    float m_candidateDirection = 0, m_direction = 0;
    bool m_candidate = false, m_episode = false;
};

// a raised forearm, then swung forward within half a second: an item throw
class CameraOverthrow
{
public:
    using Arm = CameraArmActivity::Arm;
    void ClearPulse() { m_fired = false; }
    void Reset() { *this = CameraOverthrow{}; }
    void Update(const P3& shoulderCentre, const std::array<Arm, 2>& arms, float dt);
    bool Fired() const { return m_fired; }

private:
    struct State
    {
        P3 previous{};
        float age = 0;
        bool armed = false, seen = false;
    };
    std::array<State, 2> m_state{};
    bool m_fired = false;
};

// FRR's axes for these: +Y up, +Z TOWARDS the camera, +X the player's LEFT.
struct CameraRacePose
{
    P3 hip, shoulder, leftAnkle, rightAnkle;
    P3 leftShoulder{}, rightShoulder{}, leftHip{}, rightHip{};
    P3 leftElbow{}, leftWrist{}, rightElbow{}, rightWrist{};
    P3 leftKnee{}, rightKnee{};
    std::optional<float> floorY{};   // a fixed floor (a real Kinect); a webcam has none
};

class CameraRaceMotion
{
public:
    // At game pace; the gestures move on only with a new camera picture (sequence): a repeated
    // picture is no evidence of a held gesture.
    void Observe(const CameraRacePose& p, float dt, uint64_t sequence);
    void Update(const CameraRacePose& p, float dt);
    void Reset() { *this = CameraRaceMotion{}; }
    bool Ready() const { return m_ready; }       // calibrated (the upright stance learnt)
    float Lean() const { return m_lean; }        // -1..1, + = the player's right
    bool Crouch() const { return m_crouch; }
    bool Jump() const { return m_jump; }         // the picture the jump fired on
    bool Boost() const { return m_boost; }       // leaning forward
    bool JumpProtected() const { return m_crouchCandidate || m_crouch || m_jump || m_jumpRecovering || m_recovery > 0; }
    bool BrakeReady() const { return m_brakeReady; }
    bool ArmAction() const { return m_arms.Active(); }
    bool KickLeg() const { return m_legs.Active(); }
    bool Overthrow() const { return m_overthrow.Fired(); }
    void ConsumeOverthrow() { m_overthrow.Reset(); }

private:
    CameraArmActivity m_arms;
    CameraLegActivity m_legs;
    CameraOverthrow m_overthrow;
    bool m_boostNeutralRequired = false, m_brakeSideRequired = false, m_neutralCandidate = false, m_sideCandidate = false;
    float m_neutralTime = 0, m_sideTime = 0;
    bool m_jumpRecovering = false, m_hopLatched = false, m_riseCandidate = false, m_brakeReady = false, m_frontCandidate = false;
    float m_lowestHeight = 0, m_previousHeight = 0, m_riseTime = 0, m_frontTime = 0;
    uint64_t m_sequence = 0;
    float m_elapsed = 0;
    bool m_ready = false, m_crouch = false, m_jump = false, m_boost = false, m_crouchCandidate = false, m_boostCandidate = false;
    static constexpr float kUprightRoll = .139626f;   // 8 degrees
    float m_calibration = 0, m_calibrationWait = 0, m_anchorRoll = 0, m_anchorPitch = 0, m_anchorHeight = 0;
    float m_rollSum = 0, m_pitchSum = 0, m_heightSum = 0, m_neutralRoll = 0, m_neutralPitch = 0, m_neutralHeight = 0;
    float m_filteredRoll = 0, m_filteredPitch = 0, m_filteredHeight = 0, m_lean = 0;
    float m_crouchTime = 0, m_boostTime = 0, m_recovery = 0, m_stillTime = 0, m_sinceJump = 0;
};

// One camera player's race actions (RecompArch's part): the skeleton in, RaMotionRace out.
class CameraRaceInput
{
public:
    // One sensor tick: the camera's latest skeleton (sequence: its picture's number) and the time
    // since the last tick. racing: false in the menus (the calibration starts again on the next race).
    void Update(const Joints& joints, uint64_t sequence, float seconds, bool racing);
    // This tick's actions in family.h's terms (as the pad's would be: motion_race.h).
    const RaMotionRace& Actions() const { return m_race; }
    const CameraRaceMotion& Motion() const { return m_motion; }
    // Sensor space (motion_types.h) -> FRR's axes (x and z the other way round).
    static CameraRacePose PoseOf(const Joints& joints);

private:
    CameraRaceMotion m_motion;
    RaMotionRace m_race{};
    bool m_kicking = false;
    float m_kickHeld = 0, m_itemLeft = 0, m_grabHeld = 0;
};
}  // namespace motion
