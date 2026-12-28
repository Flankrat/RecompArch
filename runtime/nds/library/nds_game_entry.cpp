// SPDX-License-Identifier: GPL-3.0-or-later
// nds_game_entry.cpp: built into a DS game's library only (nds_game_library.h), beside tools/nds_recomp.py's C++
// (whose module is nds_game_code), with NDS_GAME_LIBRARY defined for every file of it.
#ifndef NDS_GAME_LIBRARY
#error "only for a game's library: define NDS_GAME_LIBRARY"
#endif
#include "nds/nds_code.h"
#include "nds/library/nds_game_abi.h"

#ifdef _WIN32
#define NDS_EXPORT __declspec(dllexport)
#else
#define NDS_EXPORT __attribute__((visibility("default")))
#endif

const nds_host::Calls* nds_host::calls = nullptr;
extern const NdsCodeModule nds_game_code;

extern "C" NDS_EXPORT const NdsCodeModule* recomp_nds_game(uint32_t abi, uint64_t layout, const nds_host::Calls* calls)
{
    if (abi != kNdsGameLibraryAbi || layout != nds_code::Layout() || !calls) return nullptr;
    nds_host::calls = calls;
    return &nds_game_code;
}
