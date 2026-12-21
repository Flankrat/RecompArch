// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/nui_skeleton.cpp, commit e2ea76b3),
// Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled contributors,
// licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026): see motion_body.h. MenuHand and StandingPose follow FRR's
// code (renamed, no guest memory, no environment switch); BodyPoser is RecompArch's own.
#include "motion/motion_body.h"

#include <algorithm>
#include <cmath>

namespace motion
{
namespace
{
float HandAxis(int16_t v) { return StickAxis(v, kLeftDead); }   // (FRR's menu hand: 7849 on both sticks)

// Hands rest at the sides. The game starts tracking a menu cursor only after a hand is raised
// past about shoulder height; afterwards the right hand at (0.175, 0.2) puts the cursor at the
// screen's centre and the parked hand near the top-left corner (about 60, 50), clear of buttons.
Vec3 RestPosition(bool right) { return {right ? 0.25f : -0.25f, -0.15f, 2.45f}; }
constexpr Vec3 kRaisedHand{0.175f, 0.45f, 2.25f}, kCentredHand{0.175f, 0.2f, 2.25f};
constexpr Vec3 kParkedHand{-0.046f, 0.526f, 2.25f};
// How far the raised right hand reaches sideways: far enough left for a pointed cursor in the
// lower left corner.
constexpr float kRightReachMin = -0.4f, kRightReachMax = 0.7f;

void Move(Vec3& hand, float x, float y, bool right, bool push, bool rest)
{
    if (rest)
    {
        hand = RestPosition(right);
        return;
    }
    // Metres per 30 Hz frame at full deflection. The menu cursor moves about 2600 px per metre
    // sideways and 950 px per metre vertically, so both axes cross the screen at roughly 900 px
    // per second.
    constexpr float speedX = 0.35f / 30.0f, speedY = 1.0f / 30.0f;
    const float side = right ? 1.0f : -1.0f;
    hand.x = std::clamp(hand.x + x * speedX, right ? kRightReachMin : -0.7f, right ? kRightReachMax : 0.2f);
    hand.y = std::clamp(hand.y + y * speedY, -0.3f, 0.7f);
    hand.z = push ? 2.1f : (hand.x * side > 0.3f || hand.y > -0.1f ? 2.25f : 2.45f);
}

// The cursor law's constants (FRR docs/touch-cursor.md)
constexpr float kCursorShoulderX = 0.18f, kCursorShoulderY = 0.38f, kCursorDepth = -0.25f;
constexpr float kCursorCentreX = 638.6f, kCursorSpanX = 865.4f;
constexpr float kCursorTopY = 692.7f, kCursorSpanY = 1384.3f;
}  // namespace

void MenuHand::RearmMenu()
{
    m_skip = {};
    m_engage = 0;
    m_lowerFirst = 0;
    m_park = false;
    m_pointed = false;
    m_pointedNow = false;
    m_left = RestPosition(false);
    m_right = RestPosition(true);
}

std::array<float, 2> MenuHand::CursorForHand(float x, float y)
{
    const float dx = x - kCursorShoulderX, dy = y - kCursorShoulderY;
    const float direction = dx / std::sqrt(dx * dx + dy * dy + kCursorDepth * kCursorDepth);
    return {kCursorCentreX + kCursorSpanX * direction, kCursorTopY - kCursorSpanY * y};
}

std::array<float, 2> MenuHand::HandForCursor(float x, float y)
{
    // The game keeps its cursor between 0 and 708 down the screen; a hand much below that would
    // be a lowered arm.
    const float handY = (kCursorTopY - std::clamp(y, 0.0f, 706.0f)) / kCursorSpanY;
    const float direction = std::clamp((x - kCursorCentreX) / kCursorSpanX, -0.95f, 0.95f);
    const float dy = handY - kCursorShoulderY;
    const float across = std::sqrt(dy * dy + kCursorDepth * kCursorDepth);
    return {kCursorShoulderX + direction * across / std::sqrt(1.0f - direction * direction), handY};
}

void MenuHand::PointRight(float x, float y, bool raise)
{
    const auto [handX, handY] = HandForCursor(x, y);
    m_pointedHand = {std::clamp(handX, kRightReachMin, kRightReachMax), handY};
    if (raise && m_engage > 30) m_lowerFirst = 6;
    if (m_engage == 0 || (raise && m_engage > 30)) m_engage = 1;   // raised first, then there
    m_pointedNow = true;
    if (m_engage <= 30)
    {
        m_pointed = true;
        m_park = false;
        return;
    }
    m_right = {m_pointedHand[0], m_pointedHand[1], 2.25f};
}

void MenuHand::ParkPointed()
{
    if (!m_pointedNow) return;
    m_pointedNow = false;
    if (m_engage > 30) m_right = kParkedHand;
    else m_pointed = false, m_park = true;   // the raise under way ends parked
}

bool MenuHand::CentreCursor()
{
    if (m_engage > 30)
    {
        m_right = kCentredHand;
        return true;
    }
    // A race lowers the hand and nothing raises it again (identification happens once), so
    // after the first race a scene had no cursor and START did nothing (FRR issue #365): raise
    // it, ending at the centre.
    if (m_engage == 0) m_engage = 1, m_lowerFirst = 0;
    m_park = false;
    m_pointed = false;
    return true;
}

bool MenuHand::HoldSkip()
{
    if (!m_skip.held) m_skip = {true, m_engage, m_park, m_pointed, m_pointedNow, m_right};
    return CentreCursor();
}

void MenuHand::ReleaseSkip()
{
    if (!m_skip.held) return;
    const SkipReturn was = m_skip;
    m_skip = {};
    if (m_engage == 0) return;   // BACK or a new page put the hand down meanwhile
    const bool wasUp = was.engage > 30, wasRaising = was.engage >= 1 && was.engage <= 30;
    if (m_engage <= 30)
    {
        // The raise START began or sped to the centre is still under way: it ends where it
        // would have without START, or parked if it was START's.
        m_park = wasRaising ? was.park : true;
        m_pointed = wasRaising && was.pointed;
        return;
    }
    if (!(m_right == kCentredHand)) return;   // the right stick moved it on
    if (wasUp)
    {
        m_right = was.right;
        m_pointedNow = was.pointedNow;
    }
    else if (wasRaising && was.pointed)
        m_right = {m_pointedHand[0], m_pointedHand[1], 2.25f};
    else if (!wasRaising || was.park)
        m_right = kParkedHand;
}

void MenuHand::Update(const Pad& pad, bool racing, bool twoPlayerMenu, bool cursorPending)
{
    const float rx = pad.connected ? HandAxis(pad.rx) : 0.0f, ry = pad.connected ? HandAxis(pad.ry) : 0.0f;
    const uint16_t buttons = pad.connected ? pad.buttons : 0;
    if (racing)
    {
        m_skip = {};
        m_engage = 0;
        m_lowerFirst = 0;
        m_pointedNow = false;
        m_left = RestPosition(false);
        m_right = RestPosition(true);
        if (ry > 0.5f)
        {
            m_left = {-0.2f, 0.8f, 2.4f};
            m_right = {0.2f, 0.8f, 2.4f};
        }
        else if (rx < -0.3f)
            m_left = {-0.18f - 0.55f * -rx, 0.38f, 2.45f};   // out to the side at shoulder height
        else if (rx > 0.3f)
            m_right = {0.18f + 0.55f * rx, 0.38f, 2.45f};
        return;
    }
    // Keep the left hand out of two-player menu selection.
    if (twoPlayerMenu) m_left = RestPosition(false);
    const bool rest = (buttons & button::back) != 0;
    if (rest) m_engage = 0, m_skip = {};
    if (rest || rx != 0.0f || ry != 0.0f) m_pointedNow = false;
    // The first right-stick input raises the hand (one second) and then centres it, so the
    // cursor appears at the centre of the screen.
    if (!rest && m_engage == 0 && (rx != 0.0f || ry != 0.0f)) m_engage = 1, m_park = false, m_pointed = false;
    if (m_engage >= 1 && m_engage <= 30 && m_lowerFirst > 0)
    {
        // A raise again from the hand already up starts with the arm down.
        --m_lowerFirst;
        m_right = RestPosition(true);
        return;
    }
    if (m_engage >= 1 && m_engage <= 30)
    {
        m_right = kRaisedHand;
        // A transition can hold the game's cursor for seconds: keep showing the raise until the
        // game takes it (cursorPending), in two-player menus.
        if (m_engage < 30 || !twoPlayerMenu || !cursorPending)
            if (++m_engage > 30)
            {
                m_right = m_pointed ? Vec3{m_pointedHand[0], m_pointedHand[1], 2.25f} : m_park ? kParkedHand : kCentredHand;
                m_pointed = false;
            }
        if (twoPlayerMenu) m_right.z = 2.1f;
        return;
    }
    // The shoulder buttons push the hands towards the sensor.
    Move(m_right, rx, ry, true, (buttons & button::rb) != 0 || (twoPlayerMenu && m_engage > 0), rest);
    if (!twoPlayerMenu)
        Move(m_left, pad.connected ? HandAxis(pad.lx) : 0.0f, pad.connected ? HandAxis(pad.ly) : 0.0f, false,
             (buttons & button::lb) != 0, rest);
}

Joints StandingPose(Vec3 leftHand, Vec3 rightHand)
{
    using namespace joint;
    Joints j{};
    constexpr float z = 2.5f;
    j[hip_center] = {0.0f, -0.05f, z};
    j[spine] = {0.0f, 0.1f, z};
    j[shoulder_center] = {0.0f, 0.42f, z};
    j[head] = {0.0f, 0.62f, z};
    j[shoulder_left] = {-0.18f, 0.38f, z};
    j[shoulder_right] = {0.18f, 0.38f, z};
    for (const bool right : {false, true})
    {
        const Vec3 shoulder = j[right ? shoulder_right : shoulder_left];
        const Vec3 hand = right ? rightHand : leftHand;
        Vec3 elbow = Lerp(shoulder, hand, 0.5f);
        elbow.y -= 0.05f;
        j[right ? elbow_right : elbow_left] = elbow;
        j[right ? wrist_right : wrist_left] = Lerp(shoulder, hand, 0.92f);
        j[right ? hand_right : hand_left] = hand;
    }
    j[hip_left] = {-0.1f, -0.1f, z};
    j[hip_right] = {0.1f, -0.1f, z};
    j[knee_left] = {-0.11f, -0.52f, z};
    j[knee_right] = {0.11f, -0.52f, z};
    j[ankle_left] = {-0.12f, -0.92f, z};
    j[ankle_right] = {0.12f, -0.92f, z};
    j[foot_left] = {-0.12f, -0.97f, z - 0.08f};
    j[foot_right] = {0.12f, -0.97f, z - 0.08f};
    return j;
}

// ---- BodyPoser: RecompArch's own (see motion_body.h) -----------------------------------------
namespace
{
constexpr float kPi = 3.14159265f;

// Turns p around `centre` in the picture's plane (x, y) by `radians` (positive: towards the
// player's right, the top going to +x).
Vec3 TiltSideways(Vec3 p, Vec3 centre, float radians)
{
    const float c = std::cos(radians), s = std::sin(radians);
    const float dx = p.x - centre.x, dy = p.y - centre.y;
    return {centre.x + dx * c + dy * s, centre.y - dx * s + dy * c, p.z};
}
// Turns p around `centre` towards the sensor (the top coming to smaller z) by `radians`.
Vec3 TiltForward(Vec3 p, Vec3 centre, float radians)
{
    const float c = std::cos(radians), s = std::sin(radians);
    const float dz = p.z - centre.z, dy = p.y - centre.y;
    return {p.x, centre.y + dy * c + dz * s, centre.z + dz * c - dy * s};
}
// Turns p around the vertical line through `centre` by `radians`.
Vec3 TurnAround(Vec3 p, Vec3 centre, float radians)
{
    const float c = std::cos(radians), s = std::sin(radians);
    const float dx = p.x - centre.x, dz = p.z - centre.z;
    return {centre.x + dx * c - dz * s, p.y, centre.z + dx * s + dz * c};
}

bool Upper(uint32_t j)   // the joints that move with the upper body
{
    return j >= joint::spine && j <= joint::hand_right;
}
bool Leg(uint32_t j, bool right)
{
    return right ? (j >= joint::knee_right && j <= joint::foot_right) : (j >= joint::knee_left && j <= joint::foot_left);
}
}  // namespace

Joints BodyPoser::Pose(RaMotionScene scene, const RaMotionRace& r, const MenuHand& hands, uint32_t player, float seconds)
{
    Vec3 left = hands.Hand(false), right = hands.Hand(true);
    if (scene != RA_MOTION_RACE)
    {
        m_jump = m_kickFollow = m_powerLeft = m_powerRight = -1;
        return StandingPose(left, right);
    }
    using namespace joint;
    // Timers of the short movements
    auto run = [&](float& t, float length) { if (t >= 0) { t += seconds; if (t >= length) t = -1; } };
    run(m_jump, kJumpSeconds);
    run(m_kickFollow, 0.3f);
    run(m_powerLeft, 0.3f);
    run(m_powerRight, 0.3f);
    if (r.jump && m_jump < 0) m_jump = 0;
    if (r.kick_release) m_kickFollow = 0;
    if (r.power_left) m_powerLeft = 0;
    if (r.power_right) m_powerRight = 0;
    if (r.stance_switch) m_goofy = !m_goofy;

    // ---- arms (in the standing body's frame, before the body leans) ----
    // the MenuHand's race hands: rest at the sides, reach out to a side, both raised
    if (r.brake_grab)   // both hands forward and low, as if holding the board's edge
        left = {-0.22f, -0.12f, 2.15f}, right = {0.22f, -0.12f, 2.15f};
    if (r.item)         // the item hand forward and up (throw / swing), shaking up and down
    {                   // three times a second while held (the shake action's rate)
        m_shakePhase += seconds * 6 * kPi;
        right = {0.25f, 0.3f + 0.06f * std::sin(m_shakePhase), 2.1f};
    }
    else m_shakePhase = 0;
    if (m_powerLeft >= 0) left = {-0.7f, 0.6f, 2.45f};
    if (m_powerRight >= 0) right = {0.7f, 0.6f, 2.45f};
    if (r.hold_hands)   // a hand out towards the partner (player 1 stands to player 2's left)
    {
        if (player == 0) right = {0.55f, 0.0f, 2.45f};
        else left = {-0.55f, 0.0f, 2.45f};
    }
    // A bike's trick: one hand raised on the turn's side while the trick can start
    // ([to verify in batch 9] which side the game's 1 and 2 are; 1 is taken as the left here, a
    // turn the stick's way round to the left). Only in the window, so a board rider's arms don't
    // stay up for the rest of the jump.
    if (r.air_trick_window && r.bike_trick_hand == 1) left = {-0.25f, 0.85f, 2.45f};
    else if (r.air_trick_window && r.bike_trick_hand == 2) right = {0.25f, 0.85f, 2.45f};
    Joints j = StandingPose(left, right);

    // ---- stance and legs ----
    // Riding sideways on a board: the front foot a little towards the sensor (regular: left).
    const float front = m_goofy ? 0.1f : -0.1f;
    for (uint32_t k : {ankle_left, foot_left}) j[k].z += front;
    for (uint32_t k : {ankle_right, foot_right}) j[k].z -= front;
    // Kick dash: while X is held the kicking (back) foot comes up; on release it pushes back.
    const bool kickRight = !m_goofy;
    if (r.kick_held_seconds > 0 || m_kickFollow >= 0)
    {
        const float back = m_kickFollow >= 0 ? 0.35f : -0.1f, lift = m_kickFollow >= 0 ? 0.1f : 0.25f;
        for (uint32_t k = 0; k < kJoints; k++)
            if (Leg(k, kickRight) && k != (kickRight ? knee_right : knee_left))
                j[k].z += back, j[k].y += lift;
        j[kickRight ? knee_right : knee_left].y += lift * 0.6f;
    }

    // ---- crouch: knees bend, everything above them comes down ----
    if (r.crouch)
    {
        constexpr float drop = 0.3f;
        for (uint32_t k = 0; k < kJoints; k++)
            if (k <= hand_right || k == hip_left || k == hip_right) j[k].y -= drop;
        for (uint32_t k : {knee_left, knee_right}) j[k].y -= drop * 0.5f, j[k].z -= 0.2f;
    }

    // ---- the upper body leans: sideways with the stick, forwards with it pushed up ----
    const Vec3 pivot = j[hip_center];
    const float side = r.lean * (25.0f * kPi / 180.0f), forward = r.lean_forward * (30.0f * kPi / 180.0f);
    for (uint32_t k = 0; k < kJoints; k++)
        if (Upper(k)) j[k] = TiltForward(TiltSideways(j[k], pivot, side), pivot, forward);
    // the hips shift a little the other way, as a person's do
    for (uint32_t k : {hip_center, hip_left, hip_right}) j[k].x -= r.lean * 0.05f;

    // ---- a spin turns the whole body round with the stick ----
    if (r.spinning && (r.stick_x != 0 || r.stick_y != 0))
    {
        const float angle = std::atan2(r.stick_y, r.stick_x) - kPi / 2;   // stick up = facing the sensor
        for (Vec3& p : j) p = TurnAround(p, pivot, angle);
    }

    // ---- a jump lifts the whole body on an arc ----
    if (m_jump >= 0)
    {
        const float up = kJumpHeight * std::sin(kPi * m_jump / kJumpSeconds);
        for (Vec3& p : j) p.y += up;
    }
    return j;
}
}  // namespace motion
