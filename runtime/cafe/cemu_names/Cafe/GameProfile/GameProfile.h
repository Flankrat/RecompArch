// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "config/CemuConfig.h"
struct GameProfile
{
    AccurateShaderMulOption GetAccurateShaderMul() const { return AccurateShaderMulOption::True; }
    bool GetShaderFastMath() const { return true; }
    PositionInvariance GetPositionInvariance() const { return PositionInvariance::Auto; }
};
inline const std::unique_ptr<GameProfile> g_current_game_profile = std::make_unique<GameProfile>();
