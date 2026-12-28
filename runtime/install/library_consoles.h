// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Consoles whose family is a library beside the program (recomparch_<console>.dll, librecomparch_<console>.so): one row each,
// in a header of the console's own that defines
//     inline const LibraryConsole kLibraryConsole_<console> = { ... };
// Everything the hub knows of such a console comes from its row: rom_games.cpp (its files), consoles.cpp (its name),
// family_settings.cpp (its settings), the settings and controller pages. cmake/library_consoles.cmake says which consoles there
// are; a console whose library isn't built has no row in the program.
//
// The installer and the tests compile the rows too, so a console's header includes nothing but this file, family/family.h, its
// settings rows and standard headers.
#include "family/family.h"
#include "install/player_key.h"
#include "install/rom_games.h"

#include <cstddef>
#include <cstdint>

struct LibraryConsole
{
    RomConsole rom;                         // with RomConsole::library
    const char* files;                      // the game files it installs from, for the player: "ELF"
    const char* noSystemFiles = "";         // "None needed: ...": why the player has to bring no system file
    const RaSetting* settings = nullptr;    // the same array as its family's table has
    uint32_t settingCount = 0;
    bool needsKey = false;                  // some of its games are encrypted: its key file is offered (locked_games.h opens them)
    PlayerKey key = PlayerKey::Wii;
    const char* covers = "";
    // Whether rom.instead knows its files by their first bytes alone, whatever they are called. Not for a mark that other
    // consoles' files have too (every CD image begins with the same twelve bytes)
    bool insteadAnywhere = false;
    // Endings its games are also handed round with but can't be taken from (".cdi .gdi"), and what the player is told
    // about such a file, once nothing else could open it (Rom_Instead): a sentence without its full stop. "": none
    const char* otherFiles = "";
    const char* otherFilesSay = "";
};

// This program's library consoles, hidden ones (RomConsole::unfinished) too; nullptr past the last one
const LibraryConsole* LibraryConsole_At(size_t i);
// The one with this GameInfo::console; nullptr: none
const LibraryConsole* LibraryConsole_Find(const char* console);
