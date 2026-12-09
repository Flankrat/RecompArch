// SPDX-License-Identifier: GPL-2.0-or-later
// RecompArch: the integer names Dolphin's DSP code uses (Dolphin's Common/CommonTypes.h).
// The DSP LLE sources under runtime/audio/dsp_lle/Core/DSP are Dolphin's (see README.md
// there); the headers in Common/ stand in for the few Dolphin "Common" pieces they include.
#pragma once
#include <cstddef>
#include <cstdint>

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s8 = std::int8_t;
using s16 = std::int16_t;
using s32 = std::int32_t;
using s64 = std::int64_t;
