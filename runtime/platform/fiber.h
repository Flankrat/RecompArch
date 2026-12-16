// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstddef>

// Cooperative host fibers; the guest thread scheduler (kernel/threads.cpp) runs guest threads on them.

// Entry point of a fiber; it must never return.
typedef void (*FiberProc)(void* arg);

// Turns the calling thread's current execution into its first fiber and returns its handle.
void* Fiber_FromThread();
// New fiber with a stack of stackSize bytes (may be committed lazily) that starts in fn(arg).
void* Fiber_Create(size_t stackSize, FiberProc fn, void* arg);
// Switches to another fiber; comes back when something switches to the caller again.
// Callee-saved registers and the floating-point control state are kept across the switch.
void Fiber_Switch(void* to);
// Frees a fiber that is not currently running.
void Fiber_Delete(void* fiber);
