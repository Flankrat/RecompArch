// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The rows of the Master System, the Game Gear and the SG-1000 in the hub (runtime/install/library_consoles.h). Their families are
// three libraries beside the program: sms_family.cpp, cmake/sms.cmake.
#include "install/library_consoles.h"
#include "retro_mesen/sms_cart.h"
#include "retro_mesen/sms_settings.h"

template <int Console>
inline bool IsSmsGame(const uint8_t* rom, size_t size, std::string& title)
{
    char name[64];
    title.clear();   // (only homebrew has its name in it)
    if (!sms_is_cart(rom, size, Console)) return false;
    if (sms_name(rom, size, name, sizeof name)) title = name;
    return true;
}

// (sms_family.cpp Buttons())
inline const LibraryConsole kLibraryConsole_sms = {
    .rom = { .console = "sms", .name = "Master System", .core = "core_sms", .family = "sms", .idPrefix = "SMS", .extensions = ".sms",
             .pads = 2, .color = { 0.85f, 0.20f, 0.25f }, .recognise = IsSmsGame<SMS_MASTER_SYSTEM>, .unfinished = false,
             .library = "recomparch_sms",
             .buttons = "the D-pad or left stick moves. A or X is button 1, and B or Y is button 2. Start is the Pause button on the console." },
    .files = "SMS",
    .noSystemFiles = "None needed: RecompArch starts games without the console's start-up program.",
    .settings = kRaSmsSettings,
    .settingCount = RA_SMS_SETTING_COUNT,
};
inline const LibraryConsole kLibraryConsole_gg = {
    .rom = { .console = "gg", .name = "Game Gear", .core = "core_sms", .family = "gg", .idPrefix = "GG", .extensions = ".gg",
             .pads = 1, .color = { 0.25f, 0.45f, 0.80f }, .recognise = IsSmsGame<SMS_GAME_GEAR>, .unfinished = false,
             .library = "recomparch_gg",
             .buttons = "the D-pad or left stick moves. A or X is button 1, and B or Y is button 2. Start is Start." },
    .files = "GG",
    .noSystemFiles = "None needed: RecompArch starts games without the console's start-up program.",
    .settings = kRaGgSettings,
    .settingCount = RA_GG_SETTING_COUNT,
};
inline const LibraryConsole kLibraryConsole_sg = {
    .rom = { .console = "sg", .name = "SG-1000", .core = "core_sms", .family = "sg", .idPrefix = "SG", .extensions = ".sg",
             .pads = 2, .color = { 0.75f, 0.70f, 0.60f }, .recognise = IsSmsGame<SMS_SG1000>, .unfinished = false,
             .library = "recomparch_sg",
             .buttons = "the D-pad or left stick moves. A or X is the left button, and B or Y is the right one. Start is the Pause button on the console." },
    .files = "SG",
    .noSystemFiles = "None needed: the console has no start-up program.",
    .settings = kRaSgSettings,
    .settingCount = RA_SG_SETTING_COUNT,
};
