// Copyright 2026 Flankrat
// SPDX-License-Identifier: GPL-2.0-or-later
// aot/dll_shim: no logging in a game's library, so assertions check nothing (as DEBUG_ASSERT
// already does in the program).
#pragma once
#include "Logging/Log.h"
#define ASSERT(cond) ((void)0)
#define ASSERT_MSG(t, cond, ...) ((void)0)
#define DEBUG_ASSERT(cond) ((void)0)
#define DEBUG_ASSERT_MSG(t, cond, ...) ((void)0)
