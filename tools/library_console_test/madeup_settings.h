/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The made-up console's settings, for its row and its family. */
#ifndef RECOMP_MADEUP_SETTINGS_H
#define RECOMP_MADEUP_SETTINGS_H
#include "family/family.h"
static const RaSetting kMadeupSettings[] = {
    { "tone", "Tone", "How high the sound is.", "audio", RA_SETTING_CHOICE, "low", "low=Low|high=High", 0, 0, 1 },
    { "compiled", "Use the compiled code", "Off: the game is interpreted.", "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
};
#define MADEUP_SETTING_COUNT (sizeof(kMadeupSettings) / sizeof(kMadeupSettings[0]))
#endif
