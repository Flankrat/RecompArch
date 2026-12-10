// SPDX-License-Identifier: GPL-2.0-or-later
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
#include "Core/DSP/Interpreter/DSPIntInline.h"

namespace DSP::Interpreter
{
// (the program's are in DSPInterpreter.cpp, which isn't built here)
inline Interpreter::Interpreter(DSPCore& dsp) : m_dsp_core{dsp} {}
inline Interpreter::~Interpreter() = default;
}  // namespace DSP::Interpreter
