// SPDX-License-Identifier: GPL-3.0-or-later
// A Kinect v1 depth picture drawn from skeletons (motion_depth.h). RecompArch's own code.
#include "motion/motion_depth.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace motion
{
void ProjectToDepth(Vec3 p, uint32_t w, uint32_t h, float& x, float& y)
{
    const float f = kDepthFocal320 * float(w) / 320.0f;
    const float z = std::max(p.z, 0.05f);
    x = float(w) * 0.5f + p.x * f / z;
    y = float(h) * 0.5f - p.y * f / z;
}

namespace
{
// A person's bones as capsules: two joints and a radius in metres.
struct Bone
{
    uint32_t a, b;
    float radius;
};
constexpr Bone kBones[] = {
    {joint::hip_center, joint::shoulder_center, 0.14f},   // the trunk
    {joint::hip_left, joint::hip_right, 0.10f},
    {joint::shoulder_left, joint::shoulder_right, 0.06f},
    {joint::shoulder_center, joint::head, 0.05f},          // the neck
    {joint::head, joint::head, 0.11f},                     // the head (a ball)
    {joint::shoulder_left, joint::elbow_left, 0.055f},
    {joint::elbow_left, joint::wrist_left, 0.045f},
    {joint::wrist_left, joint::hand_left, 0.05f},
    {joint::shoulder_right, joint::elbow_right, 0.055f},
    {joint::elbow_right, joint::wrist_right, 0.045f},
    {joint::wrist_right, joint::hand_right, 0.05f},
    {joint::hip_left, joint::knee_left, 0.08f},
    {joint::knee_left, joint::ankle_left, 0.06f},
    {joint::ankle_left, joint::foot_left, 0.05f},
    {joint::hip_right, joint::knee_right, 0.08f},
    {joint::knee_right, joint::ankle_right, 0.06f},
    {joint::ankle_right, joint::foot_right, 0.05f},
};

void DrawBone(std::vector<float>& zbuf, std::vector<uint8_t>& who, uint32_t w, uint32_t h, Vec3 a, Vec3 b,
              float radius, uint8_t player)
{
    if (a.z <= 0.1f || b.z <= 0.1f) return;   // behind or at the sensor
    const float f = kDepthFocal320 * float(w) / 320.0f;
    float ax, ay, bx, by;
    ProjectToDepth(a, w, h, ax, ay);
    ProjectToDepth(b, w, h, bx, by);
    const float ra = radius * f / a.z, rb = radius * f / b.z, rmax = std::max(ra, rb);
    const int x0 = std::max(0, (int)std::floor(std::min(ax, bx) - rmax));
    const int x1 = std::min((int)w - 1, (int)std::ceil(std::max(ax, bx) + rmax));
    const int y0 = std::max(0, (int)std::floor(std::min(ay, by) - rmax));
    const int y1 = std::min((int)h - 1, (int)std::ceil(std::max(ay, by) + rmax));
    const float dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
        {
            const float px = x + 0.5f, py = y + 0.5f;
            // the nearest point of the bone's line in the picture, and the bone there
            const float t = len2 > 0 ? std::clamp(((px - ax) * dx + (py - ay) * dy) / len2, 0.0f, 1.0f) : 0.0f;
            const Vec3 c = Lerp(a, b, t);
            const float cx = ax + dx * t, cy = ay + dy * t;
            const float rpx = radius * f / c.z;
            const float d2 = (px - cx) * (px - cx) + (py - cy) * (py - cy);
            if (d2 > rpx * rpx) continue;
            // the capsule's near surface: the centre line's depth less the bulge towards us
            const float z = c.z - radius * std::sqrt(std::max(0.0f, 1.0f - d2 / (rpx * rpx)));
            float& slot = zbuf[(size_t)y * w + x];
            if (z < slot)
            {
                slot = z;
                who[(size_t)y * w + x] = player;
            }
        }
}
}  // namespace

bool DrawDepth(uint16_t* pixels, uint32_t w, uint32_t h, uint32_t pitch, uint32_t backgroundMm,
               const Joints* const* bodies, size_t count)
{
    const bool sizeOk = (w == 80 && h == 60) || (w == 320 && h == 240) || (w == 640 && h == 480);
    if (!pixels || !sizeOk) return false;
    if (!pitch) pitch = w;
    if (pitch < w) return false;
    std::vector<float> zbuf((size_t)w * h, 1e9f);
    std::vector<uint8_t> who((size_t)w * h, 0);
    // (players 1..6 fit the 3 bits; the cap keeps it at 2 anyway)
    for (size_t i = 0; i < count && i < 6; i++)
    {
        if (!bodies[i]) continue;
        const Joints& j = *bodies[i];
        for (const Bone& bone : kBones) DrawBone(zbuf, who, w, h, j[bone.a], j[bone.b], bone.radius, uint8_t(i + 1));
    }
    const uint32_t bg = std::min<uint32_t>(backgroundMm, 8191);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
        {
            const size_t i = (size_t)y * w + x;
            uint16_t v = uint16_t(bg << 3);
            if (who[i])
            {
                const uint32_t mm = (uint32_t)std::clamp(std::lround(zbuf[i] * 1000.0f), 0L, 8191L);
                v = uint16_t((mm << 3) | who[i]);
            }
            pixels[(size_t)y * pitch + x] = v;
        }
    return true;
}
}  // namespace motion
