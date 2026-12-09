// SPDX-License-Identifier: GPL-2.0-or-later
// RecompArch: Dolphin's log macros (Common/Logging/Log.h) for its DSP code, onto our log.
// The first argument (DSPLLE, DSPHLE...) is Dolphin's log category: not used here. Errors
// and warnings go to our log as warnings, notices as info; Dolphin's info/debug lines (the
// halt bit, every DMA...) are too frequent for a log that is always on, so they are dropped.
#pragma once
#include "../../../../log.h"

#define ERROR_LOG_FMT(t, ...) LOG_WARN("DSP LLE: " __VA_ARGS__)
#define WARN_LOG_FMT(t, ...) LOG_WARN("DSP LLE: " __VA_ARGS__)
#define NOTICE_LOG_FMT(t, ...) LOG_INFO("DSP LLE: " __VA_ARGS__)
#define INFO_LOG_FMT(t, ...) ((void)0)
#define DEBUG_LOG_FMT(t, ...) ((void)0)
