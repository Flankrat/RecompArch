// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: stands in for a part of PPSSPP that is not used here (tools/psp/ppsspp_cuts.py): only
// the names the rest of PPSSPP mentions, and nothing behind them.
#pragma once
class PointerWrap;
inline void __VideocodecInit() {}
inline void __VideocodecShutdown() {}
inline void __VideocodecDoState(PointerWrap &) {}
inline void Register_sceVideocodec() {}
// How long the main processor waits for a job of the second one: as long as the job takes (PPSSPP keeps a queue here)
inline int MEScheduleJob(int us) { return us; }
