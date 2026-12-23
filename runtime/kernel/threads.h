// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../cpu/ppc_context.h"
#include <csetjmp>

// One guest thread as the runtime keeps it
struct GuestThread
{
    // Guest addresses. A thread built from a context starts at entry and, should that function
    // return, carries on at exitLr; osContext is the bound guest context (0 while unbound).
    uint32_t entry{}, exitLr{}, osContext{};
    // Nested exceptions, newest at the top, eight deep at most: per level the buffer to jump
    // back through once its handler finishes, and the guest context it stored into
    jmp_buf* irqJmp[8]{};
    uint32_t irqCtx[8]{};
    int irqDepth{};
    // Its register state, and the host fiber that executes it (null until one is made)
    PPCContext ctx{};
    void* fiber{};
    uint32_t irqVecRet[8] = {};   // a game's own vector: the address its rfi returns to (0: none)
    uint8_t irqExc[8] = {};       // the exception number of each level
    uint64_t irqTb[8] = {};       // the time each level was taken at, and this host thread's CPU
    uint64_t irqCpuNs[8] = {};    // time then (threads.cpp GuestTimeHere)
    bool dead = false;            // its context was reinitialised: never resumed again
    char name[32] = {};
    // CPU time bookkeeping (Threads_RunNs)
    uint64_t runNs = 0;           // total ns run before the current run
    uint64_t runSince = 0;        // when the current run started
    uint64_t checkNs = 0;         // ns spent in interrupt checks
    uint64_t checkStart = 0;      // the run time when the outermost check began
    int checkDepth = 0;           // interrupt checks in progress
};

// The guest thread running now
extern GuestThread* g_curThread;
// Makes the calling host thread the main guest thread
void Threads_Init();
// Runs the program's entry point on the main guest thread; never returns
[[noreturn]] void Threads_RunMain(uint32_t entry);

// The host CPU time (ns) the guest thread with this OSContext has spent running its own code:
// not while it waits or another thread runs, nor in interrupt checks (ppc_check_irq: the
// handlers). ~0 for an unknown or finished thread. hw/di.cpp: a disc read completes only after
// the thread that started it has run on a little
uint64_t Threads_RunNs(uint32_t osContext);

// The exceptions the runtime raises, by the OS's numbering
enum
{
    EXC_EXTERNAL = 4,
    EXC_DECREMENTER = 8,
};

// An rfi to target (cpu.cpp ppc_rfi): when a game's own exception vector is running and
// target is the interrupted code's return address, the exception is over: this jumps back
// to where it was taken and doesn't return. Otherwise it returns.
void Threads_VectorReturn(uint32_t target);

void Sched_Kick();
// Raises the interrupt flag when the hardware or the decrementer has an interrupt waiting
void Irq_Update();
