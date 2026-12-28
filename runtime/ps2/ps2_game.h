/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Written for RecompArch.
 * ps2_game.h: what a PlayStation 2 program's own code library hands to the console family (ps2_family.cpp). The library is built on the
 * player's PC from the player's program (tools/library_cores/core_ps2.py): the pieces of translated code, one per program file. */
#ifndef RECOMPARCH_PS2_GAME_H
#define RECOMPARCH_PS2_GAME_H

#include <stdint.h>

/* Counted up when the translated code and the runtime no longer fit each other. `state_size` is the size of the processor's state as the
 * library was built with it: a library from another version is told apart by it even when nobody counted. */
#define PS2_LIBRARY_ABI 2u
#define PS2_LIBRARY_EXPORT "recomp_ps2_game"

struct MipsPiece;
#ifdef __cplusplus
namespace vu { struct Library; }
typedef const vu::Library* Ps2VuPrograms; /* runtime/ps2/vu_built.h */
#else
typedef const void* Ps2VuPrograms;
#endif
typedef struct Ps2Library
{
    uint32_t abi, state_size, count;
    const struct MipsPiece* const* pieces;
    uint32_t vu_state_size, vu_count;  /* the vector units' programs that were found while playing; as state_size, for a unit */
    const Ps2VuPrograms* vu_programs;
} Ps2Library;
typedef const Ps2Library* (*Ps2GetLibrary)(uint32_t abi);

#endif
