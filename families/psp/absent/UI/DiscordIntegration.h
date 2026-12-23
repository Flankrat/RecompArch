// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: stands in for a part of PPSSPP that is not used here (tools/psp/ppsspp_cuts.py): only
// the names the rest of PPSSPP mentions, and nothing behind them.
#pragma once
#include <string>
struct Discord { void SetPresenceGame(const std::string &) {} void ClearPresence() {} void SetPresenceMenu() {} };
inline Discord g_Discord;
