// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../../../../cafe_legacy.h"
// The area for fonts and the like (cafe_loader.cpp maps it); the renderer keeps small things of its own at its end
struct MmuRange
{
    uint32 start, size;
    uint32 getEnd() const { return start + size; }
};
inline constexpr MmuRange mmuRange_SHARED_AREA{ 0xF8000000, 0x02000000 };
