// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstddef>

// Cooperative host fibers; the guest thread scheduler (kernel/threads.cpp) runs guest threads on them.

// What a fiber runs: gets the pointer given at creation and never comes back.
using FiberProc = void (*)(void*);

// -- Making and releasing fibers --
// A fresh fiber whose stack is reserveSize bytes; once switched to, it calls start(startArgument).
void* Fiber_Create(size_t reserveSize, FiberProc start, void* startArgument);
// Frees a fiber that is parked (not the one running right now).
void Fiber_Delete(void* parked);

// -- Running on fibers --
// Resumes the given fiber. Control comes back here when another fiber switches to the caller again,
// with every register the calling convention keeps across calls (FP rounding/exception modes too) as it was.
void Fiber_Switch(void* destination);
// Makes the calling thread a fiber (its first one) and hands back that fiber.
void* Fiber_FromThread();
