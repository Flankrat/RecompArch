// SPDX-License-Identifier: GPL-2.0-or-later
// RecompArch: the DSP interpreter's instruction handlers and their helpers as inline definitions
// (Dolphin's code, unchanged except marked inline: the .inl files), for every file that uses them:
// the interpreter itself, its tables (which take their addresses) and the DSP code recompiled
// ahead of time (aot/, tools/dsp_recomp.py), where the compiler can inline them into each
// instruction with its operands known. Include it once per file, after DSPInterpreter.h.
#pragma once
#include "Core/DSP/Interpreter/DSPInterpreter.h"

#include "Core/DSP/Interpreter/DSPIntHelpers.inl"
#include "Core/DSP/Interpreter/DSPIntArithmetic.inl"
#include "Core/DSP/Interpreter/DSPIntBranch.inl"
#include "Core/DSP/Interpreter/DSPIntExtOps.inl"
#include "Core/DSP/Interpreter/DSPIntLoadStore.inl"
#include "Core/DSP/Interpreter/DSPIntMisc.inl"
#include "Core/DSP/Interpreter/DSPIntMultiplier.inl"
