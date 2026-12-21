// SPDX-License-Identifier: GPL-3.0-or-later
// A Kinect v1 depth picture drawn from skeletons (RecompArch's own code). Kinect games show the
// player's silhouette from the depth camera, and some read the depth picture for their own body
// tracking; without a sensor there is no picture, so this draws one: each bone a rounded
// cylinder (a capsule) of a person's thickness, seen through the Kinect v1 depth camera's lens,
// nearest surface wins.
//
// The format is the sensor's "depth and player index" picture: one 16-bit value per pixel, the
// distance in millimetres shifted up 3 bits, the player (1, 2; 0 nobody) in the low 3 bits; rows
// top first. The lens: the Kinect SDK's nominal depth focal length, 285.63 pixels at 320x240
// (scaled with the width for 80x60 and 640x480), centre in the middle; a joint at (x, y, z) lands
// at (w/2 + x f / z, h/2 - y f / z) (NuiTransformSkeletonToDepthImage).
//
// Whether a game's OWN depth-based tracking accepts a drawn body (Free Riders' lean / crouch /
// jump from depth) is not known yet: batch 9 tries it; the per-title hook answers those
// detectors from RaMotionRace either way.
#pragma once

#include "motion/motion_types.h"

#include <cstddef>
#include <cstdint>

namespace motion
{
constexpr float kDepthFocal320 = 285.63f;

// Where a skeleton-space point lands in a w x h depth picture (pixels; may be outside).
void ProjectToDepth(Vec3 p, uint32_t w, uint32_t h, float& x, float& y);

// Draws the bodies (joints[i] for player i + 1) into pixels (w x h, pitch values per row).
// background_mm: what pixels without a body hold (0 = no reading). False for a size the sensor
// doesn't have (80x60, 320x240 and 640x480 are allowed) or no buffer.
bool DrawDepth(uint16_t* pixels, uint32_t w, uint32_t h, uint32_t pitch, uint32_t backgroundMm,
               const Joints* const* bodies, size_t count);

// The two halves of a pixel value.
inline uint32_t DepthMm(uint16_t v) { return v >> 3; }
inline uint32_t DepthPlayer(uint16_t v) { return v & 7; }
}  // namespace motion
