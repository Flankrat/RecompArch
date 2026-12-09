// SPDX-License-Identifier: GPL-2.0-or-later
// RecompArch: Dolphin's save-state writer (Common/ChunkFile.h PointerWrap), which its DSP code's
// DoState functions take. We have no save states of the DSP, so this one does nothing; it only
// lets those functions compile unchanged.
#pragma once
#include <cstddef>
#include "Assert.h"   // (Dolphin's ChunkFile.h brings the assertion macros: DSPCore.cpp relies on it)

class PointerWrap
{
public:
    template <class T> void Do(T&) {}
    template <class T> void DoArray(T&) {}
    template <class T> void DoArray(T*, size_t) {}
    template <class T> void DoPOD(T&) {}
    bool IsReadMode() const { return false; }
};
