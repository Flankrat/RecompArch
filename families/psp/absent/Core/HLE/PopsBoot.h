// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: stands in for a part of PPSSPP that is not used here (tools/psp/ppsspp_cuts.py): only
// the names the rest of PPSSPP mentions, and nothing behind them.
#pragma once
#include "Common/CommonTypes.h"
class PointerWrap;
inline bool PopsBootActive() { return false; }
inline void __PopsBootShutdown() {}
inline void __PopsBootDoState(PointerWrap &) {}
inline void __PopsBootSetVersionKeyFunc(u32) {}
inline void Register_PopsBootCalls() {}
