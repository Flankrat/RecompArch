// SPDX-License-Identifier: GPL-3.0-or-later
// GameCube / Wii as a console family (family/family.h): the runtime/ code that plays the
// GameCube and Wii games, behind the same plug every console uses. Batch 4 (Dec 2026) moved
// it here from main.cpp with no change in what it does: main.cpp still reads the command line
// and the settings, then asks the family list which family plays the game and starts it
// through the interface (family/family_core.h Family_Launch).
//
// How gc_wii fills the contract, so nobody looks for what isn't there:
//  - Pictures: its renderer IS the host's (Direct3D 11 / Vulkan / OpenGL), drawing straight
//    into the window or the hub's shared textures, so it never calls RaHost.present.
//  - Sound, controllers, overlay, log, crash handler: it is the code those services are made
//    of, so it calls them directly (AudioOut_*, the GameCube/Wii mappings, Notice_Post...).
//  - Settings: the hub's built-in rows; it lists no family rows.
//  - Lifecycle: pause / state hold the game thread (g_pauseRequested, as before); stop has
//    nothing to save (the console's saves are written as the game writes them), the host ends
//    the process; reset isn't offered (the hub restarts the game, as before).
#pragma once

#include "family/family.h"

#include <cstdint>
#include <string>

// What only GameCube/Wii takes from the command line (RaGameInfo.family_options)
struct GcWiiOptions
{
    std::string nandDir;            // the NAND folder (saves, Wii system files): --nand, else the game's nand/
    std::string logPath;            // the log file (for the RECOMP_START_STATE test aid)
    uint32_t crashWatchAddress = 0; // --watch: 0 none
    int profileStart = -1;          // --profile: below 0 none
    int profileDuration = 0;
    bool testCrash = false;         // --test-crash
    int testCrashAfter = 0;         // --test-crash-after <seconds>: 0 off
};

// The family's table (RaFamilyGetFn's shape: nullptr for another interface version)
const RaFamily* GcWii_Family(uint32_t hostAbi);
