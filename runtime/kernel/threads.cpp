// SPDX-License-Identifier: GPL-2.0-only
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
#include <iterator>
#include <cstring>

GuestThread* g_curThread = nullptr;
// The thread the program starts on (its fiber is the program's own thread)
static GuestThread s_mainThread;
// The guest thread each OSContext belongs to
static std::unordered_map<uint32_t, GuestThread*> s_byContext;
// Threads to free: their fibers are deleted at the next switch, from another fiber
static std::vector<GuestThread*> s_graveyard;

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
constexpr uint32_t ADDR_OS_CURRENT_THREAD = 0x800000E4;
constexpr uint32_t ADDR_OS_CURRENT_CONTEXT = 0x800000D4;
// Each guest thread's or task's host stack (reserved; the host commits what is used)
constexpr size_t FIBER_STACK = 256u << 20;

// Registers from a guest OSContext (its layout: GPRs, CR, LR, CTR, XER, FPRs, FPSCR, SRR0,
// SRR1, the GQRs and the paired singles' second halves); the MSR is the saved SRR1
static void LoadCtxFromGuest(PPCContext& ctx, uint32_t oc)
{
    for (int i = 0; i < 32; i++) ctx.r[i] = Read32(oc + 4 * i);
    ppc_set_cr(ctx, Read32(oc + 0x80));
    ctx.lr = Read32(oc + 0x84);
    ctx.ctr = Read32(oc + 0x88);
    ppc_set_xer(ctx, Read32(oc + 0x8C));
    for (int i = 0; i < 32; i++) ctx.f[i].u64 = Read64(oc + 0x90 + 8 * i);
    ctx.fpscr = Read32(oc + 0x194);
    ctx.srr0 = Read32(oc + 0x198);
    ctx.srr1 = Read32(oc + 0x19C);
    for (int i = 0; i < 8; i++) ctx.gqr[i] = Read32(oc + 0x1A4 + 4 * i);
    for (int i = 0; i < 32; i++)
    {
        const uint64_t bits = Read64(oc + 0x1C8 + 8 * i);
        memcpy(&ctx.f[i].ps1, &bits, sizeof bits);
    }
    ctx.msr = ctx.srr1;
}

// The integer state into a guest OSContext, as the OS's exception entry saves it, with srr0
// the address the thread resumes at (the FPRs are the OS's to save)
static void SaveCtxToGuest(PPCContext& ctx, uint32_t oc, uint32_t srr0)
{
    for (int i = 0; i < 32; i++) Write32(oc + 4 * i, ctx.r[i]);
    Write32(oc + 0x80, ppc_get_cr(ctx));
    Write32(oc + 0x84, ctx.lr);
    Write32(oc + 0x88, ctx.ctr);
    Write32(oc + 0x8C, ppc_get_xer(ctx));
    Write32(oc + 0x198, srr0);
    Write32(oc + 0x19C, ctx.msr);
}

extern bool g_irqDeferred;   // an interrupt waited while interrupts were off (ppc_check_irq)

// Switches to guest thread t; returns when something switches back to this one
static void SwitchTo(GuestThread* t)
{
    // (interrupts may be on in the thread switched to: an interrupt that was held back is
    // handed to it when it next checks)
    if (g_irqDeferred) g_ppcIrqPending = 1;
    GuestThread* self = g_curThread;
    g_curThread = t;
    SwitchFiber(t->fiber);
    // back on this thread: the threads that ended meanwhile are freed (not this one, whose
    // stack this is)
    g_curThread = self;
    for (GuestThread* g : s_graveyard)
        if (g != self)
        {
            if (g->fiber) Fiber_Delete(g->fiber);
            delete g;
        }
    std::erase_if(s_graveyard, [&](GuestThread* g) { return g != self; });
}

// A new guest thread's fiber: runs its entry, then the function its exit LR names
// (OSExitThread's path); returning past that is an error
static void ThreadStart(void* param)
{
    GuestThread* t = (GuestThread*)param;
    g_curThread = t;
    LOG_INFO("guest thread {:08x} starts at {:08x}, stack {:08x}", t->osContext, t->entry, t->ctx.r[1]);
    t->ctx.lr = t->exitLr;
    // (through the indirect call: code outside the recompiled image, such as the HOME menu
    // module, runs in the interpreter)
    ppc_call_indirect(t->ctx, g_base, t->entry);
    if (PPCFunc exitFn = t->exitLr ? ppc_lookup(t->exitLr) : nullptr) exitFn(t->ctx, g_base);
    FATAL("the guest thread of context {:08x} ran off its end: entered at {:08x}, and its exit routine {:08x} came back too",
          t->osContext, t->entry, t->exitLr);
}

// A guest thread for a context nobody runs yet: it starts with the context's registers, at
// its SRR0
static GuestThread* NewThreadFromContext(uint32_t oc)
{
    GuestThread* t = new GuestThread();
    LoadCtxFromGuest(t->ctx, oc);
    // the segment registers are the CPU's, not a thread's (zero until the game sets them)
    extern uint32_t g_cpuSr[16];
    extern bool g_cpuSrSet;
    if (g_cpuSrSet) memcpy(t->ctx.sr, g_cpuSr, sizeof t->ctx.sr);
    t->osContext = oc;
    t->entry = t->ctx.srr0;
    t->exitLr = t->ctx.lr;
    snprintf(t->name, sizeof t->name, "thread %08x", oc);
    t->fiber = Fiber_Create(FIBER_STACK, ThreadStart, t);
    if (!t->fiber) FATAL("no fiber (own stack) from the host for the guest thread of context {:08x}: the program must stop", oc);
    s_byContext[oc] = t;
    return t;
}

PPC_OVERRIDE(OSSaveContext)
{
    // OSSaveContext(context): the OS saves the running thread into context; that context is
    // this thread's from now on
    const uint32_t oc = ctx.r[3];
    PPC_ORIGINAL(OSSaveContext);
    GuestThread* self = g_curThread;
    auto it = s_byContext.find(oc);
    // (the thread it was bound to before is unbound)
    if (it != s_byContext.end() && it->second != self) it->second->osContext = 0;
    s_byContext[oc] = self;
    self->osContext = oc;
}

PPC_OVERRIDE(OSLoadContext)
{
    // OSLoadContext(context): the OS resumes the thread saved in context. Here that is a host
    // fiber switch to the thread the context belongs to
    const uint32_t oc = ctx.r[3];
    ctx.resumed = 0;
    GuestThread* self = g_curThread;
    const int depth = self->irqDepth;
    // (a) the end of an exception handler, loading the context it interrupted: back to where the
    // exception was taken. The "saved by exception" state bit is cleared as the OS's own exit
    // would: left set, the OS would later skip saving this thread
    if (depth > 0 && self->irqCtx[depth - 1] == oc)
    {
        Write16(oc + 0x1A2, Read16(oc + 0x1A2) & ~2);
        longjmp(*self->irqJmp[depth - 1], 1);
    }
    auto it = s_byContext.find(oc);
    GuestThread* target = it != s_byContext.end() ? it->second : nullptr;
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
    const uint32_t cur = Read32(ADDR_OS_CURRENT_THREAD);
    if (cur && cur != oc)
    {
        auto c = s_byContext.find(cur);
        if (c != s_byContext.end() && c->second == self)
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
    auto it = s_byContext.find(oc);
    if (it != s_byContext.end())
    {
        GuestThread* t = it->second;
        s_byContext.erase(it);
        if (t != g_curThread && t != &s_mainThread)
        {
            // A thread can sit under more than one context (OSSaveContext into a second one,
            // the coroutine rebind in OSLoadContext and an exception's binding all keep the
            // first). Once queued it is freed at the next switch, so every context still naming
            // it lets go of it now: a later OSLoadContext or OSSaveContext of one of them must
            // not reach freed memory, and an OSInitContext of one cannot queue it a second time.
            std::erase_if(s_byContext, [t](const auto& binding) { return binding.second == t; });
            t->dead = true;
            s_graveyard.push_back(t);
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
    if (Read32(ADDR_OS_CURRENT_THREAD) == 0 && g_curThread->irqDepth == 0)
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
// as the old ones. Left in s_byContext, OSLoadContext on such a context would switch to the
// old program's fiber. So every thread but the running one is forgotten (its fiber freed
// the next time a thread switches; the main thread's is static and simply never resumed),
// and the running one owns no context until the new program saves one into it.
void Threads_ProgramSwitched()
{
    size_t n = 0;
    for (auto& [oc, t] : s_byContext)
        if (t != g_curThread && t != &s_mainThread &&
            std::find(s_graveyard.begin(), s_graveyard.end(), t) == s_graveyard.end())
        {
            s_graveyard.push_back(t);
            n++;
        }
    s_byContext.clear();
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
        target = Fiber_Create(FIBER_STACK, FreshFiberProc, new FreshFiber{to, self});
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
        void* f = Fiber_Create(FIBER_STACK, StackJumpFiberProc, new PPCContext(now));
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
    void* f = Fiber_Create(FIBER_STACK, StackJumpFiberProc, new PPCContext(ctx));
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
    void* f = Fiber_Create(FIBER_STACK, StackSwitchFiberProc, new SwitchStart{ ctx, target, lr });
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
    GuestThread* self = g_curThread;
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
    uint32_t context = exc == 8 ? Read32(ADDR_OS_CURRENT_CONTEXT) : 0;
    if (context && !s_byContext.count(context))
    {
        s_byContext[context] = t;
        t->osContext = context;
    }
    jmp_buf jb;
    t->irqCtx[depth] = context;
    t->irqJmp[depth] = &jb;
    t->irqExc[depth] = (uint8_t)exc;   // (which exception this level is: hw/mmio.cpp InIrq)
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
// afterwards, with *back set to where it returns to (the context's SRR0)
static void TakeException(PPCContext& ctx, uint8_t* base, uint32_t exc, uint32_t at = 0, uint32_t srr1Bits = 0,
                          uint32_t* back = nullptr)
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
    const uint32_t context = Read32(ADDR_OS_CURRENT_CONTEXT);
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
    if (depth >= 8) FATAL("exception nesting too deep (exception {}, lr {:08x})", exc, ctx.lr);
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
    if (!s_byContext.count(context))
    {
        s_byContext[context] = t;
        t->osContext = context;
    }
    SaveCtxToGuest(ctx, context, resume);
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
    LoadCtxFromGuest(ctx, context);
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
    TakeException(ctx, base, 6, pc, 0x00100000 /*SRR1 bit 11: floating-point enabled exception*/, &back);
    return back;
}

// An exception the CPU code raises itself (a DSI from the paging games' address
// translation, cpu/cpu.cpp ppc_mmu_translate): the game's handler runs now, and returns here.
void Threads_TakeException(PPCContext& ctx, uint8_t* base, uint32_t exc) { TakeException(ctx, base, exc); }

// ------------------------------------------------------------- interrupt checks
// The recompiled code checks for interrupts between calls (PPC_CHECK_IRQ) when the flag is up
void Cpu_PauseIfRequested();   // cpu/cpu.cpp: waits while the game is paused
void WPAD_PollConnections(PPCContext& ctx, uint8_t* base);   // input/wpad_hle.cpp
std::atomic<uint64_t> g_lastIrqCheckTb{ 0 };   // last interrupt poll (RECOMP_IRQ_STALLS diagnostics)
// an interrupt came while the code had interrupts off: delivered once they are on again
bool g_irqDeferred = false;
extern uint32_t g_diffThread;   // cpu/diff_check.cpp: the guest thread whose check is running
extern "C" void ppc_check_irq(PPCContext& ctx, uint8_t* base)
{
    // (an interrupt waits while that thread runs a check, so both runs see the same; another
    // thread, which runs when the checked one waits for it, takes interrupts as usual)
    if (g_diffThread && Read32(ADDR_OS_CURRENT_THREAD) == g_diffThread) return;
    // The guest's time stands still while the handlers run here: an event that comes due
    // meanwhile (a disc read finishing while the audio interrupt's handler mixes a frame) waits
    // for the guest's next check, as it would after the few instructions between the two on a
    // console. Taken in the same call, its handler ran where the game had not yet done what
    // comes right after starting it: Call of Duty 2: Big Red One marks a disc read as under way
    // only after DVDReadAsyncPrio returns, and its completion, taken first, was lost (a freeze at
    // its intro movies)
    const uint64_t entryTb = Timebase_Now();
    g_lastIrqCheckTb.store(entryTb, std::memory_order_relaxed);
    // (this thread's time in its outermost check is not its own code's: Threads_RunNs. Per
    // thread, as a handler can switch threads, and the one switched to returns from a check
    // of its own; RawRunNs only counts the time the thread's own fiber ran)
    struct CheckScope
    {
        GuestThread* t;
        CheckScope(GuestThread* th) : t(th) { if (t && t->checkDepth++ == 0) t->checkStart = RawRunNs(t); }
        ~CheckScope() { if (t && --t->checkDepth == 0) t->checkNs += RawRunNs(t) - t->checkStart; }
    } checkScope(g_curThread);
    Cpu_PauseIfRequested();
    uint32_t taken = 0;   // interrupts delivered in this call: a stuck one shows as a storm
    bool delivered = false;   // an exception was taken in this call (the idle loop below)
    for (;;)
    {
        if (++taken == 100000)
        {
            static int storms = 0;
            if (storms++ < 3)
                LOG_WARN("interrupt storm: 100000 interrupts in a row; PI cause {:08x} mask {:08x}, DSP control {:04x}, "
                         "VI DI0 {:04x} DI1 {:04x}, lr {:08x}", PI_Read32(0x00), PI_Read32(0x04), DSP_Read16(0x0A),
                         VI_Read16(0x30), VI_Read16(0x34), ctx.lr);
        }
        g_ppcIrqPending = 0;
        // the events due by the time this check began run now
        // (unless an interrupt is still pending after its handler ran: one that only time
        // clears, such as the command FIFO's high watermark until the GPU has drained it; Rogue
        // Squadron III, which draws on its own thread, took it forever otherwise)
        Sched_RunDue(delivered && HW_PIInterruptPending() ? ~0ull : entryTb);
        // interrupts off: noted for when they are on again
        if (!(ctx.msr & MSR_EE))
        {
            if (Dec_Expired() || HW_PIInterruptPending()) g_irqDeferred = true;
            return;
        }
        // (g_irqDeferred stays set here: only the mtmsr that turns interrupts on clears it,
        // cpu.cpp. Interrupts back on through an rfi or a context load leave it set, so the next
        // thread switch raises a check again: SwitchTo)
        // the hardware's interrupt (PI), then the decrementer's
        if (HW_PIInterruptPending())
        {
            delivered = true;
            TakeException(ctx, base, EXC_EXTERNAL);
            continue;
        }
        if (Dec_Expired())
        {
            Dec_Ack();
            // a decrementer firing hundreds of thousands of times means the game keeps
            // setting it to (nearly) now: say what it last wrote and from where
            static uint64_t decs = 0;
            if (++decs % 500000 == 0 && decs <= 1500000)
                LOG_WARN("decrementer: {} exceptions so far; last set to {:08x} from {:08x}", decs, g_lastDecWrite,
                         g_lastDecWriteLr);
            TakeException(ctx, base, EXC_DECREMENTER);
            delivered = true;
            continue;
        }
        // Wii Remote connections reach the game from here, like the Bluetooth stack's alarm
        // (input/wpad_hle.cpp; nothing to do before WPADInit or on a GameCube)
        WPAD_PollConnections(ctx, base);
        // The OS's idle loop (no current thread, not inside a handler): SelectThread spins on
        // "while (RunQueueBits == 0);" with interrupts on, and only an interrupt can make a
        // thread ready (the game's threads all run on this host thread). OSEnableInterrupts'
        // override sleeps before that loop, but an interrupt that readies no thread left it
        // spinning on a host core until the next one that did. With the DSP at the instruction
        // level its event every 26 us kept bringing it here, and the idle loop took 73% of
        // the game thread (Super Mario Sunshine, Dec 10 2026): sleep again instead, until
        // the next interrupt (Sched_IdleWait runs due events and skips idle time as Dolphin)
        // (the idle loop itself: it calls nothing, so the link register is still where its
        // OSEnableInterrupts call returned to. Code before the OS has a thread, which also runs
        // with none current, must go on: Super Mario Sunshine never got past its boot)
        // An interrupt delivered here may have readied a thread: the loop must see it (it leaves
        // and SelectThread switches to it), so the game goes on first, and comes straight back
        // (the flag) to sleep if the loop is still idle.
        static const bool noIdleSleep = getenv("RECOMP_NO_IDLE_LOOP_SLEEP") != nullptr;   // (test aid)
        if (!noIdleSleep && Read32(ADDR_OS_CURRENT_THREAD) == 0 && g_curThread->irqDepth == 0 && !g_diffThread && s_idleLr &&
            ctx.lr == s_idleLr && !s_byContext.empty())
        {
            if (delivered)
            {
                g_ppcIrqPending = 1;
                return;
            }
            Sched_IdleWait();
            Cpu_PauseIfRequested();
            if (g_ppcIrqPending)
            {
                taken = 0;
                continue;   // deliver it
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
    auto it = s_byContext.find(osContext);
    // (a thread that never saved its context, such as a GameCube game's main thread, is not
    // bound to one: when it is the guest's current thread, it is the one running)
    const GuestThread* t = it != s_byContext.end() ? it->second
                         : osContext && Read32(ADDR_OS_CURRENT_THREAD) == osContext ? g_curThread : nullptr;
    if (!t || t->dead || !t->fiber) return ~0ull;
    const uint64_t raw = RawRunNs(t);
    return raw - t->checkNs - (t->checkDepth > 0 ? raw - t->checkStart : 0);
}

void Threads_Init()
{
    s_mainThread.fiber = s_mainHostFiber = Fiber_FromThread();
    snprintf(s_mainThread.name, sizeof s_mainThread.name, "main");
    g_curThread = &s_mainThread;
    s_running = &s_mainThread;   // (it runs first)
    s_mainThread.runSince = Platform_ThreadCpuNs();
}

void Threads_RunMain(uint32_t entry)
{
    // the main thread starts as the boot code leaves the CPU: translation and the FPU on, its
    // stack below the top of MEM1
    PPCContext& c = s_mainThread.ctx;
    c = PPCContext{};
    c.msr = 0x2032;   // FP, IR, DR, RI
    c.r[1] = 0x816FFFF0;
    PPCFunc f = ppc_lookup(entry);
    if (!f) FATAL("the program's entry point {:08x} isn't recompiled", entry);
    LOG_INFO("starting the game at {:08x}", entry);
    f(c, g_base);
    FATAL("the game's entry point {:08x} returned", entry);
}
