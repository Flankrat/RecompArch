// SPDX-License-Identifier: GPL-3.0-or-later
// The AX library and the mixer above it (Cemu's snd_core and snd_user, MPL-2.0, in runtime/cafe/cemu) joined to RecompArch: its functions are named at the
// start, and its 3 ms frames are asked for by an event of the scheduler, in guest time (cafe_sound.h).
#include "cafe_sound.h"

#include <utility>

#include "cafe_base.h"
#include "Cafe/HW/Espresso/Const.h"
#include "Cafe/OS/libs/snd_core/ax.h"
#include "Cafe/OS/libs/snd_user/snd_user.h"

// Cemu's microphone library (mic) takes its samples once per AX frame (snd_core/ax_mix.cpp). The microphone is off in
// RecompArch's plan (WIIU-DESIGN.md), so there is nothing to take yet.
void mic_updateOnAXFrame() {}

namespace cafe
{
namespace
{
constexpr uint64 kFrame = Espresso::CORE_CLOCK * 3 / 1000;     // one AX frame: 3 ms of the console's time
bool s_ticking = false;                                       // (under the scheduler lock)
bool s_loaded = false;                                        // InitializeSoundLibraries ran (the game's file could be loaded)

// Every 3 ms: one frame if the last one is done (snd_core::AXOut_update), then the next tick; none once the game
// has called AXQuit (a later AXInit starts them again)
void Tick(void*)
{
    if (!snd_core::isInitialized())
    {
        s_ticking = false;
        return;
    }
    snd_core::AXOut_update();
    AddEvent(Cycles() + kFrame, Tick, nullptr);
}
}

void InitializeSoundLibraries()
{
    s_loaded = true;
    InitializeSoundEffects();
    snd_core::AXOut_init();      // (counts from 0 again: after another game in this process the first frame would never be asked for)
    for (COSModule* library : { snd_core::GetModuleSndCore1(), snd_core::GetModuleSndCore2(), snd_user::GetModuleSndUser1(), snd_user::GetModuleSndUser2() })
    {
        library->RPLMapped();
        library->rpl_entry(0, coreinit::RplEntryReason::Loaded);
    }
}

void StartSound()
{
    __OSLockScheduler();
    if (!s_ticking)
    {
        s_ticking = true;
        AddEvent(Cycles() + kFrame, Tick, nullptr);
    }
    __OSUnlockScheduler();
}

void ReleaseSoundLibraries()
{
    s_ticking = false;
    if (!std::exchange(s_loaded, false)) return;
    for (COSModule* library : { snd_user::GetModuleSndUser2(), snd_user::GetModuleSndUser1(), snd_core::GetModuleSndCore2(), snd_core::GetModuleSndCore1() })
    {
        library->rpl_entry(0, coreinit::RplEntryReason::Unloaded);
        library->RPLUnmapped();
    }
}
}
