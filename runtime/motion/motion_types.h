// SPDX-License-Identifier: GPL-3.0-or-later
// runtime/motion: Kinect-style body input for games played WITHOUT a sensor (batch 9 prep).
//
// What the folder does, in plain words: a Kinect game wants to see a person standing in front
// of a camera. Here there is no camera; the player holds a pad (or uses the keyboard, mouse or a
// touch screen). This code makes the person the game wants to see from those controls:
//   motion_race    the pad's buttons and sticks -> the race actions (lean, crouch, jump, kick...)
//   motion_body    a posed skeleton (20 joints) for those actions, and the menu hand cursor
//   motion_smooth  smoothing (a posed body eases between poses; a menu hand stays put)
//   motion_slots   which body is player 1 and 2, the hard cap of TWO tracked skeletons, and the
//                  Kinect v1 skeleton frame (NUI_SKELETON_FRAME) built from those bodies
//   motion_depth   a Kinect v1 depth picture (with the player's silhouette) drawn from them
//   motion_voice   pad buttons that stand in for the menu's voice commands
//   motion_service the host service family.h offers (RaHost.motion_tick / motion_depth / body)
// Nothing here knows a game's addresses: the per-title hooks (recipes/x360/<game>/hooks, our own
// MIT code) turn what this gives into the game's own data. Nothing here opens a camera or a
// microphone (a real Kinect is batch 13, a webcam batch 14).
//
// Free Riders Recompiled (FRR, https://github.com/YuutaTsubasa/Free-Riders-Recompiled,
// GPL-3.0-or-later) worked out how Sonic Free Riders wants to be fed and tested a pad mapping for
// every race action; the files that copy or adapt FRR code say so at the top (CREDITS.md lists
// them). This file is RecompArch's own.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace motion
{
struct Vec3
{
    float x = 0, y = 0, z = 0;
};
inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline Vec3 Lerp(Vec3 a, Vec3 b, float t) { return a + (b - a) * t; }
inline bool operator==(Vec3 a, Vec3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

// Kinect v1 skeleton space: metres, the sensor at (0,0,0) looking along +z (away from it), +y up.
// The player's own right side is +x (their right shoulder at x 0.18 in FRR's measured standing
// pose), so a lean to the player's right moves the head towards +x.
constexpr uint32_t kJoints = 20;
using Joints = std::array<Vec3, kJoints>;

// Joint numbers (the Kinect v1 order; the same numbers as family.h's RA_JOINT_*)
namespace joint
{
constexpr uint32_t hip_center = 0, spine = 1, shoulder_center = 2, head = 3;
constexpr uint32_t shoulder_left = 4, elbow_left = 5, wrist_left = 6, hand_left = 7;
constexpr uint32_t shoulder_right = 8, elbow_right = 9, wrist_right = 10, hand_right = 11;
constexpr uint32_t hip_left = 12, knee_left = 13, ankle_left = 14, foot_left = 15;
constexpr uint32_t hip_right = 16, knee_right = 17, ankle_right = 18, foot_right = 19;
}

// A pad after the player's mappings, in the Xbox 360 controller's layout (family.h's RaPad).
struct Pad
{
    bool connected = false;
    uint16_t buttons = 0;
    uint8_t lt = 0, rt = 0;
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;   // up is positive
};
namespace button   // XInput's bits
{
constexpr uint16_t dpad_up = 0x0001, dpad_down = 0x0002, dpad_left = 0x0004, dpad_right = 0x0008;
constexpr uint16_t start = 0x0010, back = 0x0020, left_thumb = 0x0040, right_thumb = 0x0080;
constexpr uint16_t lb = 0x0100, rb = 0x0200, a = 0x1000, b = 0x2000, x = 0x4000, y = 0x8000;
}

// A mouse or a finger on the game's picture, in the picture's own 1280x720 pixels.
struct Pointer
{
    bool valid = false;   // over the picture (a mouse) / touching (a finger)
    bool touch = false;   // a finger: only a touch moves the cursor (a mouse moves it by hovering)
    bool down = false;    // the button or finger is down
    float x = 0, y = 0;
};

// A stick axis as -1..1 beyond the dead zone (XInput's: left 7849, right 8689), 0 inside it.
float StickAxis(int16_t value, int16_t deadZone);
constexpr int16_t kLeftDead = 7849, kRightDead = 8689;
}  // namespace motion
