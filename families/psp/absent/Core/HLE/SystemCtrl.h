// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: stands in for a part of PPSSPP that is not used here (tools/psp/ppsspp_cuts.py): only
// the names the rest of PPSSPP mentions, and nothing behind them.
#pragma once
#include "Common/CommonTypes.h"
class PointerWrap;
inline void __SystemCtrlInit() {}
inline void __SystemCtrlDoState(PointerWrap &) {}
inline void Register_SystemCtrlForKernel() {}
inline void Register_SystemCtrlForUser() {}
inline void Register_SystemCtrlGuestCalls() {}
inline void Register_SysclibForUser() {}
inline void Register_ArkCtrl() {}
inline void Register_SystemCtrlHardware() {}
inline const char *__SystemCtrlHardwareLibrary(const char *, u32) { return nullptr; }
inline u32 sceKernelGetGameInfo() { return 0; }
