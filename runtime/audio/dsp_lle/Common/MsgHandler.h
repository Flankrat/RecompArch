// SPDX-License-Identifier: GPL-2.0-or-later
// RecompArch: Dolphin's message boxes (Common/MsgHandler.h) for its DSP code. There is nobody
// to ask in the middle of a game: a question is logged and answered "no" (go on), a panic is
// logged.
#pragma once
#include "Logging/Log.h"

#define AskYesNoFmtT(...) (LOG_WARN("DSP LLE: {}", __VA_ARGS__), false)
#define PanicAlertFmt(...) LOG_WARN("DSP LLE: " __VA_ARGS__)
#define PanicAlertFmtT(...) LOG_WARN("DSP LLE: " __VA_ARGS__)
