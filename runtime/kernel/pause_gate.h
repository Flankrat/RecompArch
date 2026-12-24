// SPDX-License-Identifier: GPL-3.0-or-later
// Whether the GameCube/Wii game is held (cpu/cpu.cpp Cpu_PauseIfRequested waits while it is).
#pragma once

#include <atomic>

extern std::atomic<bool> g_pauseRequested;   // cpu/cpu.cpp: the player, or the window without the focus, wants a pause

// The program is ending and the game has to finish something first (hw/exi.cpp
// EXI_FinishCardSaves). Separate from g_pauseRequested, which the window's thread may set again
// at any moment. Never taken back.
inline std::atomic<bool> g_pauseLifted{ false };

inline bool Pause_Holds() { return g_pauseRequested && !g_pauseLifted; }
