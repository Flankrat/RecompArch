// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What tools/vita/recompile.py says about a game, as C++ (code/game.cpp): where its programs lie, where they start,
// and which system function each number is that its code asks for.
#include <cstddef>
#include <cstdint>

struct VitaSegment { uint32_t address, size; const char* file; bool writable; };    // file: in memory/, may be shorter than size
struct VitaImport { uint32_t number, nid; const char* library; const char* name; }; // name: "" if nobody has one for it
struct VitaGame
{
    const VitaSegment* segments; size_t segmentCount;
    const uint32_t* starts; size_t startCount;      // the libraries' starts, the main program's last
    const VitaImport* imports; size_t importCount;  // numbers from imports[0].number on, without gaps
};
