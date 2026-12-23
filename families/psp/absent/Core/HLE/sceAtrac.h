// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: stands in for a part of PPSSPP that is not used here (tools/psp/ppsspp_cuts.py): only
// the names the rest of PPSSPP mentions, and nothing behind them.
#pragma once
#include "Common/CommonTypes.h"
class PointerWrap;
inline void Register_sceAtrac3plus() {}
inline void __AtracInit() {}
inline void __AtracDoState(PointerWrap &) {}
inline void __AtracShutdown() {}
inline void __AtracNotifyLoadModule(int, u32, u32, int) {}
inline void __AtracNotifyUnloadModule() {}
// ATRAC3 voices of the sound library (sceSas) stay silent
inline u32 AtracSasAddStreamData(int, u32, u32) { return 0; }
inline void AtracSasDecodeData(int, u8 *, int *samples, int *finish) { *samples = 0; *finish = 1; }
inline int AtracSasBindContextAndGetID(u32) { return -1; }
