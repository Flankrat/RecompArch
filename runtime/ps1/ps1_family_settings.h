/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_family_settings.h: the PlayStation family's rows on the hub's settings pages (family.h "Settings"), stored under [ps1]
 * in config.ini. */
#ifndef RECOMP_PS1_SETTINGS_H
#define RECOMP_PS1_SETTINGS_H

#include "family/family.h"

static const RaSetting kRaPs1Settings[] = {
    { "region", "Console",
      "Which console runs the game. Automatic: what the game says. European consoles are slower (50 pictures a second instead of 60).",
      "system", RA_SETTING_CHOICE, "auto", "auto=Automatic|ntsc=America, Japan (60)|pal=Europe (50)", 0, 0, 0 },
    { "bios", "Use my BIOS file",
      "For discs, if you have added a PlayStation BIOS file under Key files: most bought games need it. Automatic: they start with it. Never: RecompArch's own version of the console's system runs everything.",
      "system", RA_SETTING_CHOICE, "auto", "auto=Automatic|never=Never", 0, 0, 0 },
    { "ask_bios", "Ask for a BIOS file",
      "Play on a bought disc asks for a PlayStation BIOS file while there is none.",
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
    { "card2", "Memory card in slot 2",
      "For games that copy between two cards or need more room. Kept in the game's own save file, which then holds both cards. Takes effect at the next start.",
      "system", RA_SETTING_BOOL, "0", NULL, 0, 0, 0 },
    { "compiled", "Use the compiled code",
      "Off: the whole game is interpreted, to compare when something looks wrong.",
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
};
#define RA_PS1_SETTING_COUNT (sizeof(kRaPs1Settings) / sizeof(kRaPs1Settings[0]))

#endif
