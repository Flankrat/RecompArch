// SPDX-License-Identifier: GPL-3.0-or-later
#include "../fiber.h"
#include <windows.h>
// Guest threads as Win32 fibers. Every fiber is made with FIBER_FLAG_FLOAT_SWITCH, so Windows
// keeps a separate floating point state (control word, MXCSR) for each fiber and swaps it on
// every switch, matching what the header promises.

// How many bytes of a new fiber's stack get real memory right when the fiber is created. The
// rest of the reserved stack is only given memory by Windows once the stack grows into it.
static constexpr SIZE_T kFiberInitialCommit = 64 * 1024;

void* Fiber_FromThread()
{
    // the calling thread becomes the first fiber of its own set (no parameter needed)
    return ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
}

void* Fiber_Create(size_t stackSize, FiberProc fn, void* arg)
{
    // FiberProc and LPFIBER_START_ROUTINE both take one void* and return nothing
    return CreateFiberEx(kFiberInitialCommit, stackSize, FIBER_FLAG_FLOAT_SWITCH, (LPFIBER_START_ROUTINE)fn, arg);
}

void Fiber_Switch(void* to)
{
    // returns once another fiber switches back to the caller
    SwitchToFiber(to);
}

void Fiber_Delete(void* fiber)
{
    // frees the fiber's stack and bookkeeping; it must not be the one running
    DeleteFiber(fiber);
}
