// SPDX-License-Identifier: GPL-3.0-or-later
// PlayerSlots is derived from Free Riders Recompiled (src/kinect_sensor.h and
// src/kinect_sensor.cpp, class KinectPlayerSlots and kinect_expire_frame, commit e2ea76b3),
// Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled contributors,
// licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 9 prep): on motion::Body; the expiry takes a
// microsecond clock value instead of std::chrono time points. The frame writers
// (BuildSkeletonFrame / BuildBodyFrame) are RecompArch's own (they follow FRR's notes on the
// frame's layout and the emulated floor; the layout itself is family.h's RaNuiSkeletonFrame).
//
// THE TWO-SKELETON CAP (owner ruling K4, Dec 19 2026). The Kinect titles copy every TRACKED
// skeleton of a frame into a list with room for two (Sonic Free Riders: at its Kinect manager
// +7740); a third overwrites what comes after the list (+7748) and a fourth the Kinect thread's
// stop flag (+7752). So every path into a game goes through these writers, which never mark more
// than RA_MOTION_PLAYERS (2) skeletons tracked, whatever they are given.
#pragma once

#include "family/family.h"
#include "motion/motion_types.h"

#include <vector>

namespace motion
{
// One body as a source sees it (posed from controls now; a sensor's later).
struct Body
{
    uint32_t tracking_id = 0;   // 0: not a body (ignored)
    Joints joints{};
    std::array<uint32_t, kJoints> states{};   // RA_NUI_* per joint
    Vec3 position{};                          // the body's centre
    uint32_t enrollment = RA_NUI_UNIDENTIFIED;
};

// Which of the tracked bodies play as the game's two players. A game follows a player by the
// slot and the tracking id it identified, so a body keeps its slot for as long as it is
// tracked, and a body that steps in takes whichever slot is free (the first player's first).
class PlayerSlots
{
public:
    static constexpr uint32_t kPlayers = RA_MOTION_PLAYERS;
    // The body in each slot for this frame, or null for an empty slot.
    std::array<const Body*, kPlayers> Assign(const std::vector<Body>& bodies);
    // Keeps only the slotted bodies, each once (a source that repeats an id must not make a
    // third tracked skeleton either); returns how many it dropped.
    size_t Retain(std::vector<Body>& bodies);

private:
    std::array<uint32_t, kPlayers> m_tracking{};   // ids; 0 is free
};

// Bodies older than half a second are gone (a source that stopped sending): true if it cleared
// them now.
bool ExpireBodies(std::vector<Body>& bodies, uint64_t capturedUs, uint64_t nowUs);

// The Kinect v1 skeleton frame for these bodies: the header (time, frame number, the floor 1 m
// below the sensor, gravity straight down), each body tracked in its slot (0, 1) with every joint
// tracked, every other slot empty. Never more than RA_MOTION_PLAYERS tracked: bodies past the
// second are left out. Returns how many it marked tracked.
uint32_t BuildSkeletonFrame(RaNuiSkeletonFrame& out, uint32_t frameNumber, uint64_t timestampMs,
                            const Body* const* bodies, size_t count);
// The same bodies as family.h's RaBodyFrame (body() of RaHost); count is capped the same way.
uint32_t BuildBodyFrame(RaBodyFrame& out, uint64_t timeUs, const Body* const* bodies, size_t count);
// How many skeletons a frame marks tracked (tests, and a guard before a frame goes to a game).
uint32_t CountTracked(const RaNuiSkeletonFrame& frame);
}  // namespace motion
