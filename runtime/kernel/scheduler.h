// SPDX-License-Identifier: GPL-2.0-or-later
// Guest-time events: hardware models schedule callbacks at a timebase value, and the game
// thread runs them once they are due (a timer thread tells it when).
#pragma once
#include <cstdint>

// An event's callback: the userdata it was scheduled with, and how many timebase ticks after
// its due time it runs. Always called on the game thread.
typedef void (*SchedCallback)(uint64_t userdata, int64_t lateTicks);

// Adds a kind of event and returns the index the other calls take. A lazy kind never makes
// the timer thread wake the game: its occurrences run when the game next runs due events
// anyway (another event, an interrupt check, an idle wait). Meant for models that only need
// to keep pace on average and make up for lost slices afterwards; the audio processor's
// 26-microsecond slices used to keep the timer thread busy-waiting.
int Sched_RegisterEvent(const char* name, SchedCallback cb, bool lazy = false);
// Queues one occurrence of a kind for an absolute time-base value
void Sched_ScheduleAt(int kind, uint64_t dueTime, uint64_t userdata = 0);
// Queues one occurrence a number of ticks after the current time base
void Sched_ScheduleIn(int kind, uint64_t ticks, uint64_t userdata = 0);
// Drops every queued occurrence of a kind
void Sched_Cancel(int kind);
// Makes the wake events and starts the timer thread; call it a single time
void Sched_Init();

// Runs the events that are due (game thread).
// UP_TO: only events due by then (the interrupt check: an event that came due while it ran
// the handlers of others waits for the guest's next check, kernel/threads.cpp ppc_check_irq)
void Sched_RunDue(uint64_t upTo = ~0ull);

// Something changed the next deadline from outside the scheduler (the decrementer was set):
// the deadlines are worked out again
void Sched_Kick();
// The game thread has nothing to do: runs due events and waits for the next interrupt
void Sched_IdleWait();
// True while the game thread waits in Sched_IdleWait (nothing of its own to run): events that
// wait for the game to have run a little (hw/di.cpp) go ahead then
bool Sched_InIdleWait();
// Ends an idle wait early (an interrupt was raised from another thread)
void Sched_WakeIdle();
// Adds a callback that Sched_RunDue calls each time it looks for due events, on the game
// thread, before it runs any of them
void Sched_AddPollHook(void (*fn)());
