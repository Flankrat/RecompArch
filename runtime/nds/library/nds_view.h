// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// nds_view.h: melonDS's objects as a DS game's own library sees them (nds_code.h with NDS_GAME_LIBRARY). Such a
// library is built on the player's PC from tools/nds_recomp.py's C++ without melonDS and without any C or C++
// library, so it can't learn from melonDS's headers where the fields it reads and writes lie. Each target's
// view says that for the program of that target (tools/nds_test/view_test.cpp writes it, and the test fails
// while it is out of date); the program refuses a library whose view isn't its own (nds_game_library.h).
#if defined(_WIN32) && defined(__x86_64__)
#include "nds_view_windows.h"
#elif defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
#include "nds_view_linux.h"
#else
#error "no view of melonDS's objects for this target yet: run recomparch_nds_test --write-view there"
#endif
