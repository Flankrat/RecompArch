// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// C++ hooks for code mods: a mod's hooks/*.cpp files are compiled into the game's program
// when it is built with the mod (tools/build_generated.py --mod <folder>), and run when the
// game calls the function they hook.
//
//   #include "recomp_hooks.h"
//
//   // runs before the game's function at 802A4D58 (or a name from the game's
//   // game_addrs.txt, or a symbol name the build knows)
//   RECOMP_HOOK_BEFORE(0x802A4D58, count_frames)
//   {
//       st32(base, 0x80002F00, ld32(base, 0x80002F00) + 1);
//   }
//
//   // runs after it returned (ctx.r[3] holds its return value)
//   RECOMP_HOOK_AFTER(GetCoins, more_coins) { ctx.r[3] *= 2; }
//
//   // runs instead of it; RECOMP_CALL_ORIGINAL runs the game's own function
//   RECOMP_HOOK_REPLACE(0x80012345, my_version)
//   {
//       if (ctx.r[3] == 0) return;           // skip the game's code in this case
//       RECOMP_CALL_ORIGINAL(my_version);
//   }
//
// A hook gets the guest CPU state (ctx: r[0..31], f[0..31], lr, ctr, cr) and guest memory
// (base: use ld8/ld16/ld32 and st8/st16/st32 from ppc_context.h, which take guest
// addresses and handle the byte order). Arguments come in r3-r10 (f1-f8 for floats), a
// return value goes out in r3 (f1). Hook names must be unique C identifiers (they are
// extern "C"). The address must be the start of a function in main.dol; the build reports
// hooks it couldn't place. Several mods may hook one function before/after; for REPLACE
// the first mod in load order wins.
#include "ppc_context.h"

#define RECOMP_HOOK_BEFORE(where, name) extern "C" void name(PPCContext& ctx, uint8_t* base)
#define RECOMP_HOOK_AFTER(where, name) extern "C" void name(PPCContext& ctx, uint8_t* base)
#define RECOMP_HOOK_REPLACE(where, name)                                   \
    extern "C" void name##_original(PPCContext& ctx, uint8_t* base);      \
    extern "C" void name(PPCContext& ctx, uint8_t* base)
// inside a REPLACE hook: the game's own function (with the same ctx)
#define RECOMP_CALL_ORIGINAL(name) name##_original(ctx, base)
