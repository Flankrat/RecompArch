// Copyright 2026 Flankrat
// SPDX-License-Identifier: GPL-2.0-or-later
// aot/dll_shim: no logging in a game's library (the program's DSP interpreter logs the same
// cases when it runs them).
#pragma once
#define ERROR_LOG_FMT(t, ...) ((void)0)
#define WARN_LOG_FMT(t, ...) ((void)0)
#define NOTICE_LOG_FMT(t, ...) ((void)0)
#define INFO_LOG_FMT(t, ...) ((void)0)
#define DEBUG_LOG_FMT(t, ...) ((void)0)
