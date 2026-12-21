// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/camera_race_motion.h, src/camera_arm_activity.h,
// src/camera_leg_activity.h and src/camera_overthrow.h, commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled contributors,
// licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 14): see camera_race.h. CameraRaceInput (the end of
// this file) is RecompArch's own.
#include "motion/camera_race.h"

#include <algorithm>
#include <cmath>

namespace motion
{
namespace
{
float Distance(const P3& a, const P3& b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }
bool Finite(const P3& p) { return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]); }
}  // namespace

// ---------------------------------------------------------------- arms, legs, the throw
void CameraArmActivity::Update(const std::array<Arm, 2>& arms, float dt)
{
    m_hold = std::max(0.f, m_hold - dt);
    for (unsigned i = 0; i < 2; ++i)
    {
        const Arm& a = arms[i];
        const float upper = Distance(a.shoulder, a.elbow), lower = Distance(a.elbow, a.wrist);
        bool valid = upper > .08f && upper < .75f && lower > .08f && lower < .75f && Finite(a.shoulder) && Finite(a.elbow) && Finite(a.wrist);
        if (!valid)
        {
            m_seen[i] = false;
            continue;
        }
        P3 relative{};
        for (unsigned axis = 0; axis < 3; ++axis) relative[axis] = a.wrist[axis] - a.shoulder[axis];
        const float movement = m_seen[i] ? Distance(relative, m_previous[i]) : 0;
        const bool raised = a.wrist[1] > a.shoulder[1] + .05f;
        if (raised || (m_seen[i] && movement > .01f && movement / dt > .8f)) m_hold = .3f;
        m_previous[i] = relative;
        m_seen[i] = true;
    }
}

void CameraLegActivity::Reset()
{
    m_history.clear();
    m_hold = m_confirmed = 0;
    m_candidate = m_episode = false;
}

void CameraLegActivity::Update(const std::array<Leg, 2>& legs, float dt, bool blocked)
{
    if (blocked || !std::isfinite(dt) || dt <= 0 || dt > .25f) return Reset();
    Sample current;
    for (unsigned i = 0; i < 2; ++i)
    {
        const Leg& l = legs[i];
        if (!Finite(l.hip) || !Finite(l.knee) || !Finite(l.ankle)) return Reset();
        const float upper = Distance(l.hip, l.knee), lower = Distance(l.knee, l.ankle);
        if (upper < .1f || upper > .85f || lower < .1f || lower > .85f) return Reset();
        current.ankle[i] = l.ankle[2] - l.hip[2];
        current.knee[i] = l.knee[2] - l.hip[2];
    }
    m_hold = std::max(0.f, m_hold - dt);
    for (auto& s : m_history) s.age += dt;
    while (!m_history.empty() && m_history.front().age > .5f) m_history.pop_front();
    if (!m_history.empty())
    {
        bool stable = true;
        for (unsigned i = 0; i < 2; ++i)
            stable = stable && std::abs(current.ankle[i] - m_history.back().ankle[i]) < .025f &&
                     std::abs(current.knee[i] - m_history.back().knee[i]) < .025f;
        if (stable) current.stable = true, m_history.back().stable = true;
    }
    bool swept = false;
    Sample anchor;
    unsigned foot = 0;
    for (const auto& old : m_history)
        for (unsigned i = 0; i < 2; ++i)
        {
            if (!old.stable) continue;   // an isolated pose error can't become the return-step anchor
            const float a = current.ankle[i] - old.ankle[i], k = current.knee[i] - old.knee[i];
            if (std::abs(a) >= .08f && std::abs(k) >= .025f && a * k > 0 && std::abs(current.ankle[1 - i] - old.ankle[1 - i]) < .05f &&
                std::abs(current.knee[1 - i] - old.knee[1 - i]) < .05f)
                swept = true, anchor = old, foot = i;
        }
    const float direction = current.ankle[foot] - anchor.ankle[foot];
    m_confirmed = swept && m_candidate && foot == m_candidateFoot && direction * m_candidateDirection > 0 ? m_confirmed + dt : 0;
    m_candidate = swept;
    m_candidateFoot = foot;
    m_candidateDirection = direction;
    if (m_confirmed >= .03f && !m_episode)
    {
        m_anchor = anchor;
        m_foot = foot;
        m_direction = current.ankle[foot] - anchor.ankle[foot];
        m_episode = true;
        m_hold = .65f;
    }
    // a confirmed step stays intentional while it is held; crossing back ends the extension
    if (m_episode && (current.ankle[m_foot] - m_anchor.ankle[m_foot]) * m_direction > 0 &&
        std::abs(current.ankle[m_foot] - m_anchor.ankle[m_foot]) >= .06f && (current.knee[m_foot] - m_anchor.knee[m_foot]) * m_direction > 0 &&
        std::abs(current.knee[m_foot] - m_anchor.knee[m_foot]) >= .02f && std::abs(current.ankle[1 - m_foot] - m_anchor.ankle[1 - m_foot]) < .05f &&
        std::abs(current.knee[1 - m_foot] - m_anchor.knee[1 - m_foot]) < .05f)
        m_hold = .65f;
    if (m_hold == 0) m_episode = false;
    m_history.push_back(current);
    if (m_history.size() > 64) m_history.pop_front();
}

void CameraOverthrow::Update(const P3& shoulderCentre, const std::array<Arm, 2>& arms, float dt)
{
    m_fired = false;
    for (unsigned i = 0; i < 2; ++i)
    {
        const Arm& a = arms[i];
        State& s = m_state[i];
        const bool valid = std::isfinite(dt) && dt > 0 && dt <= .25f && Finite(shoulderCentre) && Finite(a.shoulder) && Finite(a.elbow) &&
                           Finite(a.wrist);
        const float x = a.wrist[0] - a.elbow[0], y = a.wrist[1] - a.elbow[1], z = a.wrist[2] - a.elbow[2];
        const float length = std::hypot(x, y, z), upper = Distance(a.elbow, a.shoulder);
        if (!valid || length <= .08f || length >= .75f || upper <= .08f || upper >= .75f)
        {
            s = {};
            continue;
        }
        s.age += dt;
        if (s.age > .5f) s.armed = false;
        const float movement = s.seen ? Distance(a.wrist, s.previous) : 0;
        if (s.armed && z / length > .8f && movement > .01f) m_fired = true, s.armed = false;
        else if (a.wrist[1] > shoulderCentre[1] && y / length > .6f) s.armed = true, s.age = 0;
        s.previous = a.wrist;
        s.seen = true;
    }
}

// ---------------------------------------------------------------- the race motion
void CameraRaceMotion::Observe(const CameraRacePose& p, float dt, uint64_t sequence)
{
    m_jump = false;
    m_overthrow.ClearPulse();
    if (!sequence || !std::isfinite(dt) || dt <= 0 || dt > .25f) return Reset();
    m_elapsed += dt;
    if (sequence == m_sequence)
    {
        // the same picture again: a stalled camera starts the calibration over after 0.25 s
        if (m_elapsed > .25f)
        {
            Reset();
            m_sequence = sequence;
            m_elapsed = .3f;
        }
        return;
    }
    const float interval = m_elapsed;
    m_elapsed = 0;
    Update(p, interval);
    m_sequence = sequence;
}

void CameraRaceMotion::Update(const CameraRacePose& p, float dt)
{
    m_jump = false;
    m_overthrow.ClearPulse();
    for (const auto& point : {p.hip, p.shoulder, p.leftAnkle, p.rightAnkle})
        if (!Finite(point)) return Reset();
    const float y = p.shoulder[1] - p.hip[1];
    const float height = p.hip[1] - (p.floorY ? *p.floorY : std::min(p.leftAnkle[1], p.rightAnkle[1]));
    if (!std::isfinite(dt) || dt <= 0 || dt > .25f || y < .15f || y > 1.2f || (!p.floorY && (height < .25f || height > 1.8f))) return Reset();
    m_arms.Update({CameraArmActivity::Arm{p.leftShoulder, p.leftElbow, p.leftWrist}, CameraArmActivity::Arm{p.rightShoulder, p.rightElbow, p.rightWrist}}, dt);
    m_overthrow.Update(p.shoulder, {CameraOverthrow::Arm{p.leftShoulder, p.leftElbow, p.leftWrist}, CameraOverthrow::Arm{p.rightShoulder, p.rightElbow, p.rightWrist}}, dt);
    if (m_arms.Active())
    {
        m_boostNeutralRequired = m_brakeSideRequired = true;
        m_neutralCandidate = m_sideCandidate = false;
        m_neutralTime = m_sideTime = 0;
    }
    const float roll = std::atan2(p.hip[0] - p.shoulder[0], y);
    const float pitch = std::atan2(p.shoulder[2] - p.hip[2], y);
    if (!m_ready)
    {
        m_calibrationWait += dt;
        if (m_arms.Active())
        {
            m_calibration = 0;
            return;
        }
        if (m_calibration == 0 || std::abs(roll - m_anchorRoll) > .0873f || std::abs(pitch - m_anchorPitch) > .0873f ||
            std::abs(height - m_anchorHeight) > m_anchorHeight * .15f)
        {
            m_anchorRoll = roll, m_anchorPitch = pitch, m_anchorHeight = height;
            m_rollSum = m_pitchSum = m_heightSum = m_calibration = 0;
        }
        m_calibration += dt;
        m_rollSum += roll * dt, m_pitchSum += pitch * dt, m_heightSum += height * dt;
        if (m_calibration < .6f) return;
        // neutral is an upright stance: a stance held off upright is taken only after 3 s (a player
        // who stands that way, or a tilted camera, still calibrates)
        if (std::abs(m_rollSum / m_calibration) > kUprightRoll && m_calibrationWait < 3.f)
        {
            m_calibration = 0;
            return;
        }
        m_neutralRoll = m_rollSum / m_calibration, m_neutralPitch = m_pitchSum / m_calibration, m_neutralHeight = m_heightSum / m_calibration;
        m_filteredRoll = m_neutralRoll, m_filteredPitch = m_neutralPitch, m_filteredHeight = m_neutralHeight;
        m_ready = true;
    }
    const float a = 1 - std::exp(-dt / .08f);
    m_filteredRoll += a * (roll - m_filteredRoll);
    m_filteredPitch += a * (pitch - m_filteredPitch);
    m_filteredHeight += a * (height - m_filteredHeight);
    const float side = m_filteredRoll - m_neutralRoll;
    // learn a taller stable upright stance slowly, never a crouched one
    m_stillTime = std::abs(height - m_previousHeight) < .015f ? m_stillTime + dt : 0;
    m_sinceJump += dt;
    const bool settled = !p.floorY || (m_stillTime >= .25f && m_sinceJump >= 1.f);
    if (!m_crouch && !m_hopLatched && settled && std::abs(side) < .174533f && std::abs(m_filteredPitch - m_neutralPitch) < .174533f &&
        m_filteredHeight > m_neutralHeight)
        m_neutralHeight += (1 - std::exp(-dt / 2.f)) * (m_filteredHeight - m_neutralHeight);
    // 4 degrees of dead zone, full lean at 30
    m_lean = std::copysign(std::clamp((std::abs(side) - .0698132f) / (.523599f - .0698132f), 0.f, 1.f), side);
    if (m_lean == 0) m_lean = 0;   // (a centred lean is +0, never -0)
    const bool compressed = m_filteredHeight < m_neutralHeight * .8f;
    if (m_jumpRecovering && m_filteredHeight > m_neutralHeight * .9f) m_jumpRecovering = false;
    // a two-footed hop over a fixed floor (a Kinect); over the ankles (a webcam) the body rises together
    const float hopHeight = m_neutralHeight + std::max(.06f, m_neutralHeight * .08f);
    if (m_hopLatched && height < m_neutralHeight * 1.03f && m_previousHeight < m_neutralHeight * 1.03f) m_hopLatched = false;
    if (p.floorY && !m_hopLatched && height > hopHeight && m_previousHeight > hopHeight)
    {
        m_hopLatched = true;
        m_crouch = m_crouchCandidate = false;
        m_crouchTime = 0;
        m_riseCandidate = false;
        m_riseTime = 0;
        m_jump = true, m_recovery = .25f, m_jumpRecovering = true, m_sinceJump = 0;
    }
    if (!m_crouch && !m_jumpRecovering)
    {
        m_crouchTime = compressed && m_crouchCandidate ? m_crouchTime + dt : 0;
        m_crouchCandidate = compressed;
        if (m_crouchTime >= .12f) m_crouch = true, m_lowestHeight = std::max({height, m_previousHeight, m_filteredHeight});
    }
    else if (m_crouch)
    {
        // two fresh samples confirm a lower base; the jump fires on a clear rise from the crouch
        m_lowestHeight = std::min(m_lowestHeight, std::max({height, m_previousHeight, m_filteredHeight}));
        const float riseThreshold = std::min(m_neutralHeight * .9f, m_lowestHeight + std::max(.06f, m_neutralHeight * .12f));
        const bool rising = height > riseThreshold && m_filteredHeight > riseThreshold;
        m_riseTime = rising && m_riseCandidate ? m_riseTime + dt : 0;
        m_riseCandidate = rising;
        if (m_riseTime >= .04f)
        {
            m_hopLatched = true;
            m_crouch = m_crouchCandidate = false;
            m_crouchTime = 0;
            m_riseCandidate = false;
            m_riseTime = 0;
            m_jump = true, m_recovery = .25f, m_jumpRecovering = true, m_sinceJump = 0;
        }
    }
    m_previousHeight = height;
    m_recovery = std::max(0.f, m_recovery - dt);
    m_legs.Update({CameraLegActivity::Leg{p.leftHip, p.leftKnee, p.leftAnkle}, CameraLegActivity::Leg{p.rightHip, p.rightKnee, p.rightAnkle}}, dt,
                  JumpProtected());
    const float forward = m_filteredPitch - m_neutralPitch;
    if (m_boostNeutralRequired && !m_arms.Active())
    {
        const bool neutral = forward < .174533f;
        m_neutralTime = neutral && m_neutralCandidate ? m_neutralTime + dt : 0;
        m_neutralCandidate = neutral;
        if (m_neutralTime >= .12f) m_boostNeutralRequired = false;
    }
    if (m_arms.Active() || m_boostNeutralRequired || compressed || m_crouch || m_jumpRecovering || m_recovery > 0)
        m_boost = m_boostCandidate = false, m_boostTime = 0;
    else if (!m_boost)
    {
        const bool tilted = forward >= .314159f;
        m_boostTime = tilted && m_boostCandidate ? m_boostTime + dt : 0;
        m_boostCandidate = tilted;
        if (m_boostTime >= .2f) m_boost = true;
    }
    else if (forward < .174533f)
        m_boost = m_boostCandidate = false, m_boostTime = 0;
    const auto frontal = [](const P3& left, const P3& right, float threshold) {
        const float x = left[0] - right[0], z = left[2] - right[2], span = std::hypot(x, z);
        return std::isfinite(span) && span > .12f && span < .8f && std::abs(x) / span >= threshold;
    };
    // a throw may end facing forward: back to the riding stance first, before that reads as a brake
    const bool validAxes = frontal(p.leftShoulder, p.rightShoulder, 0) && frontal(p.leftHip, p.rightHip, 0);
    if (m_brakeSideRequired && !m_arms.Active())
    {
        const bool riding = validAxes && !frontal(p.leftShoulder, p.rightShoulder, .766044f) && !frontal(p.leftHip, p.rightHip, .766044f);
        m_sideTime = riding && m_sideCandidate ? m_sideTime + dt : 0;
        m_sideCandidate = riding;
        if (m_sideTime >= .12f) m_brakeSideRequired = false;
    }
    const float threshold = m_brakeReady ? .766044f : .866025f;   // in at 30 degrees, out at 40
    const bool front = frontal(p.leftShoulder, p.rightShoulder, threshold) && frontal(p.leftHip, p.rightHip, threshold) && !JumpProtected() &&
                       !m_arms.Active() && !m_brakeSideRequired;
    if (!front) m_brakeReady = m_frontCandidate = false, m_frontTime = 0;
    else
    {
        m_frontTime = m_frontCandidate ? m_frontTime + dt : 0;
        m_frontCandidate = true;
        if (m_frontTime >= .2f) m_brakeReady = true;
    }
}

// ---------------------------------------------------------------- RecompArch: skeleton in, RaMotionRace out
CameraRacePose CameraRaceInput::PoseOf(const Joints& j)
{
    // sensor space: +x the player's right, +z away from the sensor; FRR's: +x the player's left,
    // +z towards the camera
    const auto p = [&](uint32_t i) { return P3{-j[i].x, j[i].y, -j[i].z}; };
    CameraRacePose pose{p(joint::hip_center), p(joint::shoulder_center), p(joint::ankle_left), p(joint::ankle_right)};
    pose.leftShoulder = p(joint::shoulder_left), pose.rightShoulder = p(joint::shoulder_right);
    pose.leftHip = p(joint::hip_left), pose.rightHip = p(joint::hip_right);
    pose.leftElbow = p(joint::elbow_left), pose.leftWrist = p(joint::hand_left);
    pose.rightElbow = p(joint::elbow_right), pose.rightWrist = p(joint::hand_right);
    pose.leftKnee = p(joint::knee_left), pose.rightKnee = p(joint::knee_right);
    return pose;
}

void CameraRaceInput::Update(const Joints& j, uint64_t sequence, float seconds, bool racing)
{
    const RaMotionRace was = m_race;
    m_race = RaMotionRace{};
    if (!racing)
    {
        // the stance is learnt again at the start of each race
        m_motion.Reset();
        m_kicking = false;
        m_kickHeld = m_itemLeft = m_grabHeld = 0;
        return;
    }
    m_motion.Observe(PoseOf(j), seconds, sequence);
    RaMotionRace& r = m_race;
    r.lean = m_motion.Lean();
    r.stick_x = r.lean;
    r.steer_direct = 0;   // (a body: the game's own lean smoothing stays on, as for a Kinect)
    r.lean_forward = m_motion.Boost() ? 1.0f : 0.0f;
    r.stick_y = r.lean_forward;
    r.crouch = r.fly = m_motion.Crouch() ? 1 : 0;
    r.jump = m_motion.Jump() ? 1 : 0;
    r.brake_grab = m_motion.BrakeReady() ? 1 : 0;
    m_grabHeld = r.brake_grab ? m_grabHeld + seconds : 0;
    r.grab_held_seconds = m_grabHeld;
    // a leg sweep is the kick: its start presses, its end lets go (the dash fires then)
    const bool kick = m_motion.KickLeg() && !m_motion.JumpProtected();
    r.kick_start = kick && !m_kicking ? 1 : 0;
    r.kick_release = !kick && m_kicking ? 1 : 0;
    m_kickHeld = kick ? m_kickHeld + seconds : 0;
    r.kick_held_seconds = m_kickHeld;
    m_kicking = kick;
    // a throw uses the item: held a fifth of a second, one shake
    if (m_motion.Overthrow())
    {
        m_itemLeft = 0.2f;
        m_motion.ConsumeOverthrow();
        r.shake = 1;
    }
    r.item = m_itemLeft > 0 ? 1 : 0;
    m_itemLeft = std::max(0.0f, m_itemLeft - seconds);
    // hands: both above the head raise them; one far out to the side reaches (at any time)
    const Vec3 head = j[joint::head], sc = j[joint::shoulder_center];
    const Vec3 hl = j[joint::hand_left], hr = j[joint::hand_right];
    r.raise_hands = hl.y > head.y && hr.y > head.y ? 1 : 0;
    const float reachOut = 0.55f;   // metres from the shoulders' middle, at about shoulder height or below
    if (hr.x - sc.x > reachOut && hr.y < head.y) r.reach = 1;
    else if (sc.x - hl.x > reachOut && hl.y < head.y) r.reach = -1;
    r.hands_tracked = 1;
    (void)was;
}
}  // namespace motion
