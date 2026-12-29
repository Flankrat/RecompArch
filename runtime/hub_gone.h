// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A game whose hub crashed or was ended from outside. Nobody shows it or can stop it any more, so it saves and ends itself
// (hub_link.cpp, as at Stop). What is here is for when that isn't enough:
//  - a thread that does nothing but watch the hub's pipe ends the program 10 s after the pipe did, whatever else hangs: the
//    game, the thread that listens to the hub, the log. Never while a save is being written (platform/save_gate.h): it waits
//    for those under way, however long they take, and holds up all others. So only a write that never comes back (a disk that
//    doesn't answer) keeps the program.
//  - until it is gone it holds a lock in the game's folder, and the same game started again waits for that: two programs would
//    write the same save. Only a game without its hub holds it, so two of the same game side by side (link cable) go on working.
#include "platform/save_gate.h"

#include <cstdint>
#include <filesystem>

// Begins to watch (a thread; once). A game the hub plays only
void HubGone_Watch();
// The folder with the game's saves, where the lock goes. Until it is set there is none
void HubGone_SetFolder(const std::filesystem::path& folder);
// Before the game opens its saves: waits until no earlier one without its hub is left there. False: there still is one after limitMs
bool HubGone_WaitForLast(const std::filesystem::path& folder, uint32_t limitMs);

// Right before the program ends: returns when no save is being written, and none begins after that
void HubGone_FinishSaves();
// A console library's own gate (family_library.h), which HubGone_FinishSaves looks at too
void HubGone_AlsoSaves(SaveGate* gate);
// For a console that writes its saves itself (save_guard.h): whether one seems to be in work. Without the hub HubGone_FinishSaves
// waits for that as well, 30 s at most: a game that hangs in the middle of its save never ends it
void HubGone_AlsoBusy(bool (*busy)());

extern uint32_t g_hubGoneLimitMs;   // the 10 s (a test sets less)
