// SPDX-License-Identifier: GPL-2.0-only
// Guest-time events: hardware models schedule callbacks at a timebase value, and the game
// thread runs them once they are due (a timer thread tells it when).
#pragma once
#include <cstdint>

// An event's callback: the userdata it was scheduled with, and how many timebase ticks after
// its due time it runs. Always called on the game thread.
typedef void (*SchedCallback)(uint64_t userdata, int64_t lateTicks);

// Adds an event type and returns its id (for the schedule and cancel calls below).

// lazy: the timer thread doesn't wake the game for it; it runs at the game's next due event,
// interrupt check or idle wait (idle skipping still counts it). For an event that only has to
// keep up on average and catches up on what it missed: the DSP's slices at the instruction
// level, every 26 us, kept the timer thread spinning on a host core (it spins for waits under
// 1 ms)
int Sched_RegisterEvent(const char* name, SchedCallback cb, bool lazy = false);

// Schedules an event at an absolute timebase value, or a number of ticks from now
void Sched_ScheduleAt(int event, uint64_t tb, uint64_t userdata = 0);
void Sched_ScheduleIn(int event, uint64_t ticks, uint64_t userdata = 0);
// Drops every pending occurrence of the event
void Sched_Cancel(int event);
// Starts the timer thread (once, at startup)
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
