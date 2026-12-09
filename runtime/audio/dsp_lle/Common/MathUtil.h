// SPDX-License-Identifier: GPL-2.0-or-later
// RecompArch: the one piece of Dolphin's Common/MathUtil.h its DSP code uses: SaturatingCast,
// an integer converted to a narrower type, clamped to that type's range (the accelerator's
// gain-scaled PCM samples, DSPAccelerator.cpp).
#pragma once
#include <limits>

namespace MathUtil
{
template <typename To, typename From>
constexpr To SaturatingCast(From value)
{
    if (value < (From)std::numeric_limits<To>::min()) return std::numeric_limits<To>::min();
    if (value > (From)std::numeric_limits<To>::max()) return std::numeric_limits<To>::max();
    return (To)value;
}
}   // namespace MathUtil
