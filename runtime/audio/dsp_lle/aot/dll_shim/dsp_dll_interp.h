// Copyright 2026 Flankrat
// SPDX-License-Identifier: GPL-3.0-or-later
// aot/dll_shim: what the DSP code recompiled into a game's library includes first
// (tools/dsp_recomp.py --freestanding). The interpreter's instruction handlers
// (Interpreter/DSPIntInline.h, Dolphin's code) are built here against this folder's SDSP and
// DSPCore (Core/DSP/DSPCore.h: the program's DSP state through an Aot::View). Their classes are
// renamed (AotInterpreter, AotSDSP, AotDSPCore), so they never clash with the program's own where
// both are linked together (the toolbox's differential test).
#pragma once
#define Interpreter AotInterpreter
#define SDSP AotSDSP
#define DSPCore AotDSPCore
// Every handler and helper is inlined into the recompiled instruction that uses it, whatever the
// compiler's size heuristics say (AOT_ALWAYS_INLINE: the handlers' "inline", Interpreter/*.inl),
// and the write-back log is applied without a loop (DSPIntHelpers.inl ApplyWriteBackLog). Only
// then can the compiler see that nothing else reaches the interpreter object, the DSPCore and
// the SDSP of a run (no call gets their address), split them into their fields and keep the DSP
// registers in host registers: one out-of-line OpWriteRegister, or the log's variable index,
// kept all three in memory, reached through two pointers at every register access.
// (the keyword itself is redefined around the include, so every "inline" in Dolphin's handler
// files and the helpers they include means always_inline here, without changing those files;
// this header is only ever built by clang, for a game's library, which includes nothing from
// the C++ library: tools/build_game_dll.py -ffreestanding -nostdlibinc)
#define AOT_ALWAYS_INLINE 1
// The status register's result bits are only worked out where they are used, and the product is kept as one
// number after a multiplication (this folder's SDSP; DSPIntHelpers.inl UpdateSR64 and the others)
#define AOT_NOTED_RESULTS 1
#define inline inline __attribute__((always_inline))
#include "Core/DSP/Interpreter/DSPIntInline.h"
#undef inline

namespace DSP::Interpreter
{
// (the program's are in DSPInterpreter.cpp, which isn't built here)
inline Interpreter::Interpreter(DSPCore& dsp) : m_dsp_core{dsp} {}
inline Interpreter::~Interpreter() = default;
}  // namespace DSP::Interpreter
