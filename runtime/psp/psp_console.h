// SPDX-License-Identifier: GPL-3.0-or-later
// The PSP's row for the hub: a console that is a library beside the program (install/library_consoles.h).
#pragma once
#include "install/library_consoles.h"
#include "psp/psp_console_settings.h"
#include "psp/psp_recognise.h"

inline const LibraryConsole kLibraryConsole_psp = {
    .rom = { .console = "psp", .name = "PSP", .core = "core_psp", .family = "psp", .idPrefix = "PSP", .extensions = ".pbp .prx .elf",
             .pads = 1, .color = { 0.35f, 0.45f, 0.60f }, .recognise = psp_recognise::Game, .unfinished = true, .starts = psp_recognise::Start,
             .library = "recomparch_psp" },
    .files = "PBP, PRX or ELF",
    .noSystemFiles = "None needed: RecompArch brings its own replacement for the PSP's system.",
    .settings = kRaPspSettings, .settingCount = RA_PSP_SETTING_COUNT,
};
