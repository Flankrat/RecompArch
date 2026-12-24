// SPDX-License-Identifier: GPL-3.0-or-later
// The hub child's services for console families (family/family.h): the RaHost table, filled
// with RecompArch's own log, folders, settings, sound output, controller mappings and overlay
// notices, and the list of families this program has.
//
// The list holds the families compiled in: GameCube / Wii (family/gc_wii_family.h). Families in
// a library of their own (a DLL / .so, owner decision D2: the original Xbox from batch 6, the
// Xbox 360 from batch 7) are loaded with FamilyHost_LoadLibrary for the game that needs them; a console whose family is a
// library beside the program (install/library_consoles.h) with FamilyHost_LoadConsole.
#pragma once

#include "family/family.h"

#include <cstddef>
#include <filesystem>
#include <map>
#include <string>

struct RomConsole;

// The host table (one per process; it never changes)
const RaHost* FamilyHost_Get();
// The families this program has, in the order they are asked "is this game yours?"
const RaFamily* const* FamilyHost_List(size_t& count);
// The hub saved settings (hub_link's reload-config): the texts setting() handed out before
// are dropped (family.h: valid until the next apply_settings); call before Family_ApplySettings
void FamilyHost_SettingsChanged();
// The player ends the game (the hub's Stop, the game's window closed, the Stop hotkey): the family
// saves what it must, then the program ends. Returns at once; asked again: nothing.
void FamilyHost_EndGame();
// Asked, and not over yet (hub_link.cpp tells the hub, which waits longer then)
bool FamilyHost_Ending();
// The console families' rows as the hub saved them (config.h Config::familySettings) become the
// ones in use, under the lock setting() reads them with
void FamilyHost_TakeFamilySettings(const std::map<std::string, std::string>& rows);

// A family in a library of its own: loads it, asks its ra_family_get for this program's
// interface version and checks the table (Family_Check). nullptr: it can't be used, error says
// why (the caller then plays the game the old way, if there is one). coreDir: the folder of the
// libraries it needs itself (Windows: kept as the DLL folder for the process; external.h
// External_CoreDir)
const RaFamily* FamilyHost_LoadLibrary(const std::filesystem::path& file, const std::filesystem::path& coreDir,
                                       std::string& error, bool global = true);   // (global: family_library.h)
// The family of a console whose family is a library beside the program (install/library_consoles.h). nullptr: error is a
// whole sentence for the player ("<game> can't be played: ...").
const RaFamily* FamilyHost_LoadConsole(const RomConsole& console, const std::string& game, std::string& error);
// Whether this process plays a game of a family from a library (one of the two above worked):
// the Android app's game menu asks (pause state, frame count, stop, reset in place)
bool FamilyHost_LibraryFamily();
// The host services a family that doesn't share the GameCube/Wii runtime needs before it opens
// its game: the crash handler (first, so the family's own fault handler runs before it), the
// sound output (none at all when muted), the compositor (family/compositor.h: window, device,
// shared textures) and the status line every 3 s. false: no pictures can be shown here (logged).
bool FamilyHost_StartServices(const RaFamily* family);
// The game's folder (games\<Name>\ in the hub) for path(), when the game isn't one the
// GameCube/Wii code picks itself (Game_Current is set by its region choice): another console's
// game, whose folder main.cpp knows from its recipe
void FamilyHost_SetGameFolder(const std::filesystem::path& folder);
std::filesystem::path FamilyHost_GameFolder();   // (that folder, else the current game's)
// Backs the game's saves up (save_backup.h) before a library family opens it: call once the game's
// folder is known and before Family_Launch. install: the installed game (RaGameInfo.install_dir);
// library: the family's file (the Xbox 360 kept its saves beside its folder in older versions)
// Their saves are guarded against a session that is cut off as well (save_guard.h: the Xbox and the Xbox 360); hub: the
// hub started this program
void FamilyHost_BackUpSaves(const RaFamily* family, const std::filesystem::path& install,
                            const std::filesystem::path& library, bool hub);
// A mouse or a finger on the game's picture (x, y in the game's 1280x720 picture) for the
// motion service's menu cursor (runtime/motion; player `port` 0 or 1). Does nothing until a
// Kinect game started the motion service. [batch 9 wires the window's mouse / touch to it]
void FamilyHost_MotionPointer(uint32_t port, bool valid, bool touch, bool down, float x, float y);
