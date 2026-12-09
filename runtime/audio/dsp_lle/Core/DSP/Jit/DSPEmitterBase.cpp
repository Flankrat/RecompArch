// Copyright 2018 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// RecompArch: Dolphin's DSP JIT (Jit/x64) isn't part of this port, only its interpreter, so
// no emitter is made and DSPCore::RunCycles always interprets (as Dolphin's "DSP LLE
// Interpreter" setting). The rest of this file is Dolphin's.

#include "Core/DSP/Jit/DSPEmitterBase.h"

namespace DSP::JIT
{
DSPEmitter::~DSPEmitter() = default;

std::unique_ptr<DSPEmitter> CreateDSPEmitter([[maybe_unused]] DSPCore& dsp)
{
  return nullptr;
}
}  // namespace DSP::JIT
