// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_Synchronization.cpp, commit cf79c58637cd.
// Modified for RecompArch: the fast mutexes and fast condition variables use the scheduler lock like the rest instead of a second
// lock of their own, so that a waiter can't miss its wake-up between the two; magic numbers big-endian; a thread that others keep
// from a fast mutex for too long goes first (s_hogged).
#include "../cafe_base.h"
#include "coreinit_Thread.h"
#include "coreinit_Alarm.h"
#include "coreinit_Time.h"

namespace coreinit
{
	/************* OSEvent ************/

	void OSInitEvent(OSEvent* event, OSEvent::EVENT_STATE initialState, OSEvent::EVENT_MODE mode)
	{
		event->magic = 'eVnT';
		cemu_assert_debug(event->magic == 0x65566e54);
		event->userData = nullptr;
		event->ukn08 = 0;
		event->state = initialState;
		event->mode = mode;
		OSInitThreadQueueEx(&event->threadQueue, event);
	}

	void OSInitEventEx(OSEvent* event, OSEvent::EVENT_STATE initialState, OSEvent::EVENT_MODE mode, void* userData)
	{
		OSInitEvent(event, initialState, mode);
		event->userData = userData;
	}

	void OSResetEvent(OSEvent* event)
	{
		__OSLockScheduler();
		if (event->state == OSEvent::EVENT_STATE::STATE_SIGNALED)
			event->state = OSEvent::EVENT_STATE::STATE_NOT_SIGNALED;
		__OSUnlockScheduler();
	}

	void OSWaitEventInternal(OSEvent* event)
	{
		if (event->state == OSEvent::EVENT_STATE::STATE_SIGNALED)
		{
			if (event->mode == OSEvent::EVENT_MODE::MODE_AUTO)
				event->state = OSEvent::EVENT_STATE::STATE_NOT_SIGNALED;
		}
		else
		{
			// enter wait queue
			event->threadQueue.queueAndWait(OSGetCurrentThread());
		}
	}

	void OSWaitEvent(OSEvent* event)
	{
		__OSLockScheduler();
		OSWaitEventInternal(event);
		__OSUnlockScheduler();
	}

	struct WaitEventWithTimeoutData
	{
		OSThread_t* thread;
		OSThreadQueue* threadQueue;
		bool hasTimeout;
	};

	void _OSWaitEventWithTimeoutHandler(uint64 currentTick, void* context)
	{
		cemu_assert_debug(__OSHasSchedulerLock());
		WaitEventWithTimeoutData* data = (WaitEventWithTimeoutData*)context;
		if (data->thread->state == OSThread_t::THREAD_STATE::STATE_WAITING)
		{
			data->hasTimeout = true;
			data->threadQueue->cancelWait(data->thread);
		}
	}

	bool OSWaitEventWithTimeout(OSEvent* event, uint64 timeout)
	{
		__OSLockScheduler();
		if (event->state == OSEvent::EVENT_STATE::STATE_SIGNALED)
		{
			if (event->mode == OSEvent::EVENT_MODE::MODE_AUTO)
				event->state = OSEvent::EVENT_STATE::STATE_NOT_SIGNALED;
		}
		else
		{
			if (timeout == 0)
			{
				// fail immediately
				__OSUnlockScheduler();
				return false;
			}
			// wait and set timeout

			// workaround for a bad implementation in some Unity games (like Qube Directors Cut, see FEventWiiU::Wait)
			// where the the return value of OSWaitEventWithTimeout is ignored and instead the game measures the elapsed time to determine if a timeout occurred
			if (timeout < 0x00FFFFFFFFFFFFFFULL)
				timeout = timeout * 98ULL / 100ULL; // 98% (we want the function to return slightly before the actual timeout)

			WaitEventWithTimeoutData data;
			data.thread = OSGetCurrentThread();
			data.threadQueue = &event->threadQueue;
			data.hasTimeout = false;
			auto hostAlarm = coreinit::OSHostAlarmCreate(OSGetTime() + coreinit::EspressoTime::ConvertNsToTimerTicks(timeout), 0, _OSWaitEventWithTimeoutHandler, &data);
			event->threadQueue.queueAndWait(OSGetCurrentThread());
			coreinit::OSHostAlarmDestroy(hostAlarm);
			if (data.hasTimeout)
			{
				__OSUnlockScheduler();
				return false;
			}
		}
		__OSUnlockScheduler();
		return true;
	}

	void OSSignalEventInternal(OSEvent* event)
	{
		cemu_assert_debug(__OSHasSchedulerLock());
		if (event->state == OSEvent::EVENT_STATE::STATE_SIGNALED)
		{
			return;
		}
		if (event->mode == OSEvent::EVENT_MODE::MODE_AUTO)
		{
			// in auto mode wake up one thread or if there is none then set signaled
			if (event->threadQueue.isEmpty())
				event->state = OSEvent::EVENT_STATE::STATE_SIGNALED;
			else
				event->threadQueue.wakeupSingleThreadWaitQueue(true);
		}
		else
		{
			// in manual mode wake up all threads and set to signaled
			event->state = OSEvent::EVENT_STATE::STATE_SIGNALED;
			event->threadQueue.wakeupEntireWaitQueue(true);
		}
	}

	void OSSignalEvent(OSEvent* event)
	{
		__OSLockScheduler();
		OSSignalEventInternal(event);
		__OSUnlockScheduler();
	}

	void OSSignalEventAllInternal(OSEvent* event)
	{
		if (event->state == OSEvent::EVENT_STATE::STATE_SIGNALED)
		{
			return;
		}
		if (event->mode == OSEvent::EVENT_MODE::MODE_AUTO)
		{
			// in auto mode wake up one thread or if there is none then set signaled
			if (event->threadQueue.isEmpty())
				event->state = OSEvent::EVENT_STATE::STATE_SIGNALED;
			else
				event->threadQueue.wakeupEntireWaitQueue(true);
		}
		else
		{
			// in manual mode wake up all threads and set to signaled
			event->state = OSEvent::EVENT_STATE::STATE_SIGNALED;
			event->threadQueue.wakeupEntireWaitQueue(true);
		}
	}

	void OSSignalEventAll(OSEvent* event)
	{
		__OSLockScheduler();
		OSSignalEventAllInternal(event);
		__OSUnlockScheduler();
	}

	/************* OSRendezvous ************/

	CafeStaticVar<OSEvent> g_rendezvousEvent{coreinit::g_coreinitStaticData};

	void OSInitRendezvous(OSRendezvous* rendezvous)
	{
		__OSLockScheduler();
		rendezvous->userData = rendezvous;
		for (sint32 i = 0; i < PPC_CORE_COUNT; i++)
			rendezvous->coreHit[i] = 0;
		__OSUnlockScheduler();
	}

	bool OSWaitRendezvous(OSRendezvous* rendezvous, uint32 coreMask)
	{
		__OSLockScheduler();
		rendezvous->coreHit[OSGetCoreId()] = 1;
		OSSignalEventAllInternal(g_rendezvousEvent.GetPtr());
		while (true)
		{
			bool metAll = true;
			for(sint32 i=0; i<PPC_CORE_COUNT; i++)
			{
				if( (coreMask & (1<<i)) == 0 )
					continue; // core not required by core mask
				if (rendezvous->coreHit[i] == 0)
				{
					metAll = false;
					break;
				}
			}
			if (metAll)
				break;
			OSWaitEventInternal(g_rendezvousEvent.GetPtr());
		}
		__OSUnlockScheduler();
		return true;
	}

	/************* OSMutex ************/

	void OSInitMutexEx(OSMutex* mutex, void* userData)
	{
		mutex->magic = 'mUtX';
		mutex->userData = userData;
		mutex->ukn08 = 0;
		mutex->owner = nullptr;
		mutex->lockCount = 0;
		OSInitThreadQueueEx(&mutex->threadQueue, mutex);
	}

	void OSInitMutex(OSMutex* mutex)
	{
		OSInitMutexEx(mutex, nullptr);
	}

	void OSLockMutexInternal(OSMutex* mutex)
	{
		OSThread_t* currentThread = OSGetCurrentThread();
		int_fast32_t failedAttempts = 0;
		while (true)
		{
			if (mutex->owner == nullptr)
			{
				// acquire lock
				mutex->owner = currentThread;
				cemu_assert_debug(mutex->lockCount == 0);
				mutex->lockCount = 1;
				// cemu_assert_debug(mutex->next == nullptr && mutex->prev == nullptr); -> not zero initialized
				currentThread->mutexQueue.addMutex(mutex);
				break;
			}
			else if (mutex->owner == currentThread)
			{
				mutex->lockCount = mutex->lockCount + 1;
				break;
			}
			else
			{
				if (failedAttempts >= 0x800)
					cemuLog_log(LogType::Force, "Detected long-term contested OSLockMutex");
				currentThread->waitingForMutex = mutex;
				mutex->threadQueue.queueAndWait(currentThread);
				currentThread->waitingForMutex = nullptr;
				failedAttempts++;
			}
		}
	}

	void OSLockMutex(OSMutex* mutex)
	{
		__OSLockScheduler();
		OSTestThreadCancelInternal();
		const bool atOnce = mutex->owner == nullptr || mutex->owner == OSGetCurrentThread();
		OSLockMutexInternal(mutex);
		if (atOnce)
			cafe::AskedNothing(); // (a loop that takes a mutex, finds nothing to do and gives it back only waits)
		__OSUnlockScheduler();
	}

	bool OSTryLockMutex(OSMutex* mutex)
	{
		OSThread_t* currentThread = OSGetCurrentThread();
		__OSLockScheduler();
		OSTestThreadCancelInternal();
		if (mutex->owner == nullptr)
		{
			// acquire lock
			mutex->owner = currentThread;
			cemu_assert_debug(mutex->lockCount == 0);
			mutex->lockCount = 1;
			// cemu_assert_debug(mutex->next == nullptr && mutex->prev == nullptr); -> not zero initialized
			currentThread->mutexQueue.addMutex(mutex);
			// currentThread->cancelState = currentThread->cancelState | 0x10000;
		}
		else if (mutex->owner == currentThread)
		{
			mutex->lockCount = mutex->lockCount + 1;
		}
		else
		{
			__OSUnlockScheduler();
			return false;
		}
		__OSUnlockScheduler();
		return true;
	}

	void OSUnlockMutexInternal(OSMutex* mutex)
	{
		OSThread_t* currentThread = OSGetCurrentThread();
		if (mutex->lockCount == 0)
		{
			cemuLog_log(LogType::APIErrors, "OSUnlockMutex called on a mutex which is not locked");
			return;
		}
		if (mutex->owner != currentThread)
		{
			cemuLog_log(LogType::APIErrors, "OSUnlockMutex called by a different thread than the one owning it (owner=0x{:08x} currentThread=0x{:08x})", mutex->owner.GetMPTR(), MEMPTR<void>(currentThread).GetMPTR());
			return;
		}
		mutex->lockCount = mutex->lockCount - 1;
		if (mutex->lockCount == 0)
		{
			currentThread->mutexQueue.removeMutex(mutex);
			mutex->owner = nullptr;
			if (!mutex->threadQueue.isEmpty())
				mutex->threadQueue.wakeupSingleThreadWaitQueue(true, true);
		}
		// currentThread->cancelState = currentThread->cancelState & ~0x10000;
	}

	void OSUnlockMutex(OSMutex* mutex)
	{
		__OSLockScheduler();
		if (mutex->threadQueue.isEmpty())
			cafe::AskedNothing();
		OSUnlockMutexInternal(mutex);
		__OSUnlockScheduler();
	}

	/************* OSCond ************/

	void OSInitCond(OSCond* cond)
	{
		cond->magic = 0x634e6456;
		cond->userData = nullptr;
		cond->ukn08 = 0;
		OSInitThreadQueueEx(&cond->threadQueue, cond);
	}

	void OSInitCondEx(OSCond* cond, void* userData)
	{
		OSInitCond(cond);
		cond->userData = userData;
	}

	void OSSignalCond(OSCond* cond)
	{
		OSWakeupThread(&cond->threadQueue);
	}

	void OSWaitCond(OSCond* cond, OSMutex* mutex)
	{
		// seen in Bayonetta 2
		// releases the mutex while waiting for the condition to be signaled
		__OSLockScheduler();
		OSThread_t* currentThread = OSGetCurrentThread();
		cemu_assert_debug(mutex->owner == currentThread);
		sint32 prevLockCount = mutex->lockCount;
		// unlock mutex
		mutex->lockCount = 0;
		currentThread->mutexQueue.removeMutex(mutex);
		mutex->owner = nullptr;
		if (!mutex->threadQueue.isEmpty())
			mutex->threadQueue.wakeupEntireWaitQueue(false);
		// wait on condition
		cond->threadQueue.queueAndWait(currentThread);
		// reacquire mutex
		OSLockMutexInternal(mutex);
		mutex->lockCount = prevLockCount;
		__OSUnlockScheduler();
	}

	/************* OSSemaphore ************/

	void OSInitSemaphoreEx(OSSemaphore* semaphore, sint32 initialCount, void* userData)
	{
		__OSLockScheduler();
		semaphore->magic = 0x73506852;
		semaphore->userData = userData;
		semaphore->ukn08 = 0;
		semaphore->count = initialCount;
		OSInitThreadQueueEx(&semaphore->threadQueue, semaphore);
		__OSUnlockScheduler();
	}

	void OSInitSemaphore(OSSemaphore* semaphore, sint32 initialCount)
	{
		OSInitSemaphoreEx(semaphore, initialCount, nullptr);
	}

	sint32 OSWaitSemaphoreInternal(OSSemaphore* semaphore)
	{
		cemu_assert_debug(__OSHasSchedulerLock());
		while (true)
		{
			sint32 prevCount = semaphore->count;
			if (prevCount > 0)
			{
				semaphore->count = prevCount - 1;
				return prevCount;
			}
			semaphore->threadQueue.queueAndWait(OSGetCurrentThread());
		}
	}

	sint32 OSWaitSemaphore(OSSemaphore* semaphore)
	{
		__OSLockScheduler();
		sint32 r = OSWaitSemaphoreInternal(semaphore);
		__OSUnlockScheduler();
		return r;
	}

	sint32 OSTryWaitSemaphore(OSSemaphore* semaphore)
	{
		__OSLockScheduler();
		sint32 prevCount = semaphore->count;
		if (prevCount > 0)
		{
			semaphore->count = prevCount - 1;
		}
		__OSUnlockScheduler();
		return prevCount;
	}

	sint32 OSSignalSemaphoreInternal(OSSemaphore* semaphore, bool reschedule)
	{
		cemu_assert_debug(__OSHasSchedulerLock());
		sint32 prevCount = semaphore->count;
		semaphore->count = prevCount + 1;
		semaphore->threadQueue.wakeupEntireWaitQueue(reschedule);
		return prevCount;
	}

	sint32 OSSignalSemaphore(OSSemaphore* semaphore)
	{
		__OSLockScheduler();
		sint32 r = OSSignalSemaphoreInternal(semaphore, true);
		__OSUnlockScheduler();
		return r;
	}

	sint32 OSGetSemaphoreCount(OSSemaphore* semaphore)
	{
		// seen in Assassin's Creed 4
		__OSLockScheduler();
		sint32 currentCount = semaphore->count;
		__OSUnlockScheduler();
		return currentCount;
	}

	/************* OSFastMutex ************/

	static void ForgetHogged(OSFastMutex* fastMutex);

	void OSFastMutex_Init(OSFastMutex* fastMutex, void* userData)
	{
		__OSLockScheduler();
		ForgetHogged(fastMutex);	// (of another one that lay there)
		__OSUnlockScheduler();
		fastMutex->magic = 0x664d7458;
		fastMutex->userData = userData;
		fastMutex->owner = nullptr;
		fastMutex->lockCount = 0;
		fastMutex->contendedState = 0;
		fastMutex->threadQueueSmall.head = nullptr;
		fastMutex->threadQueueSmall.tail = nullptr;
		fastMutex->ownedLink.next = nullptr;
		fastMutex->ownedLink.prev = nullptr;
		fastMutex->contendedLink.next = nullptr;
		fastMutex->contendedLink.prev = nullptr;
	}

	void _OSFastMutex_AcquireContention(OSFastMutex* fastMutex)
	{
		__OSLockScheduler(fastMutex);
	}

	void _OSFastMutex_ReleaseContention(OSFastMutex* fastMutex)
	{
		__OSUnlockScheduler(fastMutex);
	}

	// Giving back a mutex only wakes a waiter: by the time it runs, another thread may have the mutex again. Mario Kart 8 depends
	// on its threads' timing here: the thread that draws holds one all the time but for its wait for the next picture of the
	// screen, and leaves that wait out when the graphics chip was late. On a PC that is too slow for it, always: the thread that
	// loads never got the mutex, and the loading screen stayed for ever.
	// So a thread that woke up in vain several times, for about three pictures long, is noted here. When the mutex is free again, a
	// thread that asks for it anew (OSFastMutex_Lock) lets the noted one go first: it sleeps for moments until that one has had the
	// mutex. After a few milliseconds, of all who ask together, the note is forgotten. Nothing else changes: the mutex is free
	// meanwhile, whoever woke up or tries (OSFastMutex_TryLock) gets it as ever, and a noted thread that can't run (suspended,
	// ended) holds nobody up.
	struct Hogged
	{
		OSFastMutex* mutex;
		OSThread_t* starved;	// the one that waits for so long; null: none now
		bool isKept;			// from when it is given back until somebody has it
		uint64 waitedFor;		// how long others have let it go first since it was noted, all of them together
		uint64 helped;			// when a starved one last got it; 0: never yet
	};
	static std::vector<Hogged> s_hogged;	// (scheduler lock)
	static constexpr uint32 kInVain = 3;
	static constexpr uint64 kPassedOverFor = Espresso::CORE_CLOCK / 20;
	static constexpr uint64 kLetsGoFirstFor = Espresso::CORE_CLOCK / 200;
	static constexpr uint64 kStillHogged = Espresso::CORE_CLOCK;	// (so long after that, the first wake-up in vain is enough)
	static constexpr uint32 kMoment = Espresso::TIMER_CLOCK / 50000;

	static uint64 CyclesSince(uint64 then)
	{
		const uint64 now = cafe::Cycles();
		return now > then ? now - then : 0;		// (another core's clock may be a little behind)
	}
	static Hogged* FindHogged(OSFastMutex* fastMutex)
	{
		for (Hogged& one : s_hogged)
			if (one.mutex == fastMutex)
				return &one;
		return nullptr;
	}
	static void ForgetHogged(OSFastMutex* fastMutex)
	{
		std::erase_if(s_hogged, [&](const Hogged& one) { return one.mutex == fastMutex; });
	}
	static bool WantsAndMayRun(const OSThread_t* thread, const OSFastMutex* fastMutex)
	{
		if (thread->waitingForFastMutex != fastMutex || thread->suspendCounter != 0)
			return false;
		if (thread->state == OSThread_t::THREAD_STATE::STATE_WAITING)
			return thread->currentWaitQueue == &fastMutex->threadQueueSmall;	// (one begun anew may wait elsewhere)
		// (one that has ended or was begun anew waits for no mutex)
		cemu_assert_debug(thread->state == OSThread_t::THREAD_STATE::STATE_READY || thread->state == OSThread_t::THREAD_STATE::STATE_RUNNING);
		return true;
	}
	// Whether it is noted now
	static bool NoteStarved(OSFastMutex* fastMutex, OSThread_t* thread)
	{
		std::erase_if(s_hogged, [](const Hogged& one) { return !one.starved && CyclesSince(one.helped) >= kStillHogged; });
		Hogged* one = FindHogged(fastMutex);
		if (!one)
			one = &s_hogged.emplace_back(Hogged{fastMutex, nullptr, false, 0, 0});
		// (one at a time: the one of higher priority)
		if (one->starved && one->starved->effectivePriority <= thread->effectivePriority && WantsAndMayRun(one->starved, fastMutex))
			return false;
		one->starved = thread;
		one->isKept = false;
		one->waitedFor = 0;
		return true;
	}
	// The mutex has a new owner
	static void TookFastMutex(OSFastMutex* fastMutex, OSThread_t* thread)
	{
		Hogged* const one = FindHogged(fastMutex);
		if (!one)
			return;
		one->isKept = false;
		if (one->starved != thread)
			return;
		one->starved = nullptr;
		one->helped = cafe::Cycles();
	}
	// The mutex is free, and a waiter was woken if there is one
	static void KeepForStarved(OSFastMutex* fastMutex)
	{
		Hogged* const one = FindHogged(fastMutex);
		if (!one || !one->starved || !WantsAndMayRun(one->starved, fastMutex))
			return;
		// (woken too if another one was first in the queue: that one has a higher priority, and still comes first where both can run)
		if (one->starved->state == OSThread_t::THREAD_STATE::STATE_WAITING)
			fastMutex->threadQueueSmall.cancelWait(one->starved);
		one->isKept = true;
	}
	static void LetStarvedGoFirst(OSFastMutex* fastMutex, OSThread_t* currentThread)
	{
		const uint64 since = cafe::Cycles();
		while (const Hogged* const one = FindHogged(fastMutex))
		{
			if (!one->isKept || one->starved == currentThread || !fastMutex->owner.IsNull() || !OSIsInterruptEnabled())
				return;
			if (!WantsAndMayRun(one->starved, fastMutex) || std::max(one->waitedFor, CyclesSince(since)) >= kLetsGoFirstFor)
			{
				ForgetHogged(fastMutex);	// (it starts over, so that a thread that can't come costs the others little)
				return;
			}
			const uint64 before = cafe::Cycles();
			_OSFastMutex_ReleaseContention(fastMutex);
			OSSleepTicks(kMoment);
			_OSFastMutex_AcquireContention(fastMutex);
			// (added up in the note: a third thread may take the mutex and give it back all the while, and one that asks may ask again)
			if (Hogged* const now = FindHogged(fastMutex))
				now->waitedFor += CyclesSince(before);
		}
	}

	void OSFastMutex_LockInternal(OSFastMutex* fastMutex)
	{
		cemu_assert_debug(!__OSHasSchedulerLock());
		OSThread_t* currentThread = OSGetCurrentThread();
		uint32 inVain = 0;
		uint64 since = 0;
		bool isNoted = false;
		_OSFastMutex_AcquireContention(fastMutex);
		if (!s_hogged.empty())
			LetStarvedGoFirst(fastMutex, currentThread);
		while (true)
		{
			if (fastMutex->owner.atomic_compare_exchange(nullptr, currentThread))//(fastMutex->owner == nullptr)
			{
				// acquire lock
				cemu_assert_debug(fastMutex->owner == currentThread);
				cemu_assert_debug(fastMutex->lockCount == 0);
				fastMutex->lockCount = 1;
				TookFastMutex(fastMutex, currentThread);

				// todo - add to thread owned fast mutex queue
				break;
			}
			else if (fastMutex->owner == currentThread)
			{
				fastMutex->lockCount = fastMutex->lockCount + 1;
				break;
			}
			else
			{
				const Hogged* const one = FindHogged(fastMutex);
				if (!inVain || (isNoted && !(one && one->starved == currentThread)))
				{
					inVain = 0;
					since = cafe::Cycles();
					isNoted = false;
				}
				else if (!isNoted && ((one && one->helped && CyclesSince(one->helped) < kStillHogged) || (inVain >= kInVain && CyclesSince(since) >= kPassedOverFor)))
					isNoted = NoteStarved(fastMutex, currentThread);
				inVain++;
				currentThread->waitingForFastMutex = fastMutex;
				fastMutex->threadQueueSmall.queueAndWait(currentThread);
				currentThread->waitingForFastMutex = nullptr;
				continue;
			}
		}
		_OSFastMutex_ReleaseContention(fastMutex);
	}

	void OSFastMutex_Lock(OSFastMutex* fastMutex)
	{
		OSFastMutex_LockInternal(fastMutex);
	}

	bool OSFastMutex_TryLock(OSFastMutex* fastMutex)
	{
		OSThread_t* currentThread = OSGetCurrentThread();
		_OSFastMutex_AcquireContention(fastMutex);
		if (fastMutex->owner.atomic_compare_exchange(nullptr, currentThread))
		{
			// acquire lock
			cemu_assert_debug(fastMutex->owner == currentThread);
			cemu_assert_debug(fastMutex->lockCount == 0);
			fastMutex->lockCount = 1;
			TookFastMutex(fastMutex, currentThread);

			// todo - add to thread owned fast mutex queue
		}
		else if (fastMutex->owner == currentThread)
		{
			fastMutex->lockCount = fastMutex->lockCount + 1;
		}
		else
		{
			_OSFastMutex_ReleaseContention(fastMutex);
			return false;
		}
		_OSFastMutex_ReleaseContention(fastMutex);
		return true;
	}

	void OSFastMutex_UnlockInternal(OSFastMutex* fastMutex)
	{
		cemu_assert_debug(!__OSHasSchedulerLock());
		OSThread_t* currentThread = OSGetCurrentThread();
		_OSFastMutex_AcquireContention(fastMutex);
		if (fastMutex->owner != currentThread)
		{
			// seen in Paper Mario Color Splash
			//cemuLog_log(LogType::Force, "OSFastMutex_Unlock() called on mutex which is not owned by current thread");
			_OSFastMutex_ReleaseContention(fastMutex);
			return;
		}
		cemu_assert_debug(fastMutex->lockCount > 0);
		fastMutex->lockCount = fastMutex->lockCount - 1;
		if (fastMutex->lockCount == 0)
		{
			// set owner to null
			if (!fastMutex->owner.atomic_compare_exchange(currentThread, nullptr))
			{
				cemu_assert_debug(false); // should never happen
			}
			if (!fastMutex->threadQueueSmall.isEmpty())
				fastMutex->threadQueueSmall.wakeupSingleThreadWaitQueue(false);
			KeepForStarved(fastMutex);
		}
		_OSFastMutex_ReleaseContention(fastMutex);
	}

	void OSFastMutex_Unlock(OSFastMutex* fastMutex)
	{
		OSFastMutex_UnlockInternal(fastMutex);
	}

	/************* OSFastCond ************/

	void OSFastCond_Init(OSFastCond* fastCond, void* userData)
	{
		fastCond->magic = 0x664e6456;
		fastCond->userData = userData;
		fastCond->ukn08 = 0;
		OSInitThreadQueueEx(&fastCond->threadQueue, fastCond);
	}

	void OSFastCond_Wait(OSFastCond* fastCond, OSFastMutex* fastMutex)
	{
		// releases the mutex while waiting for the condition to be signaled
		__OSLockScheduler();
		cemu_assert_debug(fastMutex->owner == OSGetCurrentThread());
		sint32 prevLockCount = fastMutex->lockCount;
		// unlock mutex
		fastMutex->lockCount = 0;
		fastMutex->owner = nullptr;
		if (!fastMutex->threadQueueSmall.isEmpty())
			fastMutex->threadQueueSmall.wakeupEntireWaitQueue(false);
		// wait on condition
		fastCond->threadQueue.queueAndWait(OSGetCurrentThread());
		// reacquire mutex
		__OSUnlockScheduler();
		OSFastMutex_LockInternal(fastMutex);
		fastMutex->lockCount = prevLockCount;
	}

	void OSFastCond_Signal(OSFastCond* fastCond)
	{
		OSWakeupThread(&fastCond->threadQueue);
	}

	/************* init ************/

	void InitializeConcurrency()
	{
		OSInitEvent(g_rendezvousEvent.GetPtr(), OSEvent::EVENT_STATE::STATE_NOT_SIGNALED, OSEvent::EVENT_MODE::MODE_AUTO);

		// OSEvent
		cafeExportRegister("coreinit", OSInitEvent, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSInitEventEx, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSResetEvent, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSWaitEvent, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSWaitEventWithTimeout, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSSignalEvent, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSSignalEventAll, LogType::CoreinitThreadSync);

		// OSRendezvous
		cafeExportRegister("coreinit", OSInitRendezvous, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSWaitRendezvous, LogType::CoreinitThreadSync);

		// OSMutex
		cafeExportRegister("coreinit", OSInitMutex, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSInitMutexEx, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSLockMutex, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSTryLockMutex, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSUnlockMutex, LogType::CoreinitThreadSync);

		// OSCond
		cafeExportRegister("coreinit", OSInitCond, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSInitCondEx, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSSignalCond, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSWaitCond, LogType::CoreinitThreadSync);

		// OSSemaphore
		cafeExportRegister("coreinit", OSInitSemaphore, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSInitSemaphoreEx, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSWaitSemaphore, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSTryWaitSemaphore, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSSignalSemaphore, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSGetSemaphoreCount, LogType::CoreinitThreadSync);

		// OSFastMutex
		cafeExportRegister("coreinit", OSFastMutex_Init, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSFastMutex_Lock, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSFastMutex_TryLock, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSFastMutex_Unlock, LogType::CoreinitThreadSync);

		// OSFastCond
		cafeExportRegister("coreinit", OSFastCond_Init, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSFastCond_Wait, LogType::CoreinitThreadSync);
		cafeExportRegister("coreinit", OSFastCond_Signal, LogType::CoreinitThreadSync);
	}

};
