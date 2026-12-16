// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../cpu/ppc_context.h"
#include <csetjmp>

struct GuestThread
{
    void* fiber = nullptr;        // the host fiber it runs on
    PPCContext ctx{};             // its registers
    uint32_t osContext = 0;       // the guest OSContext it is bound to (0: none)
    uint32_t entry = 0;           // a new thread: where it starts
    uint32_t exitLr = 0;          // ... and where it goes when its entry function returns
    // Exceptions taken on this thread, innermost last (up to 8 nested)
    int irqDepth = 0;
    uint32_t irqCtx[8] = {};      // the OSContext each level saved the interrupted state into
    jmp_buf* irqJmp[8] = {};      // where each level returns to when its handler is done
    uint32_t irqVecRet[8] = {};   // a game's own vector: the address its rfi returns to (0: none)
    uint8_t irqExc[8] = {};       // the exception number of each level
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
