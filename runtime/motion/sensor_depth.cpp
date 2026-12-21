// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/kinect_depth_body.cpp and src/kinect_v2_depth.cpp,
// commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and
// the Free Riders Recompiled contributors, licensed GPL-3.0-or-later.
// https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 13): see sensor_depth.h. The measured constants (joint
// places, surface-to-joint depths, the colour camera's shift) are FRR's, from its replays of real
// Kinect v1 / v2 recordings.
#include "motion/sensor_depth.h"
#include "motion/motion_types.h"
#include "motion/pose_skeleton.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <utility>

namespace motion::sensor
{
namespace
{
constexpr float kColourFocal = 531.15f;   // NuiImageCamera.h's nominal colour focal length at 640x480
// A joint is inside the body, behind the surface the depth sees (FRR, measured on a real v1).
constexpr float kTorsoSurfaceToJoint = 0.12f;
float surface_to_joint(uint32_t point)
{
    using namespace pose_point;
    switch (point)
    {
    case shoulder_left: case shoulder_right: return 0.07f;
    case hip_left: case hip_right: return 0.10f;
    case knee_left: case knee_right: return 0.085f;
    case ankle_left: case ankle_right: return 0.055f;
    default: return 0.04f;
    }
}

Point middle(const Point& a, const Point& b) { return {(a[0] + b[0]) * 0.5f, (a[1] + b[1]) * 0.5f, (a[2] + b[2]) * 0.5f}; }

// Where the Kinect runtimes put their joints, relative to the model's points: along the torso (in
// parts of its length), the hand past the wrist (along the forearm), and how much deeper a v2
// puts its hips and spine (FRR's medians over real recordings).
struct Places
{
    float hips, hip_center, spine, shoulder_center, shoulders, head;
    float hand;
    float hips_deeper, hip_center_deeper, spine_deeper;
};
constexpr Places kV1Places{0.175f, 0.29f, 0.447f, 0.126f, -0.106f, 0.124f, 0.3f, 0, 0, 0};
constexpr Places kV2Places{-0.071f, -0.089f, 0.527f, -0.02f, -0.135f, 0.053f, 0.3f, 0.045f, 0.095f, 0.06f};

void runtime_joint_places(const Places& places, SkeletonJoints& joints, JointStates& states)
{
    const auto plus = [](const Point& a, const Point& d, float k) { return Point{a[0] + d[0] * k, a[1] + d[1] * k, a[2] + d[2] * k}; };
    const auto minus = [](const Point& a, const Point& b) { return Point{a[0] - b[0], a[1] - b[1], a[2] - b[2]}; };
    const Point hips = middle(joints[joint::hip_left], joints[joint::hip_right]);
    const Point shoulders = middle(joints[joint::shoulder_left], joints[joint::shoulder_right]);
    const Point up = minus(shoulders, hips);
    joints[joint::hip_left] = plus(joints[joint::hip_left], up, places.hips);
    joints[joint::hip_right] = plus(joints[joint::hip_right], up, places.hips);
    joints[joint::hip_center] = plus(hips, up, places.hip_center);
    joints[joint::spine] = plus(hips, up, places.spine);
    joints[joint::shoulder_center] = plus(shoulders, up, places.shoulder_center);
    joints[joint::shoulder_left] = plus(joints[joint::shoulder_left], up, places.shoulders);
    joints[joint::shoulder_right] = plus(joints[joint::shoulder_right], up, places.shoulders);
    joints[joint::head] = plus(joints[joint::head], up, places.head);
    joints[joint::hip_left][2] += places.hips_deeper;
    joints[joint::hip_right][2] += places.hips_deeper;
    joints[joint::hip_center][2] += places.hip_center_deeper;
    joints[joint::spine][2] += places.spine_deeper;
    const uint32_t torso = (std::min)({states[joint::hip_left], states[joint::hip_right], states[joint::shoulder_left],
                                       states[joint::shoulder_right]});
    for (const uint32_t moved : {joint::hip_left, joint::hip_right, joint::hip_center, joint::spine, joint::shoulder_center,
                                 joint::shoulder_left, joint::shoulder_right, joint::head})
        states[moved] = (std::min)(states[moved], torso);
    for (const auto& [wrist, hand, elbow] : {std::array<uint32_t, 3>{joint::wrist_left, joint::hand_left, joint::elbow_left},
                                             std::array<uint32_t, 3>{joint::wrist_right, joint::hand_right, joint::elbow_right}})
    {
        joints[wrist] = joints[hand];
        states[wrist] = states[hand];
        joints[hand] = plus(joints[hand], minus(joints[hand], joints[elbow]), places.hand);
        states[hand] = (std::min)(states[hand], states[elbow]);
    }
}

// FRR's sampling radii were chosen on the v1's 320 pixels across.
int scaled_radius(const DepthCamera& camera, int radius_at_320)
{
    return (std::max)(1, int(std::lround(float(radius_at_320) * float(camera.width) / float(kDepthWidth))));
}
}  // namespace

Point depth_pixel_point(const DepthCamera& camera, float x, float y, float metres)
{
    return {(x - camera.centre_x) * metres / camera.focal_x, (camera.centre_y - y) * metres / camera.focal_y, metres};
}

std::array<float, 2> colour_to_depth_pixel(float x, float y)
{
    return {160.0f + (x - 320.0f) * kV1DepthFocal / kColourFocal + kV1ColourShiftX,
            120.0f + (y - 240.0f) * kV1DepthFocal / kColourFocal + kV1ColourShiftY};
}

float depth_at(const DepthMillimetres& depth, const DepthCamera& camera, float depth_x, float depth_y, int radius,
               float near, float far)
{
    if (depth.size() != camera.pixels()) return 0;
    const int cx = int(std::lround(depth_x)), cy = int(std::lround(depth_y));
    std::vector<uint16_t> found;
    for (int y = cy - radius; y <= cy + radius; ++y)
        for (int x = cx - radius; x <= cx + radius; ++x)
        {
            if (x < 0 || y < 0 || x >= int(camera.width) || y >= int(camera.height)) continue;
            const uint16_t mm = depth[size_t(y) * camera.width + size_t(x)];
            if (mm && mm >= near * 1000.0f && mm <= far * 1000.0f) found.push_back(mm);
        }
    if (found.empty()) return 0;
    std::nth_element(found.begin(), found.begin() + found.size() / 2, found.end());
    return found[found.size() / 2] / 1000.0f;
}

void ColourDepthGrid::build(const int32_t* colour_of_depth, const DepthMillimetres& depth, const DepthCamera& camera,
                            uint32_t colour_width, uint32_t colour_height, uint32_t cell, bool flip)
{
    cell_ = (std::max)(cell, 1u);
    columns_ = (colour_width + cell_ - 1) / cell_;
    rows_ = (colour_height + cell_ - 1) / cell_;
    depth_width_ = camera.width;
    nearest_.assign(size_t(columns_) * rows_, -1);
    millimetres_.assign(nearest_.size(), 0);
    if (!colour_of_depth || depth.size() != camera.pixels()) return;
    const int64_t colour_pixels = int64_t(colour_width) * colour_height;
    for (size_t i = 0; i < camera.pixels(); ++i)
    {
        const int32_t colour = colour_of_depth[i];
        if (colour < 0 || colour >= colour_pixels) continue;
        uint32_t depth_x = uint32_t(i % camera.width);
        const uint32_t depth_y = uint32_t(i / camera.width);
        uint32_t colour_x = uint32_t(colour) % colour_width;
        const uint32_t colour_y = uint32_t(colour) / colour_width;
        if (flip)
        {
            depth_x = camera.width - 1 - depth_x;
            colour_x = colour_width - 1 - colour_x;
        }
        const size_t at = size_t(depth_y) * camera.width + depth_x;
        const uint16_t mm = depth[at];
        if (!mm) continue;
        const size_t into = size_t(colour_y / cell_) * columns_ + colour_x / cell_;
        if (nearest_[into] < 0 || mm < millimetres_[into])
        {
            nearest_[into] = int32_t(at);
            millimetres_[into] = mm;
        }
    }
}

bool ColourDepthGrid::find(float x, float y, float& depth_x, float& depth_y) const
{
    if (!(x >= 0) || !(y >= 0) || !depth_width_) return false;
    const int column = int(x) / int(cell_), row = int(y) / int(cell_);
    if (column >= int(columns_) || row >= int(rows_)) return false;
    for (int ring = 0; ring <= 3; ++ring)
    {
        int32_t best = -1;
        uint16_t best_mm = 0;
        for (int r = row - ring; r <= row + ring; ++r)
            for (int c = column - ring; c <= column + ring; ++c)
            {
                if ((std::max)(std::abs(r - row), std::abs(c - column)) != ring) continue;
                if (r < 0 || c < 0 || r >= int(rows_) || c >= int(columns_)) continue;
                const size_t at = size_t(r) * columns_ + size_t(c);
                if (nearest_[at] >= 0 && (best < 0 || millimetres_[at] < best_mm))
                {
                    best = nearest_[at];
                    best_mm = millimetres_[at];
                }
            }
        if (best >= 0)
        {
            depth_x = float(uint32_t(best) % depth_width_);
            depth_y = float(uint32_t(best) / depth_width_);
            return true;
        }
    }
    return false;
}

void depth_camera_points(const DepthMillimetres& depth, const DepthCamera& camera, std::vector<float>& points)
{
    points.assign(camera.pixels() * 3, 0.0f);
    if (depth.size() != camera.pixels()) return;
    for (size_t i = 0; i < camera.pixels(); ++i)
    {
        if (!depth[i]) continue;
        const Point at = depth_pixel_point(camera, float(i % camera.width), float(i / camera.width), depth[i] / 1000.0f);
        points[3 * i] = at[0];
        points[3 * i + 1] = at[1];
        points[3 * i + 2] = at[2];
    }
}

// The 20 joints from the 17 placed points: the pose pipeline's PoseNuiJoints (pose_skeleton.h, batch 14),
// so a webcam's and a Kinect's skeletons name their joints alike.
static void PlacedJoints(const std::array<Point, pose_point::count>& points, const std::array<uint32_t, pose_point::count>& states,
                  SkeletonJoints& joints, JointStates& joint_states)
{
    std::array<Vec3, pose_point::count> placed{};
    for (uint32_t i = 0; i < pose_point::count; i++) placed[i] = {points[i][0], points[i][1], points[i][2]};
    Joints out{};
    std::array<uint32_t, kJoints> outStates{};
    PoseNuiJoints(placed, states, out, outStates);
    for (uint32_t j = 0; j < kJoints; j++) joints[j] = {out[j].x, out[j].y, out[j].z}, joint_states[j] = outStates[j];
}

bool depth_body_v1(const PoseLandmarks& landmarks, const DepthMillimetres& depth, const DepthBodySettings& settings,
                   SkeletonJoints& joints, JointStates& joint_states)
{
    const auto to_depth = [](float x, float y, float& depth_x, float& depth_y) {
        const auto place = colour_to_depth_pixel(x, y);
        depth_x = place[0];
        depth_y = place[1];
        return true;
    };
    return depth_body(landmarks, depth, DepthCamera{}, to_depth, settings, joints, joint_states);
}

bool depth_body(const PoseLandmarks& given, const DepthMillimetres& depth, const DepthCamera& camera,
                const ColourToDepth& to_depth, const DepthBodySettings& settings, SkeletonJoints& joints,
                JointStates& joint_states)
{
    using namespace pose_point;
    if (depth.size() != camera.pixels() || !to_depth) return false;
    // The model names the sides from the body it sees; in a mirrored picture it sees a mirrored
    // body: its right hand is the player's left.
    PoseLandmarks landmarks = given;
    for (const auto& pair : {std::pair{shoulder_left, shoulder_right}, {elbow_left, elbow_right}, {wrist_left, wrist_right},
                             {hip_left, hip_right}, {knee_left, knee_right}, {ankle_left, ankle_right},
                             {eye_left, eye_right}, {ear_left, ear_right}})
        std::swap(landmarks[pair.first], landmarks[pair.second]);
    for (const auto& point : landmarks)
        if (!point.has_world || !std::isfinite(point.world[0]) || !std::isfinite(point.world[1]) || !std::isfinite(point.world[2]))
            return false;
    const float torso = (std::min)((std::min)(landmarks[shoulder_left].score, landmarks[shoulder_right].score),
                                   (std::min)(landmarks[hip_left].score, landmarks[hip_right].score));
    if (!(torso >= settings.min_score)) return false;

    // Where the torso is: its depth at the shoulders, the spine and the hips.
    const auto pixel = [&](uint32_t point) { return std::array<float, 2>{landmarks[point].x, landmarks[point].y}; };
    const auto pixel_middle = [](const std::array<float, 2>& a, const std::array<float, 2>& b) {
        return std::array<float, 2>{(a[0] + b[0]) * 0.5f, (a[1] + b[1]) * 0.5f};
    };
    const auto shoulders = pixel_middle(pixel(shoulder_left), pixel(shoulder_right));
    const auto hips = pixel_middle(pixel(hip_left), pixel(hip_right));
    std::vector<float> torso_depths;
    for (const auto& at : {shoulders, pixel_middle(shoulders, hips), hips})
    {
        float x = 0, y = 0;
        if (!to_depth(at[0], at[1], x, y)) continue;
        if (const float metres = depth_at(depth, camera, x, y, scaled_radius(camera, 4), 0.5f, 4.5f); metres > 0)
            torso_depths.push_back(metres);
    }
    float hips_x = 0, hips_y = 0;
    if (torso_depths.empty() || !to_depth(hips[0], hips[1], hips_x, hips_y)) return false;
    std::sort(torso_depths.begin(), torso_depths.end());
    const float torso_depth = torso_depths[torso_depths.size() / 2] + kTorsoSurfaceToJoint;

    // The model's shape placed with its hips there (its world points are the picture's way round:
    // x right, y down, z away; the picture is mirrored like the runtime's, so x carries across).
    const Point anchor = depth_pixel_point(camera, hips_x, hips_y, torso_depth);
    const Point world_centre = middle(landmarks[hip_left].world, landmarks[hip_right].world);
    const auto shape = [&](uint32_t point) -> Point {
        const auto& world = landmarks[point].world;
        return {anchor[0] + (world[0] - world_centre[0]), anchor[1] - (world[1] - world_centre[1]),
                anchor[2] + (world[2] - world_centre[2])};
    };
    std::array<Point, pose_point::count> points{};
    std::array<uint32_t, pose_point::count> states{};
    for (uint32_t point = 0; point < pose_point::count; ++point)
    {
        points[point] = shape(point);
        states[point] = 1;
        if (landmarks[point].score < settings.min_score) continue;
        float x = 0, y = 0;
        if (!to_depth(landmarks[point].x, landmarks[point].y, x, y)) continue;
        const float expected = points[point][2] - surface_to_joint(point);
        const bool arm = point == elbow_left || point == elbow_right || point == wrist_left || point == wrist_right;
        const float agreement = arm ? settings.arm_agreement : settings.joint_agreement;
        const float metres = depth_at(depth, camera, x, y, scaled_radius(camera, 2), expected - agreement, expected + agreement);
        if (metres <= 0) continue;
        points[point] = depth_pixel_point(camera, x, y, metres + surface_to_joint(point));
        states[point] = 2;
    }
    PlacedJoints(points, states, joints, joint_states);
    joints[joint::head][2] += 0.07f;   // the head's centre is behind the nose
    if (settings.places != JointPlaces::model)
        runtime_joint_places(settings.places == JointPlaces::v2 ? kV2Places : kV1Places, joints, joint_states);
    return true;
}

uint32_t cut_player(const DepthMillimetres& depth, const DepthCamera& camera, const SkeletonJoints& joints, uint8_t player,
                    const PlayerCutSettings& settings, std::vector<uint8_t>& index)
{
    const size_t count = camera.pixels();
    const uint32_t width = camera.width, height = camera.height;
    if (depth.size() != count || !player || player > 6) return 0;
    if (index.size() != count) index.assign(count, 0);
    // The space the player may fill: the skeleton's box with a margin, down to just above the
    // floor under the lower ankle.
    Point low = joints[0], high = joints[0];
    for (const auto& at : joints)
        for (int axis = 0; axis < 3; ++axis)
        {
            low[axis] = (std::min)(low[axis], at[axis]);
            high[axis] = (std::max)(high[axis], at[axis]);
        }
    const float floor_y = (std::min)(joints[joint::ankle_left][1], joints[joint::ankle_right][1]) - settings.floor_metres;
    const auto inside = [&](const Point& at) {
        return at[0] >= low[0] - settings.margin_metres && at[0] <= high[0] + settings.margin_metres && at[1] >= floor_y &&
               at[1] <= high[1] + settings.margin_metres && at[2] >= low[2] - settings.margin_metres &&
               at[2] <= high[2] + settings.margin_metres;
    };
    const auto point_at = [&](size_t i) {
        return depth_pixel_point(camera, float(i % width), float(i / width), depth[i] / 1000.0f);
    };
    std::vector<size_t> queue;
    std::vector<uint8_t> seen(count, 0);
    for (const auto& at : joints)
    {
        if (!(at[2] > 0.1f)) continue;
        const int x = int(std::lround(camera.centre_x + at[0] * camera.focal_x / at[2]));
        const int y = int(std::lround(camera.centre_y - at[1] * camera.focal_y / at[2]));
        if (x < 0 || y < 0 || x >= int(width) || y >= int(height)) continue;
        const size_t i = size_t(y) * width + size_t(x);
        if (seen[i] || !depth[i] || std::fabs(depth[i] / 1000.0f - at[2]) > 0.3f || !inside(point_at(i))) continue;
        seen[i] = 1;
        queue.push_back(i);
    }
    const float step_mm = settings.step_metres * 1000.0f;
    uint32_t marked = 0;
    for (size_t next = 0; next < queue.size(); ++next)
    {
        const size_t i = queue[next];
        index[i] = player;
        ++marked;
        const size_t x = i % width, y = i / width;
        const size_t neighbours[4] = {x > 0 ? i - 1 : i, x + 1 < width ? i + 1 : i, y > 0 ? i - width : i,
                                      y + 1 < height ? i + width : i};
        for (const size_t n : neighbours)
        {
            if (n == i || seen[n] || !depth[n]) continue;
            if (std::fabs(float(depth[n]) - float(depth[i])) > step_mm) continue;
            if (!inside(point_at(n))) continue;
            seen[n] = 1;
            queue.push_back(n);
        }
    }
    return marked;
}

void depth_and_player(const DepthMillimetres& depth, const std::vector<uint8_t>& index, std::vector<uint16_t>& pixels)
{
    pixels.resize(depth.size());
    for (size_t i = 0; i < depth.size(); ++i)
    {
        const uint16_t mm = (std::min)(depth[i], uint16_t(8191));
        pixels[i] = uint16_t(mm << 3 | (i < index.size() ? index[i] & 7 : 0));
    }
}

void depth_halve(const uint16_t* depth_640, bool flip, DepthMillimetres& depth)
{
    depth.assign(size_t(kDepthWidth) * kDepthHeight, 0);
    for (uint32_t y = 0; y < kDepthHeight; ++y)
        for (uint32_t x = 0; x < kDepthWidth; ++x)
        {
            uint16_t nearest = 0;
            for (uint32_t dy = 0; dy < 2; ++dy)
                for (uint32_t dx = 0; dx < 2; ++dx)
                {
                    const uint32_t sx = flip ? 639 - (2 * x + dx) : 2 * x + dx;
                    if (const uint16_t mm = depth_640[size_t(2 * y + dy) * 640 + sx]; mm && (!nearest || mm < nearest)) nearest = mm;
                }
            depth[size_t(y) * kDepthWidth + x] = nearest;
        }
}

// ---- Kinect v2 -> virtual v1
Point view_point(const DepthView& view, const Point& p)
{
    return {p[0] - view.origin[0], p[1] - view.origin[1], (p[2] - view.origin[2]) * view.z_scale};
}

float v2_fit_scale(float v2_focal_length)
{
    if (!(v2_focal_length > 0.0f) || !std::isfinite(v2_focal_length)) v2_focal_length = kV2TypicalDepthFocal;
    return kV1DepthFocal / (v2_focal_length * float(kDepthHeight) / float(kV2DepthHeight));
}

uint16_t v1_depth_pixel(uint32_t millimetres, uint32_t player)
{
    if (millimetres < kV1DepthMinimumMm || millimetres > kV1DepthMaximumMm) return 0;
    return uint16_t(millimetres << 3 | (player & 7u));
}

bool v1_depth_project(const Point& p, float& x, float& y)
{
    if (!(p[2] > std::numeric_limits<float>::epsilon())) return false;   // NuiTransformSkeletonToDepthImage's test
    x = 160.0f + p[0] * kV1DepthFocal / p[2];
    y = 120.0f - p[1] * kV1DepthFocal / p[2];
    return std::isfinite(x) && std::isfinite(y);
}

DepthStats v2_synthesize_depth(const float* points, const uint8_t* body_index, size_t count, const DepthView& view,
                               std::vector<uint16_t>& out)
{
    constexpr uint32_t width = kDepthWidth, height = kDepthHeight;
    constexpr size_t pixels = size_t(width) * height;
    constexpr float empty = std::numeric_limits<float>::infinity();
    std::vector<float> nearest(pixels, empty);
    std::vector<uint8_t> player(pixels, 0);
    for (size_t i = 0; i < count; ++i)
    {
        const float* p = points + 3 * i;
        if (!(p[2] > 0.0f) || !std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) continue;
        const Point seen = view_point(view, {p[0], p[1], p[2]});
        float x = 0, y = 0;
        if (!v1_depth_project(seen, x, y)) continue;
        const float column = std::floor(x + 0.5f), row = std::floor(y + 0.5f);
        if (column < 0 || row < 0 || column >= float(width) || row >= float(height)) continue;
        const size_t at = size_t(row) * width + size_t(column);
        if (seen[2] < nearest[at])
        {
            nearest[at] = seen[2];
            const uint32_t body = body_index ? body_index[i] : kNoBody;
            player[at] = uint8_t(body < 6 ? body + 1 : 0);
        }
    }
    DepthStats stats;
    std::vector<float> depth = nearest;
    for (uint32_t row = 0; row < height; ++row)
        for (uint32_t column = 0; column < width; ++column)
        {
            const size_t at = size_t(row) * width + column;
            if (nearest[at] != empty) continue;
            const auto pair = [&](size_t a, size_t b) {
                if (nearest[a] == empty || nearest[b] == empty || player[a] != player[b]) return false;
                if (std::fabs(nearest[a] - nearest[b]) > 0.05f) return false;
                depth[at] = (nearest[a] + nearest[b]) / 2.0f;
                player[at] = player[a];
                return true;
            };
            if ((column > 0 && column + 1 < width && pair(at - 1, at + 1)) || (row > 0 && row + 1 < height && pair(at - width, at + width)))
                ++stats.filled;
        }
    out.assign(pixels, 0);
    for (size_t at = 0; at < pixels; ++at)
    {
        if (depth[at] == empty) continue;
        const uint16_t value = v1_depth_pixel(uint32_t(std::lround(double(depth[at]) * 1000.0)), player[at]);
        out[at] = value;
        if (value)
        {
            ++stats.valid;
            if (value & 7u) ++stats.players;
        }
    }
    return stats;
}
}  // namespace motion::sensor
