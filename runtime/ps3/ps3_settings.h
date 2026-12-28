// SPDX-License-Identifier: GPL-3.0-or-later
// The PlayStation 3's own settings (family.h "Settings"): the family points at them, the hub shows them.
#pragma once

#include "../family/family.h"

static const RaSetting kPs3Settings[] = {
    { "graphics", "Drawing", "The graphics card is the fast way. The processor does the same, very slowly: to find out whether a fault lies in the drawing.", "graphics",
      RA_SETTING_CHOICE, "card", "card=Graphics card|processor=Processor", 0, 0, 0 },
    { "code", "Game code", "Compiled is the fast way. Interpreted does the same, very slowly: to find out whether a fault lies in the compiled code.", "system",
      RA_SETTING_CHOICE, "compiled", "compiled=Compiled|interpreted=Interpreted", 0, 0, 0 },
};
