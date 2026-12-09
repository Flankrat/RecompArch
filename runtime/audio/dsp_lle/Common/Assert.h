// SPDX-License-Identifier: GPL-2.0-or-later
// RecompArch: Dolphin's assertion macros (Common/Assert.h) for its DSP code: a failed one is
// logged once per place, and the emulation goes on (as Dolphin's release builds do after the
// user dismisses the message).
#pragma once
#include "Logging/Log.h"

#define ASSERT(cond)                                                                                \
    do                                                                                              \
    {                                                                                               \
        static bool logged_ = false;                                                                \
        if (!(cond) && !logged_)                                                                    \
        {                                                                                           \
            logged_ = true;                                                                         \
            LOG_WARN("DSP LLE: assertion failed: {} ({}:{})", #cond, __FILE__, __LINE__);           \
        }                                                                                           \
    } while (0)
#define ASSERT_MSG(t, cond, ...) ASSERT(cond)
#define DEBUG_ASSERT(cond) ((void)0)
#define DEBUG_ASSERT_MSG(t, cond, ...) ((void)0)
