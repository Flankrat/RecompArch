// SPDX-License-Identifier: GPL-3.0-or-later
// Every guest thread runs on a host fiber of its own. Here: saving and loading the OS's
// contexts, entering exceptions and interrupts, and the task switching some games do themselves.
#include "threads.h"
#include "memory.h"
#include "scheduler.h"
#include "../cpu/cpu.h"
#include "../hw/hw.h"
#include "../log.h"
#include "../game_addrs.h"
#include "../platform/fiber.h"
#include <unordered_map>
#include <vector>
#include "../platform/platform.h"

#include <algorithm>
#include <atomic>
#include <format>
#include <string>
#include <iterator>
#include <cstring>

// Records of threads that have ended; a later switch frees them when their fiber is idle
static std::vector<GuestThread*> s_finishedThreads{};
// Guest context address -> the thread record bound to that context
static std::unordered_map<uint32_t, GuestThread*> s_contextOwners{};
// Record for the program's start thread, which lives on the host thread's own stack
static GuestThread s_firstThread{};
// Record of whichever guest thread runs at this moment; stays null until Threads_Init
GuestThread* g_curThread{};

// Guest thread switches and exceptions taken so far. cpu/diff_check.cpp compares a function's
// two runs only when neither switched threads or took an exception (the other threads' work
// in between would differ between the runs for no fault of the code).
uint64_t g_guestEvents = 0;
// The guest thread that runs (since its runSince): the CPU time goes to it (RawRunNs). A
// switch is to g_curThread: SwitchTo sets it first, and the other fiber switches go on with
// the same guest thread on another stack
static GuestThread* s_running = nullptr;
static void SwitchFiber(void* to)
{
    g_guestEvents++;
    if (s_running != g_curThread)
    {
        const uint64_t now = Platform_ThreadCpuNs();
        if (s_running) s_running->runNs += now - s_running->runSince;
        s_running = g_curThread;
        if (s_running) s_running->runSince = now;
    }
    Fiber_Switch(to);
}
// t's CPU time so far, interrupt checks included
static uint64_t RawRunNs(const GuestThread* t)
{
    return t->runNs + (t == s_running ? Platform_ThreadCpuNs() - t->runSince : 0);
}

// The OS's low-memory globals: its current thread (OSThread*) and current context (OSContext*)
constexpr uint32_t LOWMEM_RUNNING_THREAD_PTR = 0x800000E4;
constexpr uint32_t LOWMEM_RUNNING_CONTEXT_PTR = 0x800000D4;
// Each guest thread's or task's host stack (reserved; the host commits what is used)
constexpr size_t GUEST_THREAD_STACK_SIZE = 256u << 20;

// The OS's saved-register block, as two tables the load and the save walk
namespace
{
enum class RegisterBankKind { General, Floating, Quantisation, PairedSecondHalf };
// a run of same-sized registers: where the first sits, the step to the next, how many
struct RegisterBank
{
    uint32_t blockOffset;
    uint32_t spacing;
    uint32_t count;
    RegisterBankKind kind;
};
constexpr RegisterBank registerBanks[] = {
    { 0x1C8, 8, 32, RegisterBankKind::PairedSecondHalf },
    { 0x090, 8, 32, RegisterBankKind::Floating },
    { 0x1A4, 4, 8, RegisterBankKind::Quantisation },
    { 0x000, 4, 32, RegisterBankKind::General },
};
// a lone 32-bit register kept as it is; savedBack: the save stores it too
struct SingleWordField
{
    uint32_t blockOffset;
    uint32_t PPCContext::*member;
    bool savedBack;
};
constexpr SingleWordField singleWordFields[] = {
    { 0x19C, &PPCContext::srr1, false },
    { 0x198, &PPCContext::srr0, false },
    { 0x194, &PPCContext::fpscr, false },
    { 0x088, &PPCContext::ctr, true },
    { 0x084, &PPCContext::lr, true },
};
// the two registers that go through whole-word getters and setters, and the saved states the
// save fills from its own arguments
constexpr uint32_t conditionRegisterOffset = 0x080, exceptionRegisterOffset = 0x08C;
constexpr uint32_t resumeAddressOffset = 0x198, machineStateOffset = 0x19C;
}

// Fills ctx from the OS context at contextAddress
static void RegistersFromContextBlock(PPCContext& ctx, uint32_t contextAddress)
{
    for (const RegisterBank& bank : registerBanks)
        for (uint32_t index = 0; index < bank.count; index++)
        {
            const uint32_t fieldAddress = contextAddress + bank.blockOffset + bank.spacing * index;
            switch (bank.kind)
            {
            case RegisterBankKind::General: ctx.r[index] = Read32(fieldAddress); break;
            case RegisterBankKind::Quantisation: ctx.gqr[index] = Read32(fieldAddress); break;
            case RegisterBankKind::Floating: ctx.f[index].u64 = Read64(fieldAddress); break;
            case RegisterBankKind::PairedSecondHalf:
            {
                // (the raw pattern, not a converted value)
                const uint64_t secondHalfBits = Read64(fieldAddress);
                memcpy(&ctx.f[index].ps1, &secondHalfBits, sizeof secondHalfBits);
                break;
            }
            }
        }
    for (const SingleWordField& field : singleWordFields) ctx.*field.member = Read32(contextAddress + field.blockOffset);
    ppc_set_cr(ctx, Read32(contextAddress + conditionRegisterOffset));
    ppc_set_xer(ctx, Read32(contextAddress + exceptionRegisterOffset));
    // the thread resumes with the machine state it was saved with
    ctx.msr = ctx.srr1;
}

// Stores the integer side of ctx into the OS context; it will resume at resumeAddress. The
// floating registers are left alone: the OS keeps those itself.
static void ContextBlockFromRegisters(PPCContext& ctx, uint32_t contextAddress, uint32_t resumeAddress)
{
    // saved states 0 and 1 come from the arguments and the machine state, not from a table
    Write32(contextAddress + machineStateOffset, ctx.msr);
    Write32(contextAddress + resumeAddressOffset, resumeAddress);
    Write32(contextAddress + exceptionRegisterOffset, ppc_get_xer(ctx));
    Write32(contextAddress + conditionRegisterOffset, ppc_get_cr(ctx));
    for (const RegisterBank& bank : registerBanks)
        if (bank.kind == RegisterBankKind::General)
            for (uint32_t index = 0; index < bank.count; index++)
                Write32(contextAddress + bank.blockOffset + bank.spacing * index, ctx.r[index]);
    for (const SingleWordField& field : singleWordFields)
    {
        if (!field.savedBack) continue;
        Write32(contextAddress + field.blockOffset, ctx.*field.member);
    }
}

// Gives the host to the fiber of nextThread. Control is back here only after a later switch
// picks the calling thread once more.
static void SwitchTo(GuestThread* nextThread)
{
    extern bool g_irqDeferred;   // set by ppc_check_irq further down this file
    GuestThread* const previousThread = g_curThread;
    // a held-back interrupt is raised again, so the thread taking over checks it
    if (g_irqDeferred)
    {
        g_ppcIrqPending = 1;
    }
    g_curThread = nextThread;
    SwitchFiber(nextThread->fiber);
    g_curThread = previousThread;
    // (in a handler that gave the CPU away: its time goes on from now, GuestTimeHere)
    if (previousThread->irqDepth > 0)
    {
        previousThread->irqTb[previousThread->irqDepth - 1] = Timebase_Now();
        previousThread->irqCpuNs[previousThread->irqDepth - 1] = Platform_ThreadCpuNs();
    }
    // Running again. Ended records are moved behind the ones for this very thread (which must
    // survive, its fiber is the one executing), released, then cut off the list.
    const auto firstReleasable = std::stable_partition(s_finishedThreads.begin(), s_finishedThreads.end(),
                                                       [previousThread](const GuestThread* candidate)
                                                       { return candidate == previousThread; });
    std::for_each(firstReleasable, s_finishedThreads.end(),
                  [](GuestThread* ended)
                  {
                      if (ended->fiber != nullptr) Fiber_Delete(ended->fiber);
                      delete ended;
                  });
    s_finishedThreads.erase(firstReleasable, s_finishedThreads.end());
}

// Where the fiber of a thread made from a context begins
static void GuestThreadStart(void* record)
{
    GuestThread* const thread = static_cast<GuestThread*>(record);
    g_curThread = thread;
    LOG_INFO("guest thread begins: context {:08x}, entry {:08x}, stack {:08x}", thread->osContext, thread->entry,
             thread->ctx.r[1]);
    // its entry returns to the exit address, which is then run as the console would
    thread->ctx.lr = thread->exitLr;
    ppc_call_indirect(thread->ctx, g_base, thread->entry);
    if (thread->exitLr != 0)
        if (PPCFunc exitFunction = ppc_lookup(thread->exitLr)) exitFunction(thread->ctx, g_base);
    FATAL("guest thread of context {:08x} (entry {:08x}) went on past its exit at {:08x}", thread->osContext, thread->entry,
          thread->exitLr);
}

// What is known about an address that the game's OS took for a thread and isn't one: the thread
// whose stack ends a little above it, as that stack has probably run over
static std::string NotAThreadText(uint32_t address)
{
    constexpr uint32_t kActiveThreads = 0x800000DC, kNext = 0x2FC, kTop = 0x304, kEnd = 0x308, kEndMarker = 0xDEADBABE;
    std::string text;
    uint32_t t = Read32(kActiveThreads);
    for (int n = 0; n < 64 && (t & 0xE0000003u) == 0x80000000u && PhysRangeOk(t, 0x30C); n++, t = Read32(t + kNext))
    {
        const uint32_t top = Read32(t + kTop), end = Read32(t + kEnd);
        if ((end & 0xE0000003u) != 0x80000000u || end >= top || !PhysRangeOk(end, 4)) continue;
        const bool markerGone = Read32(end) != kEndMarker;
        if (address < end && end - address <= 0x1000)
            text += std::format("; it lies {} bytes below the end of thread {:08x}'s stack of {} bytes, which has probably run over{}",
                                end - address, t, top - end, markerGone ? " (its end marker is gone)" : "");
        else if (markerGone)
            text += std::format("; the end marker of thread {:08x}'s stack is gone: it ran over", t);
    }
    return text;
}

// A thread for an OS context that no thread runs yet: it begins with the registers stored in
// that context, at the context's resume address (saved state 0)
static GuestThread* NewThreadFromContext(uint32_t contextAddress)
{
    extern bool g_cpuSrSet;          // cpu module: the game has loaded the segment registers
    extern uint32_t g_cpuSr[16];     // cpu module: their values
    GuestThread* const thread = new GuestThread();
    RegistersFromContextBlock(thread->ctx, contextAddress);
    // A context that resumes at 0 is no thread's: the OS's queues hold something else (Star Fox
    // Adventures: a stack's back chain, where a movie thread's stack had run over into the message
    // queue below it, was woken as a waiting thread). Said here, with what is known of the cause;
    // the call of address 0 that would follow says nothing.
    if (thread->ctx.srr0 == 0)
        FATAL("the game's OS switched to {:08x}, which is not a thread (it would resume at 0){}", contextAddress,
              NotAThreadText(contextAddress));
    if (g_cpuSrSet) memcpy(thread->ctx.sr, g_cpuSr, sizeof thread->ctx.sr);
    thread->osContext = contextAddress;
    thread->entry = thread->ctx.srr0;
    thread->exitLr = thread->ctx.lr;
    void* const fiber = Fiber_Create(GUEST_THREAD_STACK_SIZE, GuestThreadStart, thread);
    if (fiber == nullptr)
        FATAL("the host gave no fiber for the guest thread of context {:08x}; the program cannot go on", contextAddress);
    thread->fiber = fiber;
    // label for logs, cut to the 32-byte buffer should it ever be longer
    snprintf(thread->name, sizeof(thread->name), "thread %08x", contextAddress);
    s_contextOwners.insert_or_assign(contextAddress, thread);
    return thread;
}

PPC_OVERRIDE(OSSaveContext)
{
    // OSSaveContext(context): the OS saves the running thread into context; that context is
    // this thread's from now on
    const uint32_t oc = ctx.r[3];
    PPC_ORIGINAL(OSSaveContext);
    GuestThread* self = g_curThread;
    auto it = s_contextOwners.find(oc);
    // (the thread it was bound to before is unbound)
    if (it != s_contextOwners.end() && it->second != self) it->second->osContext = 0;
    s_contextOwners[oc] = self;
    self->osContext = oc;
}

PPC_OVERRIDE(OSLoadContext)
{
    // OSLoadContext(context): the OS resumes the thread saved in context. Here that is a host
    // fiber switch to the thread the context belongs to
    const uint32_t oc = ctx.r[3];
    ctx.resumed = 0;
    GuestThread* const self = g_curThread;
    const int depth = self->irqDepth;
    // (a) the end of an exception handler, loading the context it interrupted: back to where the
    // exception was taken. The "saved by exception" state bit is cleared as the OS's own exit
    // would: left set, the OS would later skip saving this thread
    if (depth > 0 && self->irqCtx[depth - 1] == oc)
    {
        Write16(oc + 0x1A2, Read16(oc + 0x1A2) & ~2);
        longjmp(*self->irqJmp[depth - 1], 1);
    }
    // the thread this context belongs to, if any
    const auto boundEntry = s_contextOwners.find(oc);
    GuestThread* target = boundEntry != s_contextOwners.end() ? boundEntry->second : nullptr;
    const bool inGameVector = depth > 0 && self->irqVecRet[depth - 1] != 0;
    // (b) a game's own vector returning through a context of its own, to the interrupted code:
    // the OS's code does it (its rfi ends the exception)
    if (!target && inGameVector && Cpu_CodeAddr(Read32(oc + 0x198)) == self->irqVecRet[depth - 1])
    {
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            LOG_INFO("OSLoadContext {:08x}: a game's exception vector returns through it to {:08x}", oc, Read32(oc + 0x198));
        }
        PPC_ORIGINAL(OSLoadContext);
        return;
    }
    // (c) a context no thread runs yet: a new thread starts from it
    if (!target) target = NewThreadFromContext(oc);
    // (d) this thread's own context: OSSaveContext "returns" 1 (inside a game's vector that saved
    // it by exception, the OS's code loads it)
    if (target == self)
    {
        if (inGameVector && (Read16(oc + 0x1A2) & 2))
        {
            PPC_ORIGINAL(OSLoadContext);
            return;
        }
        ctx.resumed = 1;
        return;
    }
    // (e) a game's coroutine on the same OS thread (Crash Tag Team Racing): the OS's current
    // thread belongs to this host thread but another context is loaded; it goes with the target
    const uint32_t cur = Read32(LOWMEM_RUNNING_THREAD_PTR);
    if (cur && cur != oc)
    {
        auto c = s_contextOwners.find(cur);
        if (c != s_contextOwners.end() && c->second == self)
        {
            // the OS thread's context is the target's now, and no longer this thread's
            c->second = target;
            target->osContext = cur;
            self->osContext = 0;
        }
    }
    // (f) run the target; back here when this thread is loaded again (Crash Tag Team Racing's
    // own switch looks at the "resumed" result)
    SwitchTo(target);
    ctx.resumed = 1;
}

PPC_OVERRIDE(OSInitContext)
{
    // OSInitContext(context): the context starts over for a new thread. The thread that ran in
    // it is finished (unless it is this one, or the main thread, whose stack is the program's)
    const uint32_t oc = ctx.r[3];
    if (const auto boundEntry = s_contextOwners.find(oc); boundEntry != s_contextOwners.end())
    {
        GuestThread* const t = boundEntry->second;
        s_contextOwners.erase(boundEntry);
        if (t != g_curThread && t != &s_firstThread)
        {
            // A thread can sit under more than one context (OSSaveContext into a second one,
            // the coroutine rebind in OSLoadContext and an exception's binding all keep the
            // first). Once queued it is freed at the next switch, so every context still naming
            // it lets go of it now: a later OSLoadContext or OSSaveContext of one of them must
            // not reach freed memory, and an OSInitContext of one cannot queue it a second time.
            std::erase_if(s_contextOwners, [t](const auto& binding) { return binding.second == t; });
            t->dead = true;
            s_finishedThreads.push_back(t);
        }
    }
    PPC_ORIGINAL(OSInitContext);
}

static uint32_t s_idleLr = 0;   // where SelectThread's idle loop called OSEnableInterrupts from (ppc_check_irq)
PPC_OVERRIDE(OSEnableInterrupts)
{
    // The OS's idle loop enables interrupts with no thread current: nothing runs until an
    // interrupt readies a thread, so the game thread sleeps until one. Not inside an exception
    // handler (MusyX's audio handler enables interrupts in the middle of its work)
    if (Read32(LOWMEM_RUNNING_THREAD_PTR) == 0 && g_curThread->irqDepth == 0)
    {
        s_idleLr = ctx.lr;
        Sched_IdleWait();
    }
    PPC_ORIGINAL(OSEnableInterrupts);
}

// ------------------------------------------------------------- a game's own stack switch
// Some games run tasks as coroutines with a small assembly routine of their own instead of
// OS threads (Dragon Ball Z: Sagas' task system). GameFiberSwitch(to, from) pushes the
// callee-saved registers (r14-r31, f14-f31, CR, LR) in a 232-byte frame on the current
// stack, stores that stack pointer at from+4, then loads to+4 as the stack pointer, pops the
// same frame from it and returns ("blr") to the LR it held. GameFiberJump(to) is its second
// half: the current stack is abandoned. A new task's frame is made by the game with the
// task's entry point as its LR; r3 (to) is left as it was, so a new task starts with r3 =
// its own context.
// Recompiled, that "blr" to another stack's return address can't work: native code returns
// to its own caller, which then ran on with the other task's registers and stack (DBZ
// called a task's update with a null object and faulted at 0x1A8). Here each task gets a
// host fiber of its own, like an OS thread does. All of a guest thread's tasks share its
// PPCContext: a task parked by GameFiberSwitch keeps a copy, put back when it resumes.
namespace
{
struct ParkedFiber
{
    void* host;              // the host fiber that called GameFiberSwitch
    GuestThread* thread;     // the guest thread it ran on
    PPCContext regs;         // its registers then (the switch's own return is the resume point)
};
struct FreshFiber
{
    uint32_t to;             // the task context whose +4 holds the new stack's frame
    GuestThread* thread;
};
}
static std::unordered_map<uint32_t, ParkedFiber> s_parkedFibers;   // by the context it saved into
static std::vector<void*> s_abandonedFibers;                       // left by GameFiberJump
static void* s_mainHostFiber = nullptr;                            // the program's thread, as a fiber

// Another program took main.dol's place (cpu.cpp: a recipe's "executables"; Zelda:
// Collector's Edition's menu loading a game). The old program's threads are gone: the new
// one runs OSInit again and makes its own, in contexts that may be at the same addresses
// as the old ones. Left in s_contextOwners, OSLoadContext on such a context would switch to the
// old program's fiber. So every thread but the running one is forgotten (its fiber freed
// the next time a thread switches; the main thread's is static and simply never resumed),
// and the running one owns no context until the new program saves one into it.
void Threads_ProgramSwitched()
{
    size_t n = 0;
    for (auto& [oc, t] : s_contextOwners)
        if (t != g_curThread && t != &s_firstThread &&
            std::find(s_finishedThreads.begin(), s_finishedThreads.end(), t) == s_finishedThreads.end())
        {
            s_finishedThreads.push_back(t);
            n++;
        }
    s_contextOwners.clear();
    s_parkedFibers.clear();
    void Threads_StackSwitchReset();
    Threads_StackSwitchReset();   // (the old program's parked tasks)
    if (g_curThread) g_curThread->osContext = 0;
    LOG_INFO("new program: {} of the old program's threads retired", n);
}

// Deletes the host fibers GameFiberJump left behind (not the one running).
static void FreeAbandonedFibers(void* running)
{
    for (void* f : s_abandonedFibers)
        if (f != running) Fiber_Delete(f);
    std::erase_if(s_abandonedFibers, [&](void* f) { return f != running; });
}

// A new task's host fiber: pops the game-made frame at Read32(to+4) like the routine's
// second half, then calls the task's entry (that frame's LR) with r3 = to.
static void FreshFiberProc(void* param)
{
    FreshFiber start = *(FreshFiber*)param;
    delete (FreshFiber*)param;
    FreeAbandonedFibers(start.thread->fiber);
    PPCContext& c = start.thread->ctx;
    uint32_t sp = Read32(start.to + 4);
    for (int i = 14; i < 32; i++) c.r[i] = Read32(sp + 156 + 4 * (i - 14));
    for (int i = 14; i < 32; i++) c.f[i].u64 = Read64(sp + 16 + 8 * (i - 14));
    ppc_set_cr(c, Read32(sp + 8));
    uint32_t entry = Read32(sp + 4);
    c.r[1] = sp + 232;
    c.r[3] = start.to;
    c.lr = 0;   // the task never returns: it ends with GameFiberJump
    ppc_call_indirect(c, g_base, entry);
    FATAL("game task {:08x} (entry {:08x}) returned", start.to, entry);
}

// Makes the task saved in context `to` run: resumes its parked fiber, or starts a new one.
// The current fiber must already be parked or abandoned. Returns when the current one is
// resumed (a parked one; an abandoned one never is).
static void GoToGameFiber(PPCContext& ctx, uint32_t to)
{
    GuestThread* self = g_curThread;   // (all of a thread's tasks run as this guest thread)
    void* target;
    auto it = s_parkedFibers.find(to);
    if (it != s_parkedFibers.end())
    {
        if (it->second.thread != self)
            FATAL("game task switch to {:08x}: it was parked by another thread", to);
        target = it->second.host;
        ctx = it->second.regs;   // the parked task's registers, as the frame pop restores them
        ctx.r[3] = to;           // (r3 isn't in the frame: it still holds "to")
        s_parkedFibers.erase(it);
    }
    else
    {
        if (!Read32(to + 4)) FATAL("game task switch to {:08x}: no stack saved there", to);
        target = Fiber_Create(GUEST_THREAD_STACK_SIZE, FreshFiberProc, new FreshFiber{to, self});
        if (!target) FATAL("no fiber (own stack) from the host for the game task of context {:08x}: the program must stop", to);
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            LOG_INFO("game task switch: the game runs tasks on stacks of its own (first: {:08x}, entry {:08x})", to,
                     Read32(Read32(to + 4) + 4));
        }
    }
    void* me = self->fiber;
    self->fiber = target;   // a thread switch back to this guest thread resumes the task
    SwitchFiber(target);
    // resumed (we were parked): the resumer put our registers back and self->fiber = us
    FreeAbandonedFibers(me);
}

PPC_OVERRIDE(GameFiberSwitch)
{
    // GameFiberSwitch(to, from): the game's routine pushes the callee-saved registers in a
    // frame on the current stack and stores the frame at from+4; then this task is parked under
    // `from` and the task in `to` runs
    const uint32_t to = ctx.r[3], from = ctx.r[4];
    const uint32_t sp = ctx.r[1] - 232;
    for (int i = 14; i < 32; i++) Write32(sp + 156 + 4 * (i - 14), ctx.r[i]);
    for (int i = 14; i < 32; i++) Write64(sp + 16 + 8 * (i - 14), ctx.f[i].u64);
    Write32(sp + 4, ctx.lr);
    Write32(sp + 8, ppc_get_cr(ctx));
    Write32(from + 4, sp);
    s_parkedFibers[from] = ParkedFiber{ g_curThread->fiber, g_curThread, ctx };
    GoToGameFiber(ctx, to);
    // resumed: the registers are the ones parked, and the routine returns
}

PPC_OVERRIDE(GameFiberJump)
{
    // GameFiberJump(to): the routine's second half alone. The current stack is left for good
    // (the program's own thread isn't a fiber that can be deleted)
    if (g_curThread->fiber != s_mainHostFiber) s_abandonedFibers.push_back(g_curThread->fiber);
    GoToGameFiber(ctx, ctx.r[3]);
    FATAL("game task {:08x}: a task left by GameFiberJump was resumed", ctx.r[3]);
}

// ------------------------------------------------------------- a game's own setjmp tasks
// Other games switch tasks with setjmp/longjmp of their own (Hot Wheels World Race): a task
// yields with setjmp(its buffer) then longjmp(the scheduler's), the scheduler resumes one with
// longjmp(the task's), and starts a new one by loading its stack pointer and entry and
// returning ("stack_jumps" in hooks.json). Recompiled, a longjmp can't reach code on another
// stack: here each stack is a host fiber. tools/recomp.py puts a host setjmp at each call of
// the game's setjmp (in the caller's frame, which lives while that call can be returned to
// again) and hands it to GameSetjmp through f0. A longjmp to a buffer set on this fiber is a
// host longjmp; to one set on another fiber it switches to that fiber, which then does the
// host longjmp. A fiber that left and holds no buffer any more can't be resumed: it is deleted.
namespace
{
struct GameJmpBuf
{
    void* fiber;             // the host fiber that called setjmp
    GuestThread* thread;
    void** host;             // the caller's PPCHostJmpBuf (null: called otherwise)
    PPCContext regs;         // the registers then (longjmp puts back the callee-saved ones)
};
struct PendingLongjmp
{
    void** host;
    PPCContext regs;
};
}
// back to the recompiled caller's ppc_host_setjmp (cpu/ppc_context.h)
#ifndef PPC_HOST_SETJMP
#error "ppc_host_setjmp (cpu/ppc_context.h) is for clang on x86-64 and ARM64"
#endif
#define GAME_LONGJMP(buf) ppc_host_longjmp((PPCHostJmpBuf*)(buf), 1)
static std::unordered_map<uint32_t, GameJmpBuf> s_gameJmpBufs;      // by guest buffer (8-aligned)
static std::unordered_map<void*, int> s_fiberJmpBufs;              // buffers each fiber holds
static std::unordered_map<void*, PendingLongjmp> s_pendingLongjmps; // for a fiber switched to
static std::vector<void*> s_leftFibers;                            // left with no buffer: dead

static void FreeLeftFibers(void* running)
{
    std::sort(s_leftFibers.begin(), s_leftFibers.end());   // (each once)
    s_leftFibers.erase(std::unique(s_leftFibers.begin(), s_leftFibers.end()), s_leftFibers.end());
    for (void* f : s_leftFibers)
        if (f != running && f != s_mainHostFiber && !s_fiberJmpBufs.count(f)) Fiber_Delete(f);
    // kept: only the running one, while it holds no buffer (one that holds a buffer again can
    // be resumed by a longjmp; it is listed again when it loses the last)
    std::erase_if(s_leftFibers, [&](void* f) { return f != running || s_fiberJmpBufs.count(f); });
}

// Leaves this fiber for `target`. Returns only if this fiber is resumed: by a longjmp to a
// buffer it set, which this then does (doesn't return).
static void LeaveGameFiber(PPCContext& ctx, void* target)
{
    GuestThread* self = g_curThread;   // (all of a thread's tasks run as this guest thread)
    void* me = self->fiber;
    if (!s_fiberJmpBufs.count(me)) s_leftFibers.push_back(me);   // nothing can resume it
    self->fiber = target;   // a thread switch back to this guest thread resumes the task
    SwitchFiber(target);
    // resumed: a longjmp to one of our buffers
    FreeLeftFibers(me);
    auto it = s_pendingLongjmps.find(me);
    if (it == s_pendingLongjmps.end()) FATAL("game task fiber resumed without a longjmp to it");
    PendingLongjmp p = it->second;
    s_pendingLongjmps.erase(it);
    ctx = p.regs;
    GAME_LONGJMP(p.host);
}

// setjmp(buf): the game's own does the stores (original); this notes which fiber can return
// to it. A game can have two (the C library's and its own: tools/code_patterns.py), each
// overridden with this.
static void GameSetjmpImpl(PPCContext& ctx, uint8_t* base, GA original)
{
    uint32_t buf = (ctx.r[3] + 7) & ~7u;
    // the recompiled call site's host jmp_buf, when it is one (tools/recomp.py FuncGen.call)
    void** host = ctx.r[0] == 0x534A4D50u ? (void**)(uintptr_t)ctx.f[0].u64 : nullptr;
    GameJmpBuf rec{ g_curThread->fiber, g_curThread, host, ctx };
    g_ppcOriginals[(uint32_t)original](ctx, base);
    static int logLeft = getenv("RECOMP_GAME_JMP_LOG") ? 200 : 0;
    if (logLeft > 0 && logLeft--)
        LOG_INFO("game setjmp {:08x} (lr {:08x}) on fiber {}: host {} [{} {} {}]", buf, ctx.lr, rec.fiber, (void*)host,
                 host ? host[0] : nullptr, host ? host[1] : nullptr, host ? host[2] : nullptr);
    auto it = s_gameJmpBufs.find(buf);
    if (it == s_gameJmpBufs.end())
        s_gameJmpBufs.emplace(buf, rec);
    else
    {
        GameJmpBuf old = it->second;
        it->second = rec;
        if (old.fiber == rec.fiber) return;   // (the same holder: its count stays)
        if (--s_fiberJmpBufs[old.fiber] <= 0)
        {
            // the old holder can't be resumed any more (a task restarted on a new stack);
            // one of this thread's has left (this one runs), so it is deleted
            s_fiberJmpBufs.erase(old.fiber);
            if (old.thread == g_curThread)
            {
                s_leftFibers.push_back(old.fiber);
                FreeLeftFibers(rec.fiber);
            }
        }
    }
    s_fiberJmpBufs[rec.fiber]++;
}

PPC_OVERRIDE(GameSetjmp) { GameSetjmpImpl(ctx, base, GA::GameSetjmp); }
PPC_OVERRIDE(GameSetjmp2) { GameSetjmpImpl(ctx, base, GA::GameSetjmp2); }

// A new task's fiber: runs its entry (the LR GameStackJump was reached with, or a longjmp
// to a buffer made into a task's start) on its stack
static void StackJumpFiberProc(void* param)
{
    PPCContext* start = (PPCContext*)param;
    GuestThread* self = g_curThread;   // (all of a thread's tasks run as this guest thread)
    PPCContext& c = self->ctx;
    c = *start;
    delete start;
    FreeLeftFibers(self->fiber);
    uint32_t entry = c.lr;
    c.lr = 0;   // a task never returns: it longjmps away
    ppc_call_indirect(c, g_base, entry);
    FATAL("game task (entry {:08x}) returned", entry);
}

// What the game's own longjmp (its code at `fn`) loads from the buffer at `jb` (r3) now, into
// regs: it is read the way the code reads it (lwz/lmw/lfd from r3, mtlr/mtcrf of a register it
// loaded), so any game's buffer layout works. False: code it doesn't understand (no LR or r1
// loaded from the buffer).
static bool LoadGameJmpBuf(uint32_t fn, uint32_t jb, PPCContext& regs)
{
    int gprOff[32], fprOff[32];
    std::fill(std::begin(gprOff), std::end(gprOff), -1);
    std::fill(std::begin(fprOff), std::end(fprOff), -1);
    int lrOff = -1, crOff = -1;
    for (uint32_t pc = fn; pc < fn + 4 * 120; pc += 4)
    {
        uint32_t w = Read32(pc);
        uint32_t op = w >> 26, rd = (w >> 21) & 31, ra = (w >> 16) & 31;
        int d = (int16_t)(w & 0xFFFF);
        if (w == 0x4E800020) break;                                     // blr
        if (op == 32 && ra == 3) gprOff[rd] = d;                        // lwz rD,d(r3)
        else if (op == 46 && ra == 3)                                   // lmw rD,d(r3)
            for (uint32_t r = rd; r < 32; r++) gprOff[r] = d + 4 * (int)(r - rd);
        else if (op == 50 && ra == 3) fprOff[rd] = d;                   // lfd fD,d(r3)
        else if ((w & 0xFC1FFFFF) == 0x7C0803A6) lrOff = gprOff[rd];    // mtlr rS
        else if (op == 31 && ((w >> 1) & 0x3FF) == 144) crOff = gprOff[rd];   // mtcrf
    }
    // (r3 itself is the buffer address while the code runs: a load into it comes last)
    if (lrOff < 0 || gprOff[1] < 0) return false;
    for (int r = 0; r < 32; r++)
        if (gprOff[r] >= 0 && r != 3) regs.r[r] = Read32(jb + gprOff[r]);
    for (int f = 0; f < 32; f++)
        if (fprOff[f] >= 0) regs.f[f].u64 = Read64(jb + fprOff[f]);
    regs.lr = Read32(jb + lrOff);
    if (crOff >= 0) ppc_set_cr(regs, Read32(jb + crOff));
    return true;
}

// longjmp(buf, val): setjmp(buf) returns again with val (1 for 0); either pair's longjmp
// (the buffer says which setjmp set it)
static void GameLongjmpImpl(PPCContext& ctx, GA which)
{
    uint32_t buf = (ctx.r[3] + 7) & ~7u;
    uint32_t val = ctx.r[4] ? ctx.r[4] : 1;
    auto it = s_gameJmpBufs.find(buf);
    if (it == s_gameJmpBufs.end() || !it->second.host)
        FATAL("game longjmp to {:08x}: no setjmp of the recompiled code set it", buf);
    const GameJmpBuf& rec = it->second;
    if (rec.thread != g_curThread) FATAL("game longjmp to {:08x}: set by another thread", buf);
    // A task system that starts a task by setjmp(its buffer) and then writes a new stack and
    // entry into the buffer (One Piece: Pirates' Carnival: setjmp at 800747AC, then the buffer's
    // r1 = the task's stack top and LR = 80074980, its entry): the longjmp to it goes to that
    // entry on that stack, not back to the setjmp, whose host frame is long gone by then (it
    // jumped to a host address of 0). Such a task starts on a fiber of its own, as a stack
    // jump does (GameStackJump); the buffer isn't this setjmp's any more.
    PPCContext now = ctx;
    if (LoadGameJmpBuf(GameAddr(which), ctx.r[3], now) && (now.lr != rec.regs.lr || now.r[1] != rec.regs.r[1]))
    {
        static int logged = 0;
        if (logged++ < 3)
            LOG_INFO("game longjmp {:08x}: the buffer now starts a task (entry {:08x}, sp {:08x}; setjmp left {:08x}, {:08x}): "
                     "it runs on a host fiber of its own", buf, now.lr, now.r[1], rec.regs.lr, rec.regs.r[1]);
        now.r[3] = val;
        void* holder = rec.fiber;
        s_gameJmpBufs.erase(it);
        if (--s_fiberJmpBufs[holder] <= 0)
        {
            s_fiberJmpBufs.erase(holder);
            if (holder != g_curThread->fiber) s_leftFibers.push_back(holder);   // (nothing can resume it now)
        }
        void* f = Fiber_Create(GUEST_THREAD_STACK_SIZE, StackJumpFiberProc, new PPCContext(now));
        if (!f) FATAL("no fiber (own stack) from the host for the game task entered at {:08x}: the program must stop", now.lr);
        LeaveGameFiber(ctx, f);
    }
    PPCContext regs = rec.regs;
    regs.r[3] = val;
    static int logLeft = getenv("RECOMP_GAME_JMP_LOG") ? 200 : 0;
    if (logLeft > 0 && logLeft--)
        LOG_INFO("game longjmp {:08x} (lr {:08x}): to fiber {} from {}, host {} [{} {} {}], resumes at lr {:08x} sp {:08x}", buf, ctx.lr,
                 rec.fiber, g_curThread->fiber, (void*)rec.host, rec.host[0], rec.host[1], rec.host[2], regs.lr, regs.r[1]);
    if (rec.fiber == g_curThread->fiber)
    {
        ctx = regs;
        GAME_LONGJMP(rec.host);
    }
    s_pendingLongjmps[rec.fiber] = PendingLongjmp{ rec.host, regs };
    LeaveGameFiber(ctx, rec.fiber);
}

PPC_OVERRIDE(GameLongjmp) { GameLongjmpImpl(ctx, GA::GameLongjmp); }
PPC_OVERRIDE(GameLongjmp2) { GameLongjmpImpl(ctx, GA::GameLongjmp2); }

PPC_OVERRIDE(GameStackJump)
{
    // The game starts a task on a stack of its own (r1) at the LR it loaded: a new fiber runs
    // it, with these registers
    static bool logged = false;
    if (!logged)
    {
        logged = true;
        LOG_INFO("game stack jump: the game starts tasks on stacks of its own (first: entry {:08x}, stack {:08x})", ctx.lr, ctx.r[1]);
    }
    void* f = Fiber_Create(GUEST_THREAD_STACK_SIZE, StackJumpFiberProc, new PPCContext(ctx));
    if (!f) FATAL("no fiber (own stack) from the host for the game task entered at {:08x}: the program must stop", ctx.lr);
    LeaveGameFiber(ctx, f);
}

// ---- A game's own task switch, found by its code (tools/recomp.py FuncGen.switch_kind: r1
// loaded from memory through another register, then blr or bctr): Pokemon Colosseum's
// coroutines, Hot Wheels: World Race starting its tasks. Each guest stack is a host fiber.
// The fiber that switches away is parked under the two places it can be resumed at: right
// after the switch (its r1 before the load, the next instruction: a bctr's way back), and
// returning from the function that switched (r1 and LR it was entered with: a yield called
// like any function, which the other side resumes by jumping to the LR it saved). A switch to
// (r1, target) resumes the fiber parked there, else starts a new one at target.
namespace
{
struct SwitchPark
{
    void* fiber;
    GuestThread* thread;
    uint32_t sp1, pc1;    // after the switch (pc1 0: a blr, nothing after it)
    uint32_t sp2, pc2;    // returning from the function
    PPCStackSwitch* sw;   // its record, on that fiber's stack: `how` it was resumed
};
struct SwitchStart
{
    PPCContext regs;
    uint32_t entry, lr;
};
}
static std::vector<SwitchPark> s_switchParks;

void Threads_StackSwitchReset() { s_switchParks.clear(); }

static void* SwitchTarget(PPCContext& ctx, uint32_t target, uint32_t lr, bool create);

// A new task's fiber from a switch: runs its entry; one that returns goes to whatever is
// parked at (r1, the LR it started with), as its return would on the console
static void StackSwitchFiberProc(void* param)
{
    SwitchStart* start = (SwitchStart*)param;
    GuestThread* self = g_curThread;   // (all of a thread's tasks run as this guest thread)
    PPCContext& c = self->ctx;
    c = start->regs;
    uint32_t entry = start->entry, lr = start->lr;
    delete start;
    FreeLeftFibers(self->fiber);
    c.lr = lr;
    ppc_call_indirect(c, g_base, entry);
    // where its blr went: the LR it started with, for a function entered at its start, which
    // saves it and puts it back. Code entered inside a function returns to that function's
    // caller instead, whose address its epilogue loads from the frame: Angry Birds Trilogy
    // throws to a catch block (8016cdd4) with a longjmp-like jump, and the block returns from
    // the function it is in. The interpreter followed that return by itself; a piece compiled
    // while playing (hot_code.h) returns here, and going back to the start LR ran the catch
    // block a second time, on its caller's registers, which stopped the game (its stack
    // pointer read as 0).
    lr = c.lr;
    // returned: to its LR on its stack, as on the console. A task parked there is resumed;
    // else the code there runs on this stack, as the return would go on (Pokemon Colosseum: a
    // finished coroutine returns into its exit routine, which switches back to the
    // scheduler). That code is entered with the same LR, as the blr leaves it, so code that
    // returns again goes there again: a task started by a blr (its LR is its own entry: the
    // switch jumped through LR) starts over when it returns, as on the console. Angry Birds
    // Trilogy's tasks do (RECOMPARCH-N: before, a task started by a blr was given LR 0 and its
    // return stopped the game with "returned to 00000000").
    void* me = self->fiber;
    void* to = nullptr;
    for (;;)
    {
        to = lr ? SwitchTarget(c, lr, 0, false) : nullptr;
        if (to || !lr) break;
        c.lr = lr;
        ppc_call_indirect(c, g_base, lr);
        lr = c.lr;   // (its blr's: the same place again for code that returns where it began)
    }
    if (!to) FATAL("game task (entry {:08x}) returned to {:08x} (sp {:08x}), where nothing waits", entry, lr, c.r[1]);
    s_leftFibers.push_back(me);   // (finished: freed by the next switch)
    self->fiber = to;
    SwitchFiber(to);
    FATAL("finished game task fiber resumed");
}

// The fiber parked at (r1, target), taken out of the list (and told how it is resumed);
// else, with `create`, a new one starting at target with LR `lr`; else null.
static void* SwitchTarget(PPCContext& ctx, uint32_t target, uint32_t lr, bool create)
{
    uint32_t sp = ctx.r[1];
    for (size_t i = s_switchParks.size(); i-- > 0;)
    {
        SwitchPark& p = s_switchParks[i];
        if (p.thread != g_curThread) continue;
        bool after = p.pc1 && p.sp1 == sp && p.pc1 == target, ret = p.sp2 == sp && p.pc2 == target;
        if (!after && !ret) continue;
        p.sw->how = after ? 0 : 1;
        void* f = p.fiber;
        s_switchParks.erase(s_switchParks.begin() + i);
        return f;
    }
    if (!create) return nullptr;
    void* f = Fiber_Create(GUEST_THREAD_STACK_SIZE, StackSwitchFiberProc, new SwitchStart{ ctx, target, lr });
    if (!f) FATAL("no fiber (own stack) from the host for the game task entered at {:08x}: the program must stop", target);
    return f;
}

PPC_OVERRIDE(GameStackSwitch)
{
    // The recompiled switch hands over its record (PPC_STACK_SWITCH): the mark in r0 and the
    // record's address in f0, whose own values the record keeps
    if (ctx.r[0] != PPC_STACK_SWITCH_MARK) FATAL("game stack switch without its record (r0 {:08x}, lr {:08x})", ctx.r[0], ctx.lr);
    PPCStackSwitch* sw = (PPCStackSwitch*)(uintptr_t)ctx.f[0].u64;
    ctx.r[0] = sw->r0;
    ctx.f[0].u64 = sw->f0;
    static int logLeft = getenv("RECOMP_GAME_JMP_LOG") ? 200 : 1;
    if (logLeft > 0 && logLeft--)
        LOG_INFO("game stack switch to {:08x} on stack {:08x} (from stack {:08x}, next {:08x}; entered with sp {:08x} lr {:08x})",
                 sw->target, ctx.r[1], sw->oldSp, sw->nextPc, sw->entrySp, sw->entryLr);
    GuestThread* const self = g_curThread;
    // the fiber that goes on there: one parked at (r1, target), or a new one
    void* target = SwitchTarget(ctx, sw->target, ctx.lr, true);
    // this fiber is parked at the two places it can be resumed at
    void* me = self->fiber;
    s_switchParks.push_back(SwitchPark{ me, self, sw->oldSp, sw->nextPc, sw->entrySp, sw->entryLr, sw });
    if (s_switchParks.size() > 4096) s_switchParks.erase(s_switchParks.begin());   // (the oldest go)
    self->fiber = target;
    SwitchFiber(target);
    // resumed: fibers that finished meanwhile go, and so do this one's other park entries
    FreeLeftFibers(me);
    std::erase_if(s_switchParks, [&](const SwitchPark& p) { return p.fiber == me; });
    // resumed by a longjmp to a buffer this fiber set: it is done here
    auto it = s_pendingLongjmps.find(me);
    if (it != s_pendingLongjmps.end())
    {
        PendingLongjmp p = it->second;
        s_pendingLongjmps.erase(it);
        ctx = p.regs;
        GAME_LONGJMP(p.host);
    }
}

// ------------------------------------------------------------- exceptions
// Exceptions taken so far, by the OS's number (the watchdog reports them)
uint64_t g_excCount[16] = {};

// A game that put its own code in an exception vector (0x80000000 + 0x100 * (exception + 1))
// instead of the OS's: the paging games' DSI handlers (TimeSplitters: Future Perfect copies
// 256 bytes of its main.dol to 0x80000300). The OS's own vector (it jumps through the
// handler table) goes through the table as before. Only the page faults (DSI 2, ISI 3) and
// the decrementer (8: NFS Most Wanted's timer) look; the other vectors always go through
// the OS's table. Returns the address to run: 0 for the OS's vector, the target of a branch
// put over the vector's start, or the vector itself (run in the interpreter).
static uint32_t GameVector(uint32_t exc)
{
    if (exc != 2 && exc != 3 && exc != 8) return 0;
    uint32_t vec = 0x80000000u + 0x100 * (exc + 1);   // the OS numbers them from 0x100 (reset)
    // the vector's first 32 instructions: what it was last time decides it (an OS vector and
    // a game's can share their first several instructions)
    uint32_t w[32];
    for (int i = 0; i < 32; i++) w[i] = Read32(vec + 4 * i);
    if (w[0] == 0) return 0;
    static uint32_t cachedWords[16][32], cached[16];
    static bool known[16];
    if (known[exc] && !memcmp(w, cachedWords[exc], sizeof(w))) return cached[exc];
    known[exc] = true;
    memcpy(cachedWords[exc], w, sizeof(w));
    cached[exc] = 0;
    // The OS's vector saves a few registers and jumps through its handler table
    // (lwz rX,0x3000(rY): OSExceptionTable at 0x80003000). A game's own vector doesn't:
    // NFS Most Wanted's decrementer vector starts like the OS's but jumps to its own code.
    // The vector ends at an rfi that no branch skips: the OS's has an rfi before its table
    // lookup too (for an unrecoverable exception), jumped over by a bne. What follows the end
    // is left over (EA's 0x88-byte copy leaves the rest of the OS's vector behind it).
    // (A branch over the first instruction makes it the game's whatever follows: checked
    // below, before this scan, which would find the OS's lookup left behind it.)
    if ((w[0] & 0xFC000003) == 0x48000000)
    {
        // a branch put over the vector's first instruction (Call of Duty 2: b to its handler,
        // which starts in the middle of a function)
        int32_t disp = (int32_t)(w[0] << 6) >> 6;
        cached[exc] = vec + (uint32_t)(disp & ~3);
        LOG_INFO("exception {}: the game's vector branches to {:08x}{}", exc, cached[exc],
                 ppc_lookup(cached[exc]) ? "" : " (not recompiled: interpreted)");
        return cached[exc];
    }
    uint32_t skipTo = 0;   // the furthest a conditional branch so far jumps to
    uint32_t len = 64;     // the vector's instructions, up to its end
    bool leaves = false;   // a relative branch out of the vector (means something else when moved)
    for (uint32_t i = 0; i < 64; i++)
    {
        uint32_t ins = Read32(vec + 4 * i), op = ins >> 26, here = vec + 4 * i;
        if ((ins & 0xFC00FFFF) == 0x80003000) return 0;   // the OS's vector
        uint32_t target = 0;
        if (op == 16 && !(ins & 2)) target = here + (uint32_t)(int32_t)(int16_t)(ins & 0xFFFC);   // bc
        if (op == 18 && !(ins & 2)) target = here + (uint32_t)((int32_t)(ins << 6) >> 6 & ~3);    // b
        if (op == 16 && target) skipTo = std::max(skipTo, target);
        if (target && (target < vec || target >= vec + 0x100)) leaves = true;
        if (ins == 0x4C000064 && skipTo <= here) { len = i + 1; break; }   // rfi: the vector's end
    }
    // Its original in main.dol, recompiled, when the copy is the same code: the same
    // instructions up to its end and no relative branch out of it (one would go somewhere
    // else from the copy's address). Otherwise the copy runs where it is, interpreted.
    if (!leaves)
        for (uint32_t a = 0x80003100; a + 4 * len <= 0x80000000u + MEM1_SIZE; a += 4)
        {
            if (Read32(a) != w[0]) continue;
            bool same = true;
            for (uint32_t i = 1; i < len && same; i++) same = Read32(a + 4 * i) == Read32(vec + 4 * i);
            if (same && ppc_lookup(a))
            {
                LOG_INFO("exception {}: the game's own vector, recompiled at {:08x}", exc, a);
                return cached[exc] = a;
            }
        }
    LOG_INFO("exception {}: the game's own vector ({:08x} {:08x} ...) runs in the interpreter", exc, w[0], w[1]);
    return cached[exc] = vec;
}

// The guest's time as the running code sees it. Outside interrupt handlers it is the clock. In a
// handler it is the time the interrupt was taken plus the processor time used since: a console's
// handler is over in microseconds, so nothing that comes due milliseconds later can interrupt it.
// Here the host may take the processor away in the middle of one, on a busy PC for longer than an
// audio tick (5 ms). By the clock the next tick was then due inside the handler of the last one,
// and where the game switches interrupts on in there (MusyX's audio callback, Star Fox
// Adventures' movie sound) it nested, eight deep in the end ("exception nesting too deep"), each
// level a stack frame that isn't there on a 4 KB stack. What comes due meanwhile is taken once the
// handler is done: the timer thread asks again every half millisecond (scheduler.cpp).
// (The OS's idle loop can run inside a handler, when that one's end finds no thread to run: it
// waits for whatever comes next, so the clock counts there.)
static uint64_t GuestTimeHere(const GuestThread* t, const PPCContext& ctx)
{
    const uint64_t now = Timebase_Now();
    if (!t || t->irqDepth == 0) return now;
    if (Read32(LOWMEM_RUNNING_THREAD_PTR) == 0 && s_idleLr != 0 && ctx.lr == s_idleLr) return now;
    const int level = t->irqDepth - 1;
    const uint64_t usedNs = Platform_ThreadCpuNs() - t->irqCpuNs[level];
    return std::min(now, t->irqTb[level] + (uint64_t)((double)usedNs * (double)TB_FREQ / 1e9));
}

// Runs the game's own vector for exc if it has one (GameVector); false if it hasn't. srr0:
// the address the exception is about (an ISI's), or 0 for the interrupted code's return
// address; srr1Bits: the cause bits the hardware puts in SRR1 (an ISI's "no page"); vecRet:
// where the vector's rfi goes back to end it, if not the interrupted code's return address (a
// floating-point program exception: the instruction after the one that raised it)
static bool TakeGameVector(PPCContext& ctx, uint8_t* base, uint32_t exc, uint32_t srr0, uint32_t srr1Bits,
                           uint32_t vecRet = 0)
{
    uint32_t vector = GameVector(exc);
    if (!vector) return false;
    // the game's vector code runs like the hardware starts it: interrupted address and MSR
    // in SRR0/SRR1, then real mode (translation, interrupts off). It returns with rfi to the
    // return address (cpu.cpp ppc_rfi: srr0 == lr returns here).
    GuestThread* t = g_curThread;
    PPCContext saved = ctx;
    const uint64_t takenAt = GuestTimeHere(t, ctx);
    int depth = t->irqDepth++;
    if (depth >= 8) FATAL("exception nesting too deep");
    ctx.srr0 = srr0 ? srr0 : saved.lr;
    ctx.srr1 = (saved.msr & 0x87C0FFFF) | srr1Bits;
    // A vector that saves the registers in the OS's current context and ends in the OS's
    // way (OSLoadContext of that context; NFS Most Wanted's) returns here like an OS
    // handler does: the OSLoadContext override jumps back.
    // Only the decrementer's: the page-fault vectors return with their own rfi, and a pager
    // that saves and loads the current context for itself (Star Wars: The Clone Wars) must
    // not be cut short by that.
    uint32_t context = exc == 8 ? Read32(LOWMEM_RUNNING_CONTEXT_PTR) : 0;
    if (context && !s_contextOwners.count(context))
    {
        s_contextOwners[context] = t;
        t->osContext = context;
    }
    jmp_buf jb;
    t->irqCtx[depth] = context;
    t->irqJmp[depth] = &jb;
    t->irqExc[depth] = (uint8_t)exc;   // (which exception this level is: hw/mmio.cpp InIrq)
    t->irqTb[depth] = takenAt;
    t->irqCpuNs[depth] = Platform_ThreadCpuNs();
    // its rfi back to the interrupted code ends it, whatever lr holds by then (the vector's
    // code and the handlers it calls change lr): Threads_VectorReturn
    t->irqVecRet[depth] = Cpu_CodeAddr(vecRet ? vecRet : saved.lr);
    if (setjmp(jb) == 0)
    {
        ctx.msr &= ~(MSR_EE | 0x4000 /*PR*/ | 0x0400 /*SE*/ | 0x0100 /*FE1*/ | 0x0800 /*FE0*/ | 0x30 /*IR, DR*/);
        if (PPCFunc f = ppc_lookup(vector))
            f(ctx, base);
        else
            Interp_RunVector(ctx, base, vector);   // the copy itself, or a branch into a function
    }
    t->irqDepth = depth;   // (also after a longjmp out of the handler)
    if (exc == 8)
    {
        // the decrementer: its handler may switch threads (OSLoadContext of another one, and
        // an rfi there), which the host thread can't follow, so this thread goes on as it was.
        // Only the segment registers stay as the vector left them (they aren't a thread's)
        uint32_t sr[16];
        memcpy(sr, ctx.sr, sizeof sr);
        ctx = saved;
        memcpy(ctx.sr, sr, sizeof sr);
    }
    else if ((ctx.msr & 0x30) != 0x30)
        // a DSI or ISI: the registers are what the vector left, as on the hardware (an rfi
        // only restores the address and the MSR; the vector restores the rest itself, and a
        // handler can answer in them). The MSR comes back from SRR1 with the rfi; a vector
        // that went back with a branch instead still has translation off: its old MSR
        ctx.msr = saved.msr;
    return true;
}

void Threads_VectorReturn(uint32_t target)
{
    GuestThread* t = g_curThread;
    if (t->irqDepth > 0 && t->irqVecRet[t->irqDepth - 1] && target == t->irqVecRet[t->irqDepth - 1])
        longjmp(*t->irqJmp[t->irqDepth - 1], 1);
}

// A call to an address with no code (an ISI on the hardware): Star Wars: The Clone Wars calls
// address 1 on purpose, right after putting its own code in the ISI vector, whose handler
// does the work and returns to the caller. True if the game had a vector for it.
bool Threads_TakeISI(PPCContext& ctx, uint8_t* base, uint32_t addr)
{
    g_excCount[3]++;
    return TakeGameVector(ctx, base, 3, addr, 0x40000000);
}

// The recompiled function for an OS exception handler, or null when there is none.
// OSDefaultExceptionHandler, which the SDK leaves in the table for a DSI until the game
// installs its own (reached through OSSetErrorHandler), is installed at its second word: the
// first is a nop, and the recompiled function begins at that nop. Running it from there is
// the same thing, since the nop does nothing.
static PPCFunc HandlerFunction(uint32_t handler)
{
    if (PPCFunc direct = ppc_lookup(handler)) return direct;
    constexpr uint32_t kPpcNop = 0x60000000;   // ori r0, r0, 0
    const uint32_t before = handler - 4;
    return Read32(before) == kPpcNop ? ppc_lookup(before) : nullptr;
}

// at: 0 for an interrupt (the interrupted code goes on afterwards as it was), or the address of
// the instruction that raised the exception (a floating-point program exception, with
// srr1Bits its cause bits in SRR1): the handler then works on the registers (the OS's handler
// on the current context, which the game's error handler gets), and they are taken back
// afterwards, with *back set to where it returns to (the context's SRR0). takenAt: the guest's
// time when it was taken (0: now)
static void EnterExceptionHandler(PPCContext& ctx, uint8_t* base, uint32_t exc, uint32_t at = 0, uint32_t srr1Bits = 0,
                          uint32_t* back = nullptr, uint64_t takenAt = 0)
{
    g_guestEvents++;
    g_excCount[exc & 15]++;
    GuestThread* t = g_curThread;
    if (TakeGameVector(ctx, base, exc, at, srr1Bits, at ? at + 4 : 0))
    {
        // (a game's own vector: its rfi to the next instruction ended it; registers as it left them)
        if (back) *back = at + 4;
        return;
    }
    // OSExceptionTable is the SDK's pointer to the handler table, which its OS always puts at
    // 0x80003000 (OSPhysicalToCached(0x3000)). A recipe made on the player's PC may not have
    // found the pointer (Batman: Vengeance): use that address then, not low memory at 0
    // (which holds the disc ID: "GBVE" was taken for a handler table and the game crashed).
    uint32_t tableAddr = GameAddr(GA::OSExceptionTable);
    uint32_t table = tableAddr ? Read32(tableAddr) : 0x80003000;
    // (once another program runs, its memory holds something else there: Zelda: Collector's
    // Edition's exec loader; its own OS keeps the table at 0x80003000 too). Any address inside
    // MEM1 is used as it is: a table that starts in MEM1's last bytes still reads mapped memory
    // (MEM1's mapping goes on past its end)
    if (table < 0x80000000u || table >= 0x80000000u + MEM1_SIZE) table = 0x80003000;
    // The OS saves the interrupted registers into its current context and passes that context
    // to the table's handler, so both have to exist before anything can be entered.
    const uint32_t context = Read32(LOWMEM_RUNNING_CONTEXT_PTR);
    const uint32_t handler = Read32(table + exc * 4);
    const char* const skipWhy = handler == 0 ? "the OS has no handler installed for it"
                              : context == 0 ? "the OS has no current context to save into"
                                             : nullptr;
    if (skipWhy)
    {
        // An interrupt that stays pending comes straight back on the next check, so this
        // would repeat endlessly: report the first one only.
        static bool s_skipReported = false;
        if (!s_skipReported)
        {
            s_skipReported = true;
            LOG_WARN("skipping exception {}: {} (handler {:08x} from table {:08x}, context {:08x}, "
                     "nesting {}, lr {:08x})", exc, skipWhy, handler, table, context, t->irqDepth, ctx.lr);
        }
        // For a program exception, carry on at the instruction after the one that raised it.
        if (back) *back = at + 4;
        return;
    }
    const int depth = t->irqDepth;
    if (depth >= 8)
    {
        std::string levels;   // (each level's exception, and the context it interrupted)
        for (int i = 0; i < depth; i++) levels += std::format(" {}@{:08x}", t->irqExc[i], t->irqCtx[i]);
        FATAL("exception nesting too deep (exception {}, lr {:08x}, stack {:08x}; inside{})", exc, ctx.lr, ctx.r[1], levels);
    }
    if (!takenAt) takenAt = GuestTimeHere(t, ctx);
    const PPCContext saved = ctx;   // (the interrupted code's registers)
    // where the interrupted code goes on: its return address for recompiled code (it checks
    // for interrupts between calls), the next instruction for interpreted code
    extern uint32_t g_irqInterpResume;
    uint32_t resume = g_irqInterpResume ? g_irqInterpResume : saved.lr;
    if (at) resume = at;   // (a program exception: SRR0 is the instruction that raised it)
    else g_irqInterpResume = 0;
    // the OS's current context is this thread's: a thread interrupted before it ever went
    // through OSSaveContext (a GameCube game's main thread can be) is bound to it here, so
    // a later OSLoadContext of it resumes this fiber instead of starting a new one
    if (!s_contextOwners.count(context))
    {
        s_contextOwners[context] = t;
        t->osContext = context;
    }
    ContextBlockFromRegisters(ctx, context, resume);
    // (the cause bits, which the OS's vector saves with SRR1: the SDK's handler tells a
    // floating-point exception by SRR1 bit 11 in the context)
    if (srr1Bits) Write32(context + 0x19C, saved.msr | srr1Bits);
    // A floating-point exception comes from an instruction that ran with the FPU, which on the
    // hardware means the thread owns it: the SDK's FPU-unavailable handler made its context
    // __OSFPUContext (0x800000D8) before any floating-point instruction could run. Ours never
    // runs (the FPU is always on), so it says so here. The SDK's handler
    // (__OSUnhandledException) calls the game's floating-point error handler only for the
    // context that owns the FPU; for any other it just goes back to the instruction, which on
    // the hardware first takes the FPU-unavailable exception and then raises this one again.
    if (at) Write32(0x800000D8, context);
    // saved by an exception (the OS's handlers look at it), cleared when the handler loads it
    Write16(context + 0x1A2, Read16(context + 0x1A2) | 2);
    // a new level: its context, and where OSLoadContext of it comes back to
    jmp_buf jb;
    t->irqCtx[depth] = context;
    t->irqJmp[depth] = &jb;
    t->irqDepth = depth + 1;
    t->irqVecRet[depth] = 0;   // (the OS's handler returns through OSLoadContext)
    t->irqExc[depth] = (uint8_t)exc;   // (which exception this level is: hw/mmio.cpp InIrq)
    t->irqTb[depth] = takenAt;
    t->irqCpuNs[depth] = Platform_ThreadCpuNs();
    if (setjmp(jb) == 0)
    {
        // What the processor itself does on taking an exception. SRR1 gets the MSR the
        // interrupted code ran with, plus any cause bits; SRR0 gets the address to go back to.
        // The handler then runs with external interrupts, user mode, single-step tracing and
        // both FP exception-mode bits turned off.
        constexpr uint32_t kMsrClearedOnEntry = MSR_EE | 0x4000u /*PR*/ | 0x0400u /*SE*/ |
                                                0x0800u /*FE0*/ | 0x0100u /*FE1*/;
        ctx.srr1 = saved.msr | srr1Bits;
        ctx.srr0 = resume;
        ctx.msr &= ~kMsrClearedOnEntry;
        // The OS's handlers take (exception number, context) as their two arguments.
        ctx.r[4] = context;
        ctx.r[3] = exc;
        PPCFunc f = HandlerFunction(handler);
        // No recompiled function: the handler lives in code loaded at run time (the exec
        // loader execD.img of Zelda: Collector's Edition fills the table with its own OS's
        // handlers), so the interpreter runs it. As for a game's own vector, the exception is
        // over once its rfi returns to the interrupted code (Threads_VectorReturn).
        if (f) f(ctx, base);
        else
        {
            t->irqVecRet[depth] = Cpu_CodeAddr(resume);
            ppc_call_indirect(ctx, base, handler);
        }
    }
    t->irqDepth = depth;
    if (!back)
    {
        ctx = saved;   // an interrupt: the interrupted code goes on as it was
        return;
    }
    // A program exception: the OS's handler returns with OSLoadContext of the context it worked
    // on, so the registers are what it left there (the game's error handler may fix them up),
    // and so is the address it goes back to (SRR0: the game's handler moves it past the
    // instruction). The FPSCR is the live one: the SDK clears the exception bits with mtfsf
    // after calling the game's handler (OSError.c __OSUnhandledException). The FP registers
    // are the ones from before: on the hardware the SDK saved them (OSSaveFPUContext) and the
    // thread gets them back as it was, whatever the handler (OSReport...) did to them.
    const uint32_t fpscr = ctx.fpscr;
    RegistersFromContextBlock(ctx, context);
    for (int i = 0; i < 32; i++) ctx.f[i] = saved.f[i];
    for (int i = 0; i < 8; i++) ctx.gqr[i] = saved.gqr[i];
    ctx.fpscr = fpscr;
    ctx.msr = saved.msr;
    ctx.srr0 = saved.srr0;
    ctx.srr1 = saved.srr1;
    *back = Read32(context + 0x198);
}

// A floating-point program exception at the instruction at pc (cpu/cpu.cpp
// FpProgramException): the game's handler runs now; returns where it goes back to
uint32_t Threads_TakeFpException(PPCContext& ctx, uint8_t* base, uint32_t pc)
{
    uint32_t back = pc + 4;
    // (the program exception is the OS's number 6, vector 0x700; 7 is FPU unavailable, 0x800)
    EnterExceptionHandler(ctx, base, 6, pc, 0x00100000 /*SRR1 bit 11: floating-point enabled exception*/, &back);
    return back;
}

// An exception the CPU code raises itself (a DSI from the paging games' address
// translation, cpu/cpu.cpp ppc_mmu_translate): the game's handler runs now, and returns here.
void Threads_TakeException(PPCContext& ctx, uint8_t* base, uint32_t exceptionNumber)
{
    EnterExceptionHandler(ctx, base, exceptionNumber);
}

// Interrupt-check state. Raised when an interrupt shows up while the guest has external
// interrupts masked; and the time-base value at which the latest check began.
bool g_irqDeferred{ false };
std::atomic<uint64_t> g_lastIrqCheckTb{};
// Defined elsewhere: the OS thread a function comparison is running on (0 when none is)
extern uint32_t g_diffThread;
// Also elsewhere: the Wii Remote poll for remotes connecting or leaving, and the CPU module's
// pause point, which holds the game thread for as long as a pause is wanted
void WPAD_PollConnections(PPCContext& ctx, uint8_t* base);
void Cpu_PauseIfRequested();

// The guest's interrupt check: runs due events, then delivers the processor interface's
// interrupt or the decrementer's until neither is left (or interrupts are off).
extern "C" void ppc_check_irq(PPCContext& ctx, uint8_t* base)
{
    // RECOMP_TEST_IRQ_STALL=<ms> (a test aid): the game thread loses the processor that long once in
    // each interrupt handler that switches interrupts on, as it can on a busy PC
    static const int stallMs = [] { const char* e = getenv("RECOMP_TEST_IRQ_STALL"); return e ? atoi(e) : 0; }();
    if (stallMs > 0 && g_curThread)
    {
        static int stalledAt = 0;   // (the deepest level that had its delay)
        const int level = g_curThread->irqDepth;
        if (level > stalledAt && (ctx.msr & MSR_EE)) Platform_SleepMs((uint32_t)stallMs);
        if (level == 0 || (ctx.msr & MSR_EE)) stalledAt = level;
    }

    // a thread under comparison must not be disturbed
    if (g_diffThread != 0 && g_diffThread == Read32(LOWMEM_RUNNING_THREAD_PTR)) return;
    // Events are run only up to the time this check began. The guest's time stands still while
    // the handlers run here, so an event that falls due meanwhile (a disc read finishing while
    // the audio interrupt's handler mixes a frame) waits for the guest's next check, as it would
    // after the few instructions between two checks on a console. Taken in the same call, its
    // handler ran before the game had done what comes right after starting the request: Call of
    // Duty 2: Big Red One marks a disc read as under way only after DVDReadAsyncPrio returns,
    // and the completion, taken first, was lost (the game froze at its intro movies).
    // (Inside a handler with interrupts on, the time is the handler's own: GuestTimeHere.)
    const uint64_t entryTime = GuestTimeHere(g_curThread, ctx);
    g_lastIrqCheckTb.store(Timebase_Now(), std::memory_order_relaxed);

    // Time spent here is not the thread's own running time: the outermost check of the thread
    // that was current on entry measures it, whatever thread is current when it leaves
    struct CheckTimeAccounting
    {
        GuestThread* const thread;
        explicit CheckTimeAccounting(GuestThread* current) : thread(current)
        {
            if (thread && thread->checkDepth++ == 0) thread->checkStart = RawRunNs(thread);
        }
        ~CheckTimeAccounting()
        {
            if (thread && --thread->checkDepth == 0) thread->checkNs += RawRunNs(thread) - thread->checkStart;
        }
    } accounting(g_curThread);

    Cpu_PauseIfRequested();

    static int stormWarnings = 0;
    static uint64_t decrementerExceptions = 0;
    static const bool idleLoopSleeps = getenv("RECOMP_NO_IDLE_LOOP_SLEEP") == nullptr;
    bool delivered = false;
    uint32_t passes = 0;
    for (;;)
    {
        if (++passes == 100000 && stormWarnings < 3)
        {
            stormWarnings++;
            LOG_WARN("interrupt storm: a single check went round 100000 times (processor interface: cause "
                     "{:08x}, mask {:08x}; audio DSP control {:04x}; video DI0 {:04x}, DI1 {:04x}; caller lr {:08x})",
                     PI_Read32(0), PI_Read32(4), DSP_Read16(0x0A), VI_Read16(0x30), VI_Read16(0x34), ctx.lr);
        }
        g_ppcIrqPending = 0;
        // Normally only what was due when the check began runs. Once this call has delivered an
        // exception and the processor interface still asks, the whole queue goes (its handler
        // may be waiting on one of those events). That is an interrupt only time clears, such as
        // the command FIFO's high watermark until the GPU has drained it: Rogue Squadron III,
        // which draws on its own thread, took it forever otherwise.
        uint64_t eventLimit = entryTime;
        if (delivered && HW_PIInterruptPending()) eventLimit = GuestTimeHere(g_curThread, ctx);
        Sched_RunDue(eventLimit);

        const bool externalEnabled = (ctx.msr & MSR_EE) != 0;
        if (!externalEnabled)
        {
            // masked: noted so that the next thread switch raises the pending flag again
            // (g_irqDeferred is cleared only by the mtmsr that turns interrupts on, cpu.cpp.
            // Interrupts back on through an rfi or a context load leave it set, so the next
            // thread switch raises a check again: SwitchTo)
            const bool interruptWaiting = HW_PIInterruptPending() || Dec_Expired();
            if (interruptWaiting) g_irqDeferred = true;
            return;
        }
        if (HW_PIInterruptPending())
        {
            EnterExceptionHandler(ctx, base, EXC_EXTERNAL, 0, 0, nullptr, eventLimit);
            delivered = true;
            continue;
        }
        // (the decrementer too: due by the handler's time)
        const bool inHandler = g_curThread && g_curThread->irqDepth > 0;
        if (Dec_Expired() && (!inHandler || (int64_t)(eventLimit - Dec_Deadline(nullptr)) >= 0))
        {
            Dec_Ack();
            decrementerExceptions++;
            if (decrementerExceptions % 500000 == 0 && decrementerExceptions <= 1500000)
                LOG_WARN("decrementer exception number {}: last decrementer write {:08x} from lr {:08x}", decrementerExceptions,
                         g_lastDecWrite, g_lastDecWriteLr);
            EnterExceptionHandler(ctx, base, EXC_DECREMENTER, 0, 0, nullptr, eventLimit);
            delivered = true;
            continue;
        }
        WPAD_PollConnections(ctx, base);

        // The OS's idle loop (no OS thread current, reached from its usual call site): sleep
        // here until something is due. An interrupt that readies no thread would otherwise send
        // the guest straight back into that loop and keep a host core spinning.
        // (SelectThread spins on "while (RunQueueBits == 0);" with interrupts on. With the DSP at
        // the instruction level its event every 26 us kept bringing it here, and the idle loop
        // took 73% of the game thread: Super Mario Sunshine, Dec 10 2026. Sched_IdleWait runs due
        // events and skips idle time as Dolphin does.)
        // (The lr test: the idle loop calls nothing, so the link register is still where its
        // OSEnableInterrupts call returned to. Code before the OS has a thread also runs with
        // none current and must go on: Super Mario Sunshine never got past its boot otherwise.)
        const bool inOsIdleLoop = idleLoopSleeps && Read32(LOWMEM_RUNNING_THREAD_PTR) == 0 && g_curThread &&
                                  g_curThread->irqDepth == 0 && g_diffThread == 0 && s_idleLr != 0 && s_idleLr == ctx.lr &&
                                  !s_contextOwners.empty();
        if (inOsIdleLoop)
        {
            if (delivered)
            {
                // let the game look first: the exception may have readied a thread
                g_ppcIrqPending = 1;
                return;
            }
            Sched_IdleWait();
            Cpu_PauseIfRequested();
            if (g_ppcIrqPending)
            {
                passes = 0;
                continue;
            }
        }
        return;
    }
}

// Two things can want the CPU: an unmasked cause in the processor interface, or a decrementer
// that has counted down. Either one sets the flag that recompiled code checks between calls,
// and ends an idle wait early so the check runs now rather than after the sleep.
void Irq_Update()
{
    // (the processor interface is asked first: it is a plain read, the decrementer reads the clock)
    if (!HW_PIInterruptPending() && !Dec_Expired()) return;
    g_ppcIrqPending = 1;
    Sched_WakeIdle();
}

uint64_t Threads_RunNs(uint32_t osContext)
{
    auto it = s_contextOwners.find(osContext);
    // (a thread that never saved its context, such as a GameCube game's main thread, is not
    // bound to one: when it is the guest's current thread, it is the one running)
    const GuestThread* t = it != s_contextOwners.end() ? it->second
                         : osContext && Read32(LOWMEM_RUNNING_THREAD_PTR) == osContext ? g_curThread : nullptr;
    if (!t || t->dead || !t->fiber) return ~0ull;
    const uint64_t raw = RawRunNs(t);
    return raw - t->checkNs - (t->checkDepth > 0 ? raw - t->checkStart : 0);
}

void Threads_Init()
{
    s_firstThread.fiber = s_mainHostFiber = Fiber_FromThread();
    snprintf(s_firstThread.name, sizeof s_firstThread.name, "main");
    g_curThread = &s_firstThread;
    s_running = &s_firstThread;   // (it runs first)
    s_firstThread.runSince = Platform_ThreadCpuNs();
}

void Threads_RunMain(uint32_t entry)
{
    // the main thread starts as the boot code leaves the CPU: translation and the FPU on, its
    // stack below the top of MEM1
    PPCContext& c = s_firstThread.ctx;
    c = PPCContext{};
    c.msr = 0x2032;   // FP, IR, DR, RI
    c.r[1] = 0x816FFFF0;
    PPCFunc f = ppc_lookup(entry);
    if (!f) FATAL("the program's entry point {:08x} isn't recompiled", entry);
    LOG_INFO("starting the game at {:08x}", entry);
    f(c, g_base);
    FATAL("the game's entry point {:08x} returned", entry);
}
