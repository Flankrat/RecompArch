// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../cpu/ppc_context.h"
#include <csetjmp>

// Each guest OS thread runs on its own host fiber with its own PPCContext.
// The game's own scheduler (recompiled) decides what runs; we only implement the
// CPU-level context switch (OSSaveContext/OSLoadContext) and exception entry.
struct GuestThread
{
    void* fiber = nullptr;
    PPCContext ctx{};
    uint32_t osContext = 0;      // guest OSContext this fiber is bound to
    uint32_t entry = 0;          // initial pc (for new threads)
    uint32_t exitLr = 0;
    // exception (interrupt) nesting state
    int irqDepth = 0;
    uint32_t irqContext[8] = {};
    jmp_buf* irqJmp[8] = {};
    uint32_t irqVecRet[8] = {};  // a game's own vector: the address its rfi returns to (else 0)
    // each level's exception number (EXC_*): only EXC_EXTERNAL and EXC_DECREMENTER are interrupts;
    // a DSI or ISI is a page fault (a game's own pager, Rogue Leader's and Rebel Strike's ARAM
    // virtual memory), a program exception the floating-point one (hw/mmio.cpp InIrq)
    uint8_t irqExc[8] = {};
    bool dead = false;
    char name[32] = {};
    // Threads_RunNs: the host CPU time this thread has run (runNs, up to runSince while it
    // runs), the part of it in interrupt checks (checkNs), and while one runs, the nesting
    // depth and runNs when the outermost began
    uint64_t runNs = 0, runSince = 0, checkNs = 0, checkStart = 0;
    int checkDepth = 0;
};

extern GuestThread* g_curThread;

void Threads_Init();
// The host CPU time (ns) the guest thread with this OSContext has spent running its own code:
// not while it waits or another thread runs, nor in interrupt checks (ppc_check_irq: the
// handlers). ~0 for an unknown or finished thread. hw/di.cpp: a disc read completes only after
// the thread that started it has run on a little
uint64_t Threads_RunNs(uint32_t osContext);
[[noreturn]] void Threads_RunMain(uint32_t entry);

// Exceptions
enum : uint32_t
{
    EXC_EXTERNAL = 4,
    EXC_DECREMENTER = 8,
};

// An rfi to target (cpu.cpp ppc_rfi): when a game's own exception vector is running and
// target is the interrupted code's return address, the exception is over: this jumps back
// to where it was taken and doesn't return. Otherwise it returns.
void Threads_VectorReturn(uint32_t target);

// Wake the scheduler/timer thread because a deadline changed.
void Sched_Kick();
// Raised by hardware when PI interrupt state changes.
void Irq_Update();
