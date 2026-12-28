// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// dc_settings.h: the Dreamcast's settings rows (family.h, "Settings"): kept in config.ini under [dc], a game's own
// config.ini on top. The hub can include this without the rest of the family.
#include "family/family.h"

#include <cstring>

inline constexpr RaSetting kDcSettings[] = {
    { "compiled", "Compiled code",
      "Runs the game's code as built for this computer. Off: everything is interpreted, which is much slower but gives the "
      "same result, to find out whether a fault is in the built code. Takes effect when the game starts.",
      "system", RA_SETTING_BOOL, "1", nullptr, 0, 0, 0 },
};

inline bool DcSetting_Compiled(const RaHost* host)
{
    const char* v = host->setting ? host->setting(host, "dc.compiled") : nullptr;
    return !v || std::strcmp(v, "0") != 0;
}
