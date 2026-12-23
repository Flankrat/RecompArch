// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_Spinlock.cpp, commit cf79c58637cd.
// Modified for RecompArch: waiting without letting another thread of the core run (OSUninterruptibleSpinLock_Acquire) goes through
// cafe::SpinWait, in both ways of running the cores.
#include "../cafe_base.h"
#include "coreinit_Thread.h"
#include "coreinit_Spinlock.h"
#include "coreinit_Time.h"

namespace coreinit
{
	void __OSBoostThread(OSThread_t* thread)
	{
		__OSLockScheduler();
		thread->stateFlags |= 0x20000;
		thread->context.boostCount += 1;
		__OSUpdateThreadEffectivePriority(thread); // sets thread->effectivePriority to zero since boostCount != 0
		__OSUnlockScheduler();
	}

	void __OSDeboostThread(OSThread_t* thread)
	{
		__OSLockScheduler();
		cemu_assert_debug(thread->context.boostCount != 0);
		thread->context.boostCount -= 1;
		if (thread->context.boostCount == 0)
		{
			thread->stateFlags &= ~0x20000;
			__OSUpdateThreadEffectivePriority(thread);
			// todo - reschedule if lower priority than other threads on current core?
		}
		__OSUnlockScheduler();
	}

	void OSInitSpinLock(OSSpinLock* spinlock)
	{
		spinlock->userData = spinlock;
		spinlock->ownerThread = nullptr;
		spinlock->count = 0;
		spinlock->interruptMask = 1;
	}

	bool OSAcquireSpinLock(OSSpinLock* spinlock)
	{
		OSThread_t* currentThread = OSGetCurrentThread();
		if (spinlock->ownerThread == currentThread)
		{
			spinlock->count += 1;
			return true;
		}
		else
		{
			// loop until lock acquired
			while (!spinlock->ownerThread.atomic_compare_exchange(nullptr, currentThread))
			{
				OSYieldThread();
			}
		}
		__OSBoostThread(currentThread);
		return true;
	}

	bool OSTryAcquireSpinLock(OSSpinLock* spinlock)
	{
		OSThread_t* currentThread = OSGetCurrentThread();
		if (spinlock->ownerThread == currentThread)
		{
			spinlock->count += 1;
			return true;
		}
		// try acquire once
		if (!spinlock->ownerThread.atomic_compare_exchange(nullptr, currentThread))
			return false;
		__OSBoostThread(currentThread);
		return true;
	}

	bool OSTryAcquireSpinLockWithTimeout(OSSpinLock* spinlock, uint64 timeout)
	{
		// used by CoD: Ghosts
		cemu_assert_debug((timeout >> 63) == 0); // negative?

		OSThread_t* currentThread = OSGetCurrentThread();
		if (spinlock->ownerThread == currentThread)
		{
			spinlock->count += 1;
			return true;
		}
		else
		{
			// loop until lock acquired or timeout occurred
			uint64 timeoutValue = OSGetSystemTime() + coreinit::EspressoTime::ConvertNsToTimerTicks(timeout);
			while (!spinlock->ownerThread.atomic_compare_exchange(nullptr, currentThread))
			{
				OSYieldThread();
				if (OSGetSystemTime() >= timeoutValue)
				{
					return false;
				}
			}
		}
		__OSBoostThread(currentThread);
		return true;
	}

	bool OSReleaseSpinLock(OSSpinLock* spinlock)
	{
		OSThread_t* currentThread = OSGetCurrentThread();
		cemu_assert_debug(spinlock->ownerThread == currentThread);
		if (spinlock->count != 0)
		{
			spinlock->count -= 1;
			return true;
		}
		// release spinlock
		while (!spinlock->ownerThread.atomic_compare_exchange(currentThread, nullptr));
		__OSDeboostThread(currentThread);
		return true;
	}

	bool OSUninterruptibleSpinLock_Acquire(OSSpinLock* spinlock)
	{
		// frequently used by VC DS
		OSThread_t* currentThread = OSGetCurrentThread();
		cemu_assert_debug(currentThread != nullptr);
		if (spinlock->ownerThread == currentThread)
		{
			spinlock->count += 1;
			return true;
		}
		else
		{
			// loop until lock acquired
			while (!spinlock->ownerThread.atomic_compare_exchange(nullptr, currentThread))
				cafe::SpinWait();
		}
		__OSBoostThread(currentThread);
		spinlock->interruptMask = OSDisableInterrupts();
		cemu_assert_debug(spinlock->ownerThread == currentThread);
		return true;
	}

	bool OSUninterruptibleSpinLock_TryAcquire(OSSpinLock* spinlock)
	{
		OSThread_t* currentThread = OSGetCurrentThread();
		if (spinlock->ownerThread == currentThread)
		{
			spinlock->count += 1;
			return true;
		}
		// try acquire once
		if (!spinlock->ownerThread.atomic_compare_exchange(nullptr, currentThread))
			return false;
		__OSBoostThread(currentThread);
		spinlock->interruptMask = OSDisableInterrupts();
		return true;
	}

	bool OSUninterruptibleSpinLock_TryAcquireWithTimeout(OSSpinLock* spinlock, uint64 timeout)
	{
		cemu_assert_debug((timeout >> 63) == 0); // negative?

		OSThread_t* currentThread = OSGetCurrentThread();
		if (spinlock->ownerThread == currentThread)
		{
			spinlock->count += 1;
			return true;
		}
		else
		{
			// loop until lock acquired or timeout occurred
			uint64 timeoutValue = OSGetSystemTime() + coreinit::EspressoTime::ConvertNsToTimerTicks(timeout);
			while (!spinlock->ownerThread.atomic_compare_exchange(nullptr, currentThread))
			{
				OSYieldThread();
				if (OSGetSystemTime() >= timeoutValue)
				{
					return false;
				}
			}
		}
		__OSBoostThread(currentThread);
		spinlock->interruptMask = OSDisableInterrupts();
		return true;
	}

	bool OSUninterruptibleSpinLock_Release(OSSpinLock* spinlock)
	{
		OSThread_t* currentThread = OSGetCurrentThread();
		cemu_assert_debug(spinlock->ownerThread == currentThread);
		if (spinlock->count != 0)
		{
			spinlock->count -= 1;
			return true;
		}
		// release spinlock
		OSRestoreInterrupts(spinlock->interruptMask);
		spinlock->interruptMask = 1;
		while (!spinlock->ownerThread.atomic_compare_exchange(currentThread, nullptr));
		__OSDeboostThread(currentThread);
		return true;
	}

	void InitializeSpinlock()
	{
		cafeExportRegister("coreinit", OSInitSpinLock, LogType::Placeholder);
		cafeExportRegister("coreinit", OSAcquireSpinLock, LogType::Placeholder);
		cafeExportRegister("coreinit", OSTryAcquireSpinLock, LogType::Placeholder);
		cafeExportRegister("coreinit", OSTryAcquireSpinLockWithTimeout, LogType::Placeholder);
		cafeExportRegister("coreinit", OSReleaseSpinLock, LogType::Placeholder);

		cafeExportRegister("coreinit", OSUninterruptibleSpinLock_Acquire, LogType::Placeholder);
		cafeExportRegister("coreinit", OSUninterruptibleSpinLock_TryAcquire, LogType::Placeholder);
		cafeExportRegister("coreinit", OSUninterruptibleSpinLock_TryAcquireWithTimeout, LogType::Placeholder);
		cafeExportRegister("coreinit", OSUninterruptibleSpinLock_Release, LogType::Placeholder);
	}
}
