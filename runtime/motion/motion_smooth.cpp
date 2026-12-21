// SPDX-License-Identifier: GPL-3.0-or-later
// MenuHandSteadying::Steady is derived from Free Riders Recompiled (src/pose_stability.cpp,
// commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled
// contributors, licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026): see motion_smooth.h. PoseSmoother is RecompArch's own.
#include "motion/motion_smooth.h"

#include <algorithm>
#include <cmath>

namespace motion
{
const Joints& PoseSmoother::Step(const Joints& target, float seconds)
{
    if (!m_known || m_tau <= 0 || seconds <= 0)
    {
        m_now = target;
        m_known = true;
        return m_now;
    }
    // The share of the way to go this frame for a first-order follower: 1 - e^(-dt/tau).
    const float t = 1.0f - std::exp(-seconds / m_tau);
    for (size_t i = 0; i < m_now.size(); i++) m_now[i] = Lerp(m_now[i], target[i], t);
    return m_now;
}

void MenuHandSteadying::Steady(Joints& joints, bool inMenu, uint32_t which)
{
    if (!inMenu || m_rest <= 0)
    {
        Forget();
        return;
    }
    const float follow = std::max(kFollowRadius, 2 * m_rest);
    const Vec3 shoulders = joints[joint::shoulder_center];
    const std::array<std::array<uint32_t, 2>, 2> pairs{{{joint::hand_left, joint::wrist_left},
                                                        {joint::hand_right, joint::wrist_right}}};
    for (size_t side = 0; side < pairs.size(); ++side)
    {
        Hand& hand = m_hands[side];
        if (!(which & (1u << side)))
        {
            hand = {};
            continue;
        }
        Vec3& point = joints[pairs[side][0]];
        const std::array<float, 2> now{point.x - shoulders.x, point.y - shoulders.y};
        if (!std::isfinite(now[0]) || !std::isfinite(now[1]))
        {
            hand = {};
            continue;
        }
        if (!hand.known)
        {
            hand = {true, now, now, 0};
            continue;
        }
        // One wrong picture is ignored; two that agree are a movement.
        if (std::hypot(now[0] - hand.last[0], now[1] - hand.last[1]) > kMaxJump && hand.ignored < kMaxIgnoredInARow)
            ++hand.ignored;
        else
        {
            hand.ignored = 0;
            hand.last = now;
            const float dx = now[0] - hand.rest[0], dy = now[1] - hand.rest[1];
            const float away = std::hypot(dx, dy);
            if (away > follow) hand.rest = now;
            else if (away > m_rest)
            {
                const float pulled = 1.0f - m_rest / away;
                hand.rest = {hand.rest[0] + dx * pulled, hand.rest[1] + dy * pulled};
            }
        }
        // Where the hand is drawn: the rest point on the shoulders as they are now, the wrist
        // moved with it.
        const float shiftX = shoulders.x + hand.rest[0] - point.x, shiftY = shoulders.y + hand.rest[1] - point.y;
        for (const uint32_t moved : pairs[side])
        {
            joints[moved].x += shiftX;
            joints[moved].y += shiftY;
        }
    }
}
}  // namespace motion
