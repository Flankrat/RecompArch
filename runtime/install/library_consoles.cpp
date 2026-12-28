// SPDX-License-Identifier: GPL-3.0-or-later
// The consoles whose family is a library beside the program (library_consoles.h).
#include "library_consoles.h"

#include <cstring>

// Written by cmake/library_consoles.cmake: includes each built console's row and names it in RECOMP_LIBRARY_CONSOLES
#include "library_consoles_made.inc"

namespace
{
const LibraryConsole* const kBuilt[] = { RECOMP_LIBRARY_CONSOLES nullptr };
}

const LibraryConsole* LibraryConsole_At(size_t i) { return i < sizeof(kBuilt) / sizeof(kBuilt[0]) ? kBuilt[i] : nullptr; }

const LibraryConsole* LibraryConsole_Find(const char* console)
{
    for (size_t i = 0; const LibraryConsole* c = LibraryConsole_At(i); i++)
        if (console && !std::strcmp(c->rom.console, console)) return c;
    return nullptr;
}
