// SPDX-License-Identifier: GPL-3.0-or-later
// PlayerSlots and ExpireBodies are derived from Free Riders Recompiled (src/kinect_sensor.cpp,
// KinectPlayerSlots::assign / retain and kinect_expire_frame, commit e2ea76b3),
// Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled contributors,
// licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026): see motion_slots.h. The frame writers are RecompArch's own.
#include "motion/motion_slots.h"

#include <algorithm>
#include <cstring>

namespace motion
{
std::array<const Body*, PlayerSlots::kPlayers> PlayerSlots::Assign(const std::vector<Body>& bodies)
{
    std::array<const Body*, kPlayers> chosen{};
    const auto find = [&](uint32_t id) -> const Body* {
        for (const Body& body : bodies)
            if (body.tracking_id == id) return &body;
        return nullptr;
    };
    // A body still tracked keeps its slot; a lost one frees it.
    for (uint32_t slot = 0; slot < kPlayers; ++slot)
    {
        chosen[slot] = m_tracking[slot] ? find(m_tracking[slot]) : nullptr;
        if (!chosen[slot]) m_tracking[slot] = 0;
    }
    // Bodies not yet playing take the free slots, the first player's first.
    for (const Body& body : bodies)
    {
        if (!body.tracking_id) continue;
        if (std::find(m_tracking.begin(), m_tracking.end(), body.tracking_id) != m_tracking.end()) continue;
        for (uint32_t slot = 0; slot < kPlayers; ++slot)
            if (!m_tracking[slot])
            {
                m_tracking[slot] = body.tracking_id;
                chosen[slot] = &body;
                break;
            }
    }
    return chosen;
}

size_t PlayerSlots::Retain(std::vector<Body>& bodies)
{
    Assign(bodies);
    const size_t before = bodies.size();
    std::array<bool, kPlayers> kept{};
    std::erase_if(bodies, [&](const Body& body) {
        if (!body.tracking_id) return true;
        const auto slot = std::find(m_tracking.begin(), m_tracking.end(), body.tracking_id);
        if (slot == m_tracking.end()) return true;
        bool& taken = kept[size_t(slot - m_tracking.begin())];
        if (taken) return true;
        taken = true;
        return false;
    });
    return before - bodies.size();
}

bool ExpireBodies(std::vector<Body>& bodies, uint64_t capturedUs, uint64_t nowUs)
{
    if (bodies.empty()) return false;
    if (capturedUs && nowUs >= capturedUs && nowUs - capturedUs <= 500000) return false;
    bodies.clear();
    return true;
}

// ---- the frame writers: RecompArch's own ----------------------------------------------------
namespace
{
RaNuiVector4 V4(Vec3 v, float w) { return {v.x, v.y, v.z, w}; }
}

uint32_t BuildSkeletonFrame(RaNuiSkeletonFrame& out, uint32_t frameNumber, uint64_t timestampMs,
                            const Body* const* bodies, size_t count)
{
    std::memset(&out, 0, sizeof(out));
    out.timestamp_ms = timestampMs;
    out.frame_number = frameNumber;
    // The floor 1 m below the sensor (plane 0x + 1y + 0z + 1 = 0) and gravity straight down, as
    // FRR's emulated player has them.
    out.floor_clip_plane = {0.0f, 1.0f, 0.0f, 1.0f};
    out.normal_to_gravity = {0.0f, 1.0f, 0.0f, 0.0f};
    uint32_t tracked = 0;
    for (size_t i = 0; i < count && tracked < RA_MOTION_PLAYERS; i++)
    {
        const Body* b = bodies[i];
        if (!b || !b->tracking_id) continue;
        // Slot = the player's place (player 1 in slot 0); a game finds players by tracking id.
        RaNuiSkeletonData& s = out.skeleton[tracked];
        s.tracking_state = RA_NUI_TRACKED;
        s.tracking_id = b->tracking_id;
        s.enrollment_index = b->enrollment;
        s.user_index = tracked;
        s.position = V4(b->position, 1.0f);
        for (uint32_t j = 0; j < kJoints; j++)
        {
            s.joint[j] = V4(b->joints[j], 1.0f);
            s.joint_state[j] = std::min<uint32_t>(b->states[j], RA_NUI_TRACKED);
        }
        tracked++;
    }
    return tracked;
}

uint32_t BuildBodyFrame(RaBodyFrame& out, uint64_t timeUs, const Body* const* bodies, size_t count)
{
    const uint32_t size = out.struct_size;
    std::memset(&out, 0, sizeof(out));
    out.struct_size = size;
    out.source = RA_BODY_POSED;
    out.time_us = timeUs;
    uint32_t n = 0;
    for (size_t i = 0; i < count && n < RA_MOTION_PLAYERS; i++)
    {
        const Body* b = bodies[i];
        if (!b || !b->tracking_id) continue;
        RaBody& o = out.body[n++];
        o.tracked = 1;
        for (uint32_t j = 0; j < kJoints; j++)
            o.joint[j] = {b->joints[j].x, b->joints[j].y, b->joints[j].z, std::min<uint32_t>(b->states[j], RA_NUI_TRACKED)};
    }
    out.count = n;
    return n;
}

uint32_t CountTracked(const RaNuiSkeletonFrame& frame)
{
    uint32_t n = 0;
    for (const RaNuiSkeletonData& s : frame.skeleton) n += s.tracking_state == RA_NUI_TRACKED ? 1 : 0;
    return n;
}
}  // namespace motion
