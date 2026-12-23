// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The console's graphics processor beside the game's threads: it works through the game's commands on a
// thread of the PC (cemu/Cafe/HW/Latte), at the PC's own pace. What the game notices of it, it notices at
// moments of guest time: TellGame for work that is done, and the television's picture changes, which
// are the scheduler's own events.
#include "cafe_base.h"

namespace cafe
{
void InitializeGraphicsLibraries(const std::string& cacheFolder);  // gx2 and tcl: their functions and data, before the game's imports are bound
void ReleaseGraphicsLibraries();
void StartGraphics();                // GX2Init, on a guest thread: comes back once it is ready
void EndGraphics();                  // after RunThreads
bool GraphicsRunning();
// From the graphics thread: `what` runs as an event does (cafe_threads.h), as soon as guest time allows.
void TellGame(void (*what)(void*), void* argument = nullptr);
uint64 TicksFromGraphics();          // OSGetSystemTime for the graphics thread
}
