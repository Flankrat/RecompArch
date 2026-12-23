// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// nds_game_library.h: a DS game's code compiled ahead of time (tools/nds_recomp.py) as a library of its own,
// built on the player's PC like any game's code, and loaded by the DS family when the game starts.
//
// Such a library holds the generated C++ and runtime/nds/library/nds_game_entry.cpp, nothing else: no C or
// C++ library, and none of melonDS's code or headers. The functions of the console it calls are the short
// list in nds_code.h (NDS_HOST_CALLS): the program hands over a table of them when it loads the library.
// The console's objects (registers, times) it reads and writes directly, at the places library/nds_view.h
// gives for the program's target; the layout number below changes when any of them would lie elsewhere,
// and a library of another layout is refused.
#include "library/nds_game_abi.h"

#include <cstdint>
#include <memory>
#include <string>

// Where the fields the compiled code reads lie in melonDS's objects (nds_code.h); the same on both sides
uint64_t NdsGameLibrary_Layout();

class NdsGameLibrary
{
public:
    // path: UTF-8. nullptr and a reason when it can't be loaded or isn't for this program
    static std::unique_ptr<NdsGameLibrary> Load(const std::string& path, std::string& error);
    ~NdsGameLibrary();
    const NdsCodeModule* Module() const { return m_module; }

private:
    NdsGameLibrary() = default;
    void* m_handle = nullptr;
    const NdsCodeModule* m_module = nullptr;
};
