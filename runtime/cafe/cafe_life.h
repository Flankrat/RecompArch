// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A Wii U program's life as the console's system runs it: who it is, being told to leave, starting again.
#include "cafe_loader.h"

namespace cafe
{
void InitializeLife(const GameSetup& setup);
// Tells the game to leave the way the HOME menu does: it is asked to give up the screen, then to end.
// From any thread of the PC.
void AskToLeave();
}

namespace coreinit
{
uint32 OSGetUPID();
uint32 __OSGetProcessSDKVersion();
void OSReleaseForeground();
}
namespace proc_ui
{
void Initialize();
void ReleaseMemory();
}
