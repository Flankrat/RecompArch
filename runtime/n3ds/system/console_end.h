// SPDX-License-Identifier: GPL-3.0-or-later
// What becomes of a program's unfinished saves when the console ends (Azahar's core/recomparch/saving.h, EndSaves)
#pragma once

#include "core/core.h"

namespace n3ds
{
// Whether a save that the program has only begun is thrown away, so that the old one stays: when the player stopped the
// program, and when it crashed. A program that ends by itself has its files as it left them
inline bool OldSavesStay(bool stopping, Core::System::ResultStatus status)
{
    return stopping || (status != Core::System::ResultStatus::Success && status != Core::System::ResultStatus::ShutdownRequested);
}
}   // namespace n3ds
