// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/nui_skeleton.h and src/nui_skeleton.cpp, commit
// e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled
// contributors, licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 9 prep):
//  - MenuHand is FRR's NuiSkeletonEmulation without its guest-memory writer (motion_frame.cpp
//    writes frames now) and without the SFR_NUI_HAND_CENTRED environment switch (a member here);
//    the hand logic, the measured cursor law and the standing pose's numbers are FRR's.
//  - BodyPoser is new: FRR keeps the pad player standing still in races and answers the game's
//    gesture detectors from the pad instead; RecompArch also POSES the body for every race action
//    (lean, crouch, jump, kick, grab, tricks, items, reach, hold hands...), so a game's own
//    recognisers and the depth picture (motion_depth.cpp) see the action too. The per-title hook
//    can still answer the fussy detectors directly from RaMotionRace.
#pragma once

#include "family/family.h"
#include "motion/motion_types.h"

namespace motion
{
// One player's hands. In menus the right hand is the game's cursor: a game shows a cursor only
// after it sees the hand RAISED from below, and then puts the cursor where the arm points. The
// right stick moves the right hand (its first push raises it, about one second), RB pushes it
// towards the sensor, BACK lowers it; the left stick and LB move the left hand the same way.
// A mouse or a finger puts the hand where the cursor should be (PointRight).
// In a race the hands rest at the sides unless the right stick reaches: left / right hold that
// arm out to its side (rings beside the board), up raises both.
class MenuHand
{
public:
    // One 30 Hz frame of pad input.
    void Update(const Pad& pad, bool racing, bool twoPlayerMenu, bool cursorPending);
    // A new menu cursor needs a fresh raise on the next right-stick input.
    void RearmMenu();
    // Moves a raised hand's cursor to the screen's centre (a story scene's SKIP button); a hand
    // that is down is raised first and ends there.
    bool CentreCursor();
    // START held in a story scene: the hand goes to SKIP and comes back on release, unless the
    // stick moved it meanwhile.
    bool HoldSkip();
    void ReleaseSkip();
    // A mouse or a finger: the cursor to (x, y) in the game's 1280x720 picture. A hand at rest is
    // raised first. raise: raise it again although it is up (a page that shows no cursor yet).
    void PointRight(float x, float y, bool raise = false);
    bool Pointed() const { return m_pointedNow; }
    // A cursor a pointer left on a chosen button would choose the next page's button there:
    // after a page change it moves to the top-left corner, clear of buttons.
    void ParkPointed();
    // After the game's identity check the skeleton carries its result (a guest here).
    void Identify(uint32_t enrollment = RA_NUI_GUEST)
    {
        m_enrollment = enrollment;
        if (m_engage == 0) m_engage = 1, m_park = !m_startCentred, m_pointed = false;
    }
    // Somebody else steps in (a relay's next racer): not identified, hands at rest.
    void Forget()
    {
        m_enrollment = RA_NUI_UNIDENTIFIED;
        RearmMenu();
    }
    uint32_t Enrollment() const { return m_enrollment; }
    Vec3 Hand(bool right) const { return right ? m_right : m_left; }
    bool Raised() const { return m_engage > 30; }
    // Test runs: raise the identified player's hand to the centre instead of parking it in the
    // corner (FRR's SFR_NUI_HAND_CENTRED; unattended runs steer more reliably from the centre).
    void SetStartCentred(bool on) { m_startCentred = on; }

    // The measured cursor law (FRR docs/touch-cursor.md, 38 cursor positions read from the game
    // on Sonic Free Riders' main menu, within 22 px): sideways the cursor follows the direction of
    // the arm from the right shoulder (0.18, 0.38, 2.5) to the hand at z 2.25, up and down the
    // hand's height alone.
    static std::array<float, 2> CursorForHand(float x, float y);
    static std::array<float, 2> HandForCursor(float x, float y);

private:
    Vec3 m_right{0.25f, -0.15f, 2.45f};
    Vec3 m_left{-0.25f, -0.15f, 2.45f};
    uint32_t m_engage = 0;       // 0 at rest, 1-30 raising, 31 up
    bool m_park = false;         // the raise ends parked instead of centred
    bool m_pointed = false;      // the raise ends at m_pointedHand (PointRight)
    bool m_pointedNow = false;
    uint32_t m_lowerFirst = 0;   // frames the arm goes down before a raise again
    std::array<float, 2> m_pointedHand{};
    uint32_t m_enrollment = RA_NUI_UNIDENTIFIED;
    bool m_startCentred = false;
    struct SkipReturn
    {
        bool held = false;
        uint32_t engage = 0;
        bool park = false, pointed = false, pointedNow = false;
        Vec3 right{};
    } m_skip;
};

// The standing player FRR measured the cursor against: 2.5 m from the sensor, arms from the
// shoulders to the given hands.
Joints StandingPose(Vec3 leftHand, Vec3 rightHand);

// A posed body for one player's race actions (RecompArch's own; see the file header). Keeps the
// little state the poses need over time (a jump's arc, the stance, a kick's follow-through).
class BodyPoser
{
public:
    // The pose for this frame, before smoothing. player: 0 or 1 (each holds hands towards the
    // other); hands: the player's MenuHand (its race hands: rest / reach / raised).
    Joints Pose(RaMotionScene scene, const RaMotionRace& race, const MenuHand& hands, uint32_t player,
                float seconds);
    bool Goofy() const { return m_goofy; }
    void Reset() { *this = BodyPoser(); }

    static constexpr float kJumpSeconds = 0.5f, kJumpHeight = 0.25f;

private:
    float m_jump = -1;      // seconds into a jump's arc (< 0: on the ground)
    float m_kickFollow = -1, m_powerLeft = -1, m_powerRight = -1;
    float m_shakePhase = 0;
    bool m_goofy = false;
};
}  // namespace motion
