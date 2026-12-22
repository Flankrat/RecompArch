// SPDX-License-Identifier: GPL-3.0-or-later
// Part of every thread's stack kept back, so that running out of stack ends in a crash report and not
// in a program that is simply gone.
//
// Windows delivers a fault by writing it onto the stack of the thread that caused it and calling the
// crash handler there. Without room it can do neither: the process ends at once, nothing is logged.
// Two ways to get there:
//  * calls nested too deep: Windows reports that one with whatever is left of the stack, by default
//    under 16 KiB, which the handlers in a game's process can use up themselves;
//  * a function whose frame is bigger than the guard area at the end of the used stack, compiled
//    without the calls that touch it page by page (cpu/game_dll_stack_probe.h): its first write lands
//    beyond the guard, in memory never made real, with the stack pointer already down there.
// SetThreadStackGuarantee answers both. The guard area gets the size asked for: that much is left for
// the handler after an overflow, and a frame up to that size hits the guard, where the stack grows as
// it should, so the second kind no longer faults at all. The cost is memory promised, not used.
//
// It counts per stack, and has to be asked for on it:
//  * every thread, whoever starts it (a console family's library, a driver): stack_reserve.cpp, when
//    Windows announces the new thread;
//  * every fiber (GameCube/Wii game threads): fiber.cpp, as its first act.
#pragma once
#include <cstddef>

constexpr size_t kThreadStackReserve = 256 * 1024;   // an ordinary thread's (at most 1/8 of its stack)
constexpr size_t kGameStackReserve = 1024 * 1024;    // a game thread's (256 MiB stacks; the biggest
                                                     // recompiled frame met so far: 111 KiB)

// Keeps this many bytes back on the stack in use now, at most 1/8 of it; never less than was kept
// before. False when Windows refused.
bool StackReserve_Set(size_t bytes);
