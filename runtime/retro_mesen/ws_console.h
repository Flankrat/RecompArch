// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The WonderSwan's row in the hub (install/library_consoles.h); its family is a library beside the program (cmake/ws.cmake)
#include "install/library_consoles.h"
#include "retro_mesen/ws_cartridge.h"
#include "retro_mesen/ws_settings.h"

inline bool IsWonderSwan(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();   // (the header has the maker's and the game's number, no name)
    return WsCartridge(rom, size);
}

inline const LibraryConsole kLibraryConsole_ws = {
    .rom = { .console = "ws", .name = "WonderSwan", .core = "core_ws", .family = "ws", .idPrefix = "WS", .extensions = ".ws .wsc",
             .pads = 1, .color = { 0.30f, 0.60f, 0.65f }, .recognise = IsWonderSwan, .unfinished = false,
             .library = "recomparch_ws",
             // (ws_family.cpp Buttons())
             .buttons = "the D-pad or left stick is the X buttons, the right stick the Y buttons (also the shoulder buttons and "
                        "triggers). A or B is A, X or Y is B, and Start is Start. In a game that is held upright the D-pad or left "
                        "stick is the Y buttons, the right stick or A, B, X and Y are the X buttons, the right shoulder button or "
                        "trigger is A, and the left one is B." },
    .files = "WS, WSC",
    .noSystemFiles = "None needed: RecompArch starts games without the console's start-up program.",
    .settings = kRaWsSettings,
    .settingCount = RA_WS_SETTING_COUNT,
};
