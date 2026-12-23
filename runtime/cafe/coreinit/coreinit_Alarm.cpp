// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_Alarm.cpp, commit cf79c58637cd.
// Modified for RecompArch: a host alarm is an event of cafe_threads.cpp at a point in guest time; active alarms are kept in the
// order of their addresses and the one due first goes first, so that a run can be repeated exactly.
#include "../cafe_base.h"
#include "../common/PPCCallback.h"
#include "coreinit_Thread.h"
#include "coreinit_Time.h"
#include "coreinit_Alarm.h"

// #define ALARM_LOGGING

namespace coreinit
{
	CafeStaticVar<OSEvent> g_alarmEvent{coreinit::g_coreinitStaticData};

	CafeStaticVar<OSThread_t> g_alarmThread{coreinit::g_coreinitStaticData};
	CafeStaticVar<uint8, 1024 * 128> _g_alarmThreadStack{coreinit::g_coreinitStaticData};
	CafeStaticVar<char, 32> _g_alarmThreadName{coreinit::g_coreinitStaticData};

	class OSHostAlarm
	{
	public:
		OSHostAlarm(uint64 nextFire, uint64 period, void(*callbackFunc)(uint64 currentTick, void* context), void* context) : m_nextFire(nextFire), m_period(period), m_callbackFunc(callbackFunc), m_context(context)
		{
			m_event = cafe::AddEvent(cafe::TicksToCycles(nextFire), Fire, this);
		}

		~OSHostAlarm()
		{
			if (m_event)
				cafe::RemoveEvent(m_event);
		}

	private:
		static void Fire(void* self)
		{
			OSHostAlarm* alarm = (OSHostAlarm*)self;
			const uint64 tick = alarm->m_nextFire;
			// if periodic alarm then requeue
			if (alarm->m_period > 0)
			{
				alarm->m_nextFire += alarm->m_period;
				alarm->m_event = cafe::AddEvent(cafe::TicksToCycles(alarm->m_nextFire), Fire, alarm);
			}
			else
				alarm->m_event = 0;
			alarm->m_callbackFunc(tick, alarm->m_context); // (may delete the alarm)
		}

		uint64 m_nextFire;
		uint64 m_period; // if zero then repeat is disabled
		void (*m_callbackFunc)(uint64 currentTick, void* context);
		void* m_context;
		cafe::EventId m_event;
	};

	OSHostAlarm* OSHostAlarmCreate(uint64 nextFire, uint64 period, void(*callbackFunc)(uint64 currentTick, void* context), void* context)
	{
		OSHostAlarm* hostAlarm = new OSHostAlarm(nextFire, period, callbackFunc, context);
		return hostAlarm;
	}

	void OSHostAlarmDestroy(OSHostAlarm* hostAlarm)
	{
		delete hostAlarm;
	}

	/* alarm API */

	void OSInitAlarmQueue(OSAlarmQueue* queue)
	{
		queue->magic = (uint32)'aLmQ';
		queue->name = nullptr;
		queue->ukn08 = 0;
		OSInitThreadQueueEx(&queue->threadQueue, queue);
		queue->head = nullptr;
		queue->tail = nullptr;
	}

	void OSInitAlarmQueueEx(OSAlarmQueue* queue, const char* name)
	{
		OSInitAlarmQueue(queue);
		queue->name = name;
	}

	void OSCreateAlarm(OSAlarm_t* alarm)
	{
		memset(alarm, 0, sizeof(OSAlarm_t));
		alarm->setMagic();
	}

	void OSCreateAlarmEx(OSAlarm_t* alarm, const char* alarmName)
	{
		memset(alarm, 0, sizeof(OSAlarm_t));
		alarm->setMagic();
		alarm->name = alarmName;
	}

	std::map<OSAlarm_t*, OSHostAlarm*> g_activeAlarms;

	// fired alarms wait in their alarm queue until they are taken out of it
	static bool __OSIsAlarmInQueue(OSAlarm_t* alarm)
	{
		OSAlarmQueue* queue = alarm->alarmQueue.GetPtr();
		return queue && (queue->head.GetPtr() == alarm || alarm->prev);
	}

	static void __OSAppendAlarmToQueue(OSAlarm_t* alarm)
	{
		OSAlarmQueue* queue = alarm->alarmQueue.GetPtr();
		alarm->prev = queue->tail;
		alarm->next = nullptr;
		if (queue->tail)
			queue->tail->next = alarm;
		else
			queue->head = alarm;
		queue->tail = alarm;
		queue->threadQueue.wakeupEntireWaitQueue(false);
	}

	static void __OSRemoveAlarmFromQueue(OSAlarm_t* alarm)
	{
		OSAlarmQueue* queue = alarm->alarmQueue.GetPtr();
		if (alarm->next)
			alarm->next->prev = alarm->prev;
		else
			queue->tail = alarm->prev;
		if (alarm->prev)
			alarm->prev->next = alarm->next;
		else
			queue->head = alarm->next;
		alarm->prev = nullptr;
		alarm->next = nullptr;
	}

	bool OSCancelAlarm(OSAlarm_t* alarm)
	{
		__OSLockScheduler();
		bool alarmWasActive = false;
		auto itr = g_activeAlarms.find(alarm);
		if (itr != g_activeAlarms.end())
		{
			OSHostAlarmDestroy(itr->second);
			g_activeAlarms.erase(itr);
			alarmWasActive = true;
		}
		else if (__OSIsAlarmInQueue(alarm))
		{
			__OSRemoveAlarmFromQueue(alarm);
			alarmWasActive = true;
		}

		__OSUnlockScheduler();
		return alarmWasActive;
	}

	void OSCancelAlarms(uint32 group)
	{
		if (group == 0 || group == 0xFFFFFFFF)
			return;
		__OSLockScheduler();
		for (auto itr = g_activeAlarms.begin(); itr != g_activeAlarms.end();)
		{
			if (itr->first->group == group)
			{
				OSHostAlarmDestroy(itr->second);
				itr = g_activeAlarms.erase(itr);
			}
			else
				++itr;
		}
		__OSUnlockScheduler();
	}

	void OSSetAlarmTag(OSAlarm_t* alarm, uint32 group)
	{
		if (group == 0xFFFFFFFF)
			return;
		__OSLockScheduler();
		alarm->group = group;
		__OSUnlockScheduler();
	}

	void __OSHostAlarmTriggered(uint64 currentTick, void* context)
	{
#ifdef ALARM_LOGGING
		cemuLog_log(LogType::Force, "[Alarm] Alarm ready and alarm thread signalled. Current tick: {}", currentTick);
#endif
		OSSignalEventInternal(g_alarmEvent.GetPtr());
	}

	void __OSInitiateAlarm(OSAlarm_t* alarm, uint64 startTime, uint64 period, MPTR handlerFunc, bool isPeriodic, OSAlarmQueue* alarmQueue)
	{
		cemu_assert_debug(__OSHasSchedulerLock());

		// alarms which fired and still wait in their alarm queue cannot be set
		if (__OSIsAlarmInQueue(alarm))
			return;

		uint64 nextTime = startTime;

#ifdef ALARM_LOGGING
		double periodInMS = (double)period * 1000.0 / (double)EspressoTime::GetTimerClock();
		cemuLog_log(LogType::Force, "[Alarm] Start alarm 0x{:08x}. Func 0x{:08x}. Period: {}ms", MEMPTR(alarm).GetMPTR(), handlerFunc, periodInMS);
#endif

		if (isPeriodic)
		{
			if ((sint64)period <= 0)
			{
				cemuLog_log(LogType::APIErrors, "OSSetPeriodicAlarm(): Period must be positive, alarm is not set");
				return;
			}

			uint64 currentTime = OSGetTime();
			if (startTime < currentTime)
			{
				uint64 ticksSinceStart = currentTime - startTime;
				uint64 numPeriods = ticksSinceStart / period;
				nextTime = startTime + (numPeriods + 1ull) * period;
			}

			alarm->startTime = _swapEndianU64(startTime);
			alarm->nextTime = _swapEndianU64(nextTime);
			alarm->period = _swapEndianU64(period);
			alarm->handler = _swapEndianU32(handlerFunc);
		}
		else
		{
			alarm->nextTime = _swapEndianU64(startTime);
			alarm->period = 0;
			alarm->handler = _swapEndianU32(handlerFunc);
		}
		alarm->alarmQueue = alarmQueue;

		auto existingAlarmItr = g_activeAlarms.find(alarm);
		if (existingAlarmItr != g_activeAlarms.end())
		{
			// delete existing alarm
			cemuLog_logDebug(LogType::Force, "__OSInitiateAlarm() called on alarm which was already active");
			OSHostAlarmDestroy(existingAlarmItr->second);
			g_activeAlarms.erase(existingAlarmItr);
		}

		g_activeAlarms[alarm] = OSHostAlarmCreate(nextTime, period, __OSHostAlarmTriggered, nullptr);
	}

	bool OSSetAlarm(OSAlarm_t* alarm, uint64 delayInTicks, MPTR handlerFunc)
	{
		if ((sint64)delayInTicks <= 0)
		{
			cemuLog_log(LogType::APIErrors, "OSSetAlarm(): Delay must be positive, alarm is not set");
			return true;
		}
		__OSLockScheduler();
		__OSInitiateAlarm(alarm, OSGetTime() + delayInTicks, 0, handlerFunc, false, nullptr);
		__OSUnlockScheduler();
		return true;
	}

	bool OSSetPeriodicAlarm(OSAlarm_t* alarm, uint64 nextFire, uint64 period, MPTR handlerFunc)
	{
		__OSLockScheduler();
		__OSInitiateAlarm(alarm, nextFire, period, handlerFunc, true, nullptr);
		__OSUnlockScheduler();
		return true;
	}

	bool OSSetAlarmEx(OSAlarm_t* alarm, uint64 delayInTicks, MPTR handlerFunc, OSAlarmQueue* alarmQueue)
	{
		if ((sint64)delayInTicks <= 0)
		{
			cemuLog_log(LogType::APIErrors, "OSSetAlarmEx(): Delay must be positive, alarm is not set");
			return true;
		}
		__OSLockScheduler();
		__OSInitiateAlarm(alarm, OSGetTime() + delayInTicks, 0, handlerFunc, false, alarmQueue);
		__OSUnlockScheduler();
		return true;
	}

	bool OSSetPeriodicAlarmEx(OSAlarm_t* alarm, uint64 nextFire, uint64 period, MPTR handlerFunc, OSAlarmQueue* alarmQueue)
	{
		__OSLockScheduler();
		__OSInitiateAlarm(alarm, nextFire, period, handlerFunc, true, alarmQueue);
		__OSUnlockScheduler();
		return true;
	}

	bool OSGetAlarmFromQueue(OSAlarmQueue* queue, MEMPTR<OSAlarm_t>* alarmOut, MEMPTR<void>* contextOut, bool noWait)
	{
		__OSLockScheduler();
		while (!queue->head)
		{
			if (noWait)
			{
				*alarmOut = nullptr;
				*contextOut = nullptr;
				__OSUnlockScheduler();
				return false;
			}
			queue->threadQueue.queueAndWait(OSGetCurrentThread());
		}
		OSAlarm_t* alarm = queue->head.GetPtr();
		__OSRemoveAlarmFromQueue(alarm);
		// periodic alarms are only set again once they are taken out of their alarm queue
		if (alarm->period != 0)
			__OSInitiateAlarm(alarm, _swapEndianU64(alarm->startTime), _swapEndianU64(alarm->period), _swapEndianU32(alarm->handler), true, queue);
		*alarmOut = alarm;
		*contextOut = alarm->context;
		__OSUnlockScheduler();
		return true;
	}

	void OSSetAlarmUserData(OSAlarm_t* alarm, uint32 userData)
	{
		alarm->userData = userData;
	}

	uint32 OSGetAlarmUserData(OSAlarm_t* alarm)
	{
		return alarm->userData;
	}

	void _OSAlarmThread(PPCContext& __restrict, uint8_t* __restrict)
	{
		while( true )
		{
			OSWaitEvent(g_alarmEvent.GetPtr());
			uint64 currentTick = OSGetTime();
			while (true)
			{
				// get alarm to fire
				OSAlarm_t* alarm = nullptr;
				__OSLockScheduler();
				auto due = g_activeAlarms.end();
				for (auto itr = g_activeAlarms.begin(); itr != g_activeAlarms.end(); ++itr)
				{
					const uint64 time = _swapEndianU64(itr->first->nextTime);
					if (currentTick >= time && (due == g_activeAlarms.end() || time < _swapEndianU64(due->first->nextTime)))
						due = itr;
				}
				if (due != g_activeAlarms.end())
				{
					alarm = due->first;
					if (alarm->alarmQueue || alarm->period == 0)
					{
						// end alarm
						OSHostAlarmDestroy(due->second);
						g_activeAlarms.erase(due);
					}
					else
					{
						alarm->nextTime = _swapEndianU64(_swapEndianU64(alarm->nextTime) + _swapEndianU64(alarm->period));
					}
				}
				if (alarm && alarm->alarmQueue)
				{
					alarm->context = &g_alarmThread.GetPtr()->context;
					__OSAppendAlarmToQueue(alarm);
					__OSUnlockScheduler();
					continue;
				}
				__OSUnlockScheduler();
				if (!alarm)
					break;
				// do callback for alarm
#ifdef ALARM_LOGGING
				double periodInMS = (double)_swapEndianU64(alarm->period) * 1000.0 / (double)EspressoTime::GetTimerClock();
				cemuLog_log(LogType::Force, "[Alarm] Callback 0x{:08x} for alarm 0x{:08x}. Current tick: {}. Period: {}ms", _swapEndianU32(alarm->handler), MEMPTR(alarm).GetMPTR(), currentTick, periodInMS);
#endif
				PPCCoreCallback(_swapEndianU32(alarm->handler), alarm, &(g_alarmThread.GetPtr()->context));
			}
		}
	}

	void MapAlarmExports()
	{
		cafeExportRegister("coreinit", OSCreateAlarm, LogType::CoreinitAlarm);
		cafeExportRegister("coreinit", OSCreateAlarmEx, LogType::CoreinitAlarm);
		cafeExportRegister("coreinit", OSCancelAlarm, LogType::CoreinitAlarm);
		cafeExportRegister("coreinit", OSCancelAlarms, LogType::CoreinitAlarm);
		cafeExportRegister("coreinit", OSSetAlarmTag, LogType::CoreinitAlarm);
		cafeExportRegister("coreinit", OSSetAlarm, LogType::CoreinitAlarm);
		cafeExportRegister("coreinit", OSSetPeriodicAlarm, LogType::CoreinitAlarm);
		cafeExportRegister("coreinit", OSSetAlarmEx, LogType::CoreinitAlarm);
		cafeExportRegister("coreinit", OSSetPeriodicAlarmEx, LogType::CoreinitAlarm);
		cafeExportRegister("coreinit", OSInitAlarmQueue, LogType::CoreinitAlarm);
		cafeExportRegister("coreinit", OSInitAlarmQueueEx, LogType::CoreinitAlarm);
		cafeExportRegister("coreinit", OSGetAlarmFromQueue, LogType::CoreinitAlarm);
		cafeExportRegister("coreinit", OSSetAlarmUserData, LogType::CoreinitAlarm);
		cafeExportRegister("coreinit", OSGetAlarmUserData, LogType::CoreinitAlarm);
	}

	void InitializeAlarm()
	{
		// init event
		OSInitEvent(g_alarmEvent.GetPtr(), OSEvent::EVENT_STATE::STATE_NOT_SIGNALED, OSEvent::EVENT_MODE::MODE_AUTO);

		// create alarm callback handler thread
		coreinit::OSCreateThreadType(g_alarmThread.GetPtr(), cafe::MakeCallable(_OSAlarmThread), 0, nullptr, _g_alarmThreadStack.GetPtr() + _g_alarmThreadStack.GetByteSize(), (sint32)_g_alarmThreadStack.GetByteSize(), 0, 0x7, OSThread_t::THREAD_TYPE::TYPE_IO);
		OSResumeThread(g_alarmThread.GetPtr());
		strcpy(_g_alarmThreadName.GetPtr(), "Alarm Thread");
		coreinit::OSSetThreadName(g_alarmThread.GetPtr(), _g_alarmThreadName.GetPtr());
	}
}
