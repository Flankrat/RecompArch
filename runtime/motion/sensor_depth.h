// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/kinect_depth_body.h and src/kinect_v2_depth.h, commit
// e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled
// contributors, licensed GPL-3.0-or-later.
// https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 13): in namespace motion::sensor, on plain arrays
// instead of FRR's KinectImage / KinectFrame / SkeletonJoints; of kinect_v2_depth only the
// stateless views are kept (fit, the default, and sensor; FRR's player and ideal views, which
// follow the player, are left out); the depth image is 16-bit values instead of bytes.
//
// What a Kinect's own runtime makes from its cameras, made here for a sensor on an open driver
// (libfreenect for the Xbox 360 Kinect, libfreenect2 for the Xbox One Kinect), which gives only
// the cameras:
//   * the skeleton: the pose model's landmarks on the colour picture (pose_estimator.h), placed in
//     metres by the depth picture (each joint at its own depth when that agrees with the model's
//     3D shape, the shape's place otherwise), the joints moved where the Kinect runtime puts its
//     own (KinectJointPlaces);
//   * the player index: grown through the depth picture from the skeleton's joints;
//   * for a Kinect v2: its 512x424 depth moved into a virtual Kinect v1 depth camera (320x240,
//     the v1's nominal lens), because the game reads a v1's picture.
// Space: Kinect camera space, metres, +x the player's right, +y up, +z away from the sensor;
// pictures mirrored as the Kinect runtime hands them over (the player's right hand on the
// picture's right). None of this is a platform's, so tools/motion_test checks it everywhere.
#pragma once

#include "motion/pose_estimator.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace motion::sensor
{
using Point = std::array<float, 3>;
constexpr uint32_t kJoints = 20;   // the Kinect v1 joints (motion_types.h's joint:: order)
using SkeletonJoints = std::array<Point, kJoints>;
using JointStates = std::array<uint32_t, kJoints>;   // 0 not tracked, 1 inferred, 2 tracked

constexpr uint32_t kDepthWidth = 320, kDepthHeight = 240;     // a v1's depth picture as the game has it
constexpr uint32_t kColourWidth = 640, kColourHeight = 480;   // a v1's colour picture
constexpr uint32_t kV2DepthWidth = 512, kV2DepthHeight = 424;
constexpr float kV1DepthFocal = 285.63f;   // NuiImageCamera.h's nominal depth focal length at 320x240
// The range a v1 measures (NUI_IMAGE_DEPTH_MINIMUM / _MAXIMUM, millimetres)
constexpr uint32_t kV1DepthMinimumMm = 800, kV1DepthMaximumMm = 4000;

// One depth picture in millimetres (0: nothing measured), rows top first.
using DepthMillimetres = std::vector<uint16_t>;

// A depth camera without distortion: pixel (x, y) at depth z is ((x - centre_x) z / focal_x,
// (centre_y - y) z / focal_y, z). The default is a v1's nominal one at 320x240.
struct DepthCamera
{
    uint32_t width = kDepthWidth, height = kDepthHeight;
    float focal_x = kV1DepthFocal, focal_y = kV1DepthFocal;
    float centre_x = 160.0f, centre_y = 120.0f;
    size_t pixels() const { return size_t(width) * height; }
};

Point depth_pixel_point(const DepthCamera& camera, float x, float y, float metres);
// A v1 colour pixel's place in the v1 depth picture (the wider depth lens, and the colour camera
// looking a little off the depth camera's way: measured by FRR on a real Kinect v1).
constexpr float kV1ColourShiftX = -2.5f, kV1ColourShiftY = -15.0f;
std::array<float, 2> colour_to_depth_pixel(float x, float y);

// The depth a pixel sees: the median of the pixels within radius that lie within near..far
// metres, or 0 when none does.
float depth_at(const DepthMillimetres& depth, const DepthCamera& camera, float depth_x, float depth_y, int radius,
               float near, float far);

// Where colour pixels fall in the depth picture (a Kinect v2 through libfreenect2's
// registration): for each depth pixel the colour pixel it falls on (-1: none); the colour
// picture in cells of cell pixels, each keeping its nearest depth pixel.
class ColourDepthGrid
{
public:
    void build(const int32_t* colour_of_depth, const DepthMillimetres& depth, const DepthCamera& camera,
               uint32_t colour_width, uint32_t colour_height, uint32_t cell, bool flip);
    // The depth pixel colour pixel (x, y) sees: its cell's, or the nearest of the cells around (up
    // to three away). False when none.
    bool find(float x, float y, float& depth_x, float& depth_y) const;

private:
    uint32_t columns_ = 0, rows_ = 0, cell_ = 1, depth_width_ = 0;
    std::vector<int32_t> nearest_;
    std::vector<uint16_t> millimetres_;
};

// Every depth pixel as a camera-space point (three floats a pixel; zeros for none).
void depth_camera_points(const DepthMillimetres& depth, const DepthCamera& camera, std::vector<float>& points);

// Whose joint places the skeleton gets: the model's own, or a Kinect v1's / v2's runtime's.
enum class JointPlaces : uint8_t { model, v1, v2 };
struct DepthBodySettings
{
    JointPlaces places = JointPlaces::v1;
    float joint_agreement = 0.25f;   // metres a joint's own depth may differ from the shape's place
    float arm_agreement = 0.5f;      // the same for elbows and wrists
    float min_score = 0.3f;          // a landmark less sure than this keeps the shape's place
};
// Places a landmark's colour pixel in the depth picture (false: outside it).
using ColourToDepth = std::function<bool(float x, float y, float& depth_x, float& depth_y)>;
// The skeleton of one body. False without a torso, without world points, or without depth at the
// torso. joint_states: 2 a joint at its own depth, 1 at the shape's place.
bool depth_body(const PoseLandmarks& landmarks, const DepthMillimetres& depth, const DepthCamera& camera,
                const ColourToDepth& to_depth, const DepthBodySettings& settings, SkeletonJoints& joints,
                JointStates& joint_states);
// A v1: the nominal lenses (colour_to_depth_pixel).
bool depth_body_v1(const PoseLandmarks& landmarks, const DepthMillimetres& depth, const DepthBodySettings& settings,
                   SkeletonJoints& joints, JointStates& joint_states);

struct PlayerCutSettings
{
    float step_metres = 0.05f;     // the depth a neighbour may differ by and still be the player
    float margin_metres = 0.30f;   // how far beyond the skeleton the player may reach
    float floor_metres = 0.07f;    // how far below the lower ankle the floor starts
};
// Marks the player's pixels (player 1..6) in index (one byte a depth pixel), grown from the
// joints through the depth. Returns how many it marked.
uint32_t cut_player(const DepthMillimetres& depth, const DepthCamera& camera, const SkeletonJoints& joints,
                    uint8_t player, const PlayerCutSettings& settings, std::vector<uint8_t>& index);

// The game's depth-and-player pixels (millimetres << 3 | player), 16 bits each.
void depth_and_player(const DepthMillimetres& depth, const std::vector<uint8_t>& index, std::vector<uint16_t>& pixels);

// A 640x480 picture (libfreenect's FREENECT_DEPTH_MM) down to 320x240: each 2x2's nearest depth.
// flip turns it round (a sensor that hands its pictures over unmirrored).
void depth_halve(const uint16_t* depth_640, bool flip, DepthMillimetres& depth);

// ---- a Kinect v2's depth as a virtual Kinect v1's (FRR's kinect_v2_depth)
// The virtual v1 is the v2 moved by origin, its depth stretched by z_scale: a point p is
// (p - origin) with z times z_scale.
struct DepthView
{
    Point origin{};
    float z_scale = 1.0f;
};
Point view_point(const DepthView& view, const Point& p);
// The fit view's stretch (FRR's default view): the v2's whole field of view in the v1's picture,
// f1 / (f2 * 240 / 424); about 1.378 for a typical v2 (focal length 366).
float v2_fit_scale(float v2_focal_length);
constexpr float kV2TypicalDepthFocal = 366.0f;
// One v1 pixel value: millimetres << 3 | player, 0 outside 800..4000 mm.
uint16_t v1_depth_pixel(uint32_t millimetres, uint32_t player);
bool v1_depth_project(const Point& p, float& x, float& y);
constexpr uint8_t kNoBody = 255;
struct DepthStats
{
    uint32_t valid = 0, players = 0, filled = 0;
};
// The v1 picture (320x240 values) from a v2's points (three floats each, a z that is not
// positive is none) and each point's body (0..5, kNoBody none; null: none at all). Nearest wins a
// pixel; a one-pixel hole between two neighbours that agree takes their mean.
DepthStats v2_synthesize_depth(const float* points, const uint8_t* body_index, size_t count, const DepthView& view,
                               std::vector<uint16_t>& out);
}  // namespace motion::sensor
