// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: stands in for a part of PPSSPP that is not used here (tools/psp/ppsspp_cuts.py): only
// the names the rest of PPSSPP mentions, and nothing behind them.
#pragma once
inline void __HttpInit() {}
inline void __HttpShutdown() {}
inline void Register_sceHttp() {}
#include "Core/HLE/ErrorCodes.h"
#define SCE_HTTP_ERROR_PARSE_HTTP_NOT_FOUND SCE_KERNEL_ERROR_ERROR
