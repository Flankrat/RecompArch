// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_Spinlock.h, commit cf79c58637cd.
// Modified for RecompArch: includes only.
#pragma once
#include "../cafe_base.h"

namespace coreinit
{
	struct OSSpinLock
	{
		/* +0x00 */ MEMPTR<struct OSThread_t> ownerThread;
		/* +0x04 */ MEMPTR<void> userData;
		/* +0x08 */ uint32be count;
		/* +0x0C */ uint32be interruptMask;
	};

	static_assert(sizeof(OSSpinLock) == 0x10);

	void InitializeSpinlock();

	void OSInitSpinLock(OSSpinLock* spinlock);

	bool OSAcquireSpinLock(OSSpinLock* spinlock);
	bool OSTryAcquireSpinLock(OSSpinLock* spinlock);
	bool OSTryAcquireSpinLockWithTimeout(OSSpinLock* spinlock, uint64 timeout);
	bool OSReleaseSpinLock(OSSpinLock* spinlock);

	bool OSUninterruptibleSpinLock_Acquire(OSSpinLock* spinlock);
	bool OSUninterruptibleSpinLock_TryAcquire(OSSpinLock* spinlock);
	bool OSUninterruptibleSpinLock_TryAcquireWithTimeout(OSSpinLock* spinlock, uint64 timeout);
	bool OSUninterruptibleSpinLock_Release(OSSpinLock* spinlock);
}
