// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Nintendo 3DS family's settings rows: the family's table and the hub's page use the same ones
#include "family/family.h"

inline const RaSetting kRaN3dsSettings[] = {
    { "renderer", "Drawing", "What draws the 3DS's graphics. The graphics card needs Vulkan 1.1 and is many times faster. Without it, the processor draws: "
      "exact, but far too slow for most games.", "graphics", RA_SETTING_CHOICE, "auto", "auto=Graphics card, if it can|processor=Processor", 0, 0, 0 },
    { "scale", "Picture size", "How finely the graphics card draws, in steps of the console's own 400 x 240 dots.", "graphics", RA_SETTING_CHOICE, "2",
      "1=1x (as the console)|2=2x|3=3x|4=4x|6=6x", 0, 0, 0 },
};
constexpr uint32_t RA_N3DS_SETTING_COUNT = sizeof(kRaN3dsSettings) / sizeof(kRaN3dsSettings[0]);
