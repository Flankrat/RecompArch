// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_Scheduler.h, commit cf79c58637cd.
// Modified for RecompArch: includes only; the functions are cafe_threads.cpp's.
#pragma once
#include "../cafe_base.h"

void __OSLockScheduler(void* obj = nullptr);
bool __OSHasSchedulerLock();
bool __OSTryLockScheduler(void* obj = nullptr);
void __OSUnlockScheduler(void* obj = nullptr);

namespace coreinit
{
	uint32 OSIsInterruptEnabled();
	uint32 OSDisableInterrupts();
	uint32 OSRestoreInterrupts(uint32 interruptMask);
	uint32 OSEnableInterrupts();

	void InitializeSchedulerLock();
}
