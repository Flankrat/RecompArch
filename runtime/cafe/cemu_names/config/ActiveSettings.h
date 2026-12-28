// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The settings Cemu's graphics code asks for. Those a player should have are filled in from the family's
// settings (../../cafe_graphics.h); the rest have Cemu's defaults.
#include "CemuConfig.h"

struct ActiveSettings
{
    static fs::path GetCachePath(std::string_view file = {}) { return s_cache / _utf8ToPath(file); }
    template <class... A> static fs::path GetCachePath(std::string_view file, A&&... a) { return s_cache / _utf8ToPath(std::vformat(file, std::make_format_args(a...))); }
    template <class... A> static fs::path GetUserDataPath(std::string_view file, A&&... a) { return GetCachePath(file, a...); }
    static bool DumpShadersEnabled() { return false; }
    static bool DumpTexturesEnabled() { return false; }
    static bool RenderUpsideDownEnabled() { return false; }
    static bool WaitForGX2DrawDoneEnabled() { return true; }
    static bool ShaderPreventInfiniteLoopsEnabled() { return false; }
    static bool FlushGPUCacheOnSwap() { return false; }
    static bool ForceSamplerRoundToPrecision() { return false; }
    static bool AlphaTestBias() { return false; }
    static bool AudioOutputOnlyAux() { return false; }     // (snd_core: a debugging switch of Cemu's)
    static float GetTVGamma();       // 2.2 and what the game adds (cafe_graphics.cpp)
    static float GetDRCGamma();
    static uint32 GetPersistentId() { return 0x80000001; }
    static uint8 GetTimerShiftFactor() { return 3; }
    inline static fs::path s_cache;
};
