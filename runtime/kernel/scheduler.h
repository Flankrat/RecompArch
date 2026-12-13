// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>

// Timed hardware events. Callbacks always run on the guest thread (from
// ppc_check_irq / idle wait), never on the timer thread.
typedef void (*SchedCallback)(uint64_t userdata, int64_t lateTicks);

// lazy: the timer thread doesn't wake the game for it; it runs at the game's next due event,
// interrupt check or idle wait (idle skipping still counts it). For an event that only has to
// keep up on average and catches up on what it missed: the DSP's slices at the instruction
// level, every 26 us, kept the timer thread spinning on a host core (it spins for waits under
// 1 ms)
int Sched_RegisterEvent(const char* name, SchedCallback cb, bool lazy = false);
void Sched_ScheduleAt(int event, uint64_t tb, uint64_t userdata = 0);
void Sched_ScheduleIn(int event, uint64_t ticks, uint64_t userdata = 0);
void Sched_Cancel(int event);
// UP_TO: only events due by then (the interrupt check: an event that came due while it ran
// the handlers of others waits for the guest's next check, kernel/threads.cpp ppc_check_irq)
void Sched_RunDue(uint64_t upTo = ~0ull);

void Sched_Init();
void Sched_Kick();
void Sched_IdleWait();
// True while the game thread waits in Sched_IdleWait (nothing of its own to run): events that
// wait for the game to have run a little (hw/di.cpp) go ahead then
bool Sched_InIdleWait();
void Sched_WakeIdle();
// Runs fn on the game thread at the start of every Sched_RunDue (I/O completions).
void Sched_AddPollHook(void (*fn)());
