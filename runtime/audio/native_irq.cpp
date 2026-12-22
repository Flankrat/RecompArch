// SPDX-License-Identifier: GPL-3.0-or-later
// (the native layer's state about the game's code is kept per program: game_addrs.h)
#define PPC_OVERRIDE_MODE PER_PROGRAM
// The native sound layer's step 5 (docs/fully-native.md 2b): the interrupts natively.
//
// On the console an interrupt reaches the game through its OS: the external interrupt
// exception runs __OSDispatchInterrupt, which reads the interrupt controller (PI) and the
// device registers behind it (DSP block 0x0A for the audio DMA, ARAM DMA and DSP interrupts,
// AI, EXI, MEM) to see which one came, picks the most urgent one the game hasn't masked
// (InterruptPrioTable), and calls its handler with the scheduler off; the AI and ARAM handlers
// acknowledge the interrupt in the DSP block's control register and call the game's callback
// (the audio tick: AX's or JAudio's frame; the end of an ARAM copy: ARQ's next request).
// Masking and unmasking an interrupt source (__OSMaskInterrupts, __OSUnmaskInterrupts) writes
// the device's mask bits through SetInterruptMask.
//
// Here the runtime does that itself, with the same rules (OSInterrupt.c, ai.c, ar.c):
// - __OSDispatchInterrupt: which interrupt came is read from the runtime's own hardware state,
//   the game's priority table and handler table decide which handler runs, and the scheduler
//   calls and OSLoadContext are the game's own;
// - the audio tick (DSP_AI) and the end of an ARAM copy (DSP_ARAM): acknowledged natively and
//   the game's callback called with the handler's exception context and callback stack, when
//   the handler in the table is the SDK's (its code checked once);
// - SetInterruptMask (GameCube): the mask bits written to the runtime's hardware state.
// The interrupt is still taken only when the game has interrupts on (kernel/threads.cpp takes
// the external interrupt exception only with MSR[EE] set), so the callbacks run exactly where
// they did. The DSP's own interrupt (the sound program's mails) runs the game's __DSPHandler,
// its task manager, except for the AX microcode's frame end for the game's only task (RunYield).
//
// Anything this doesn't know (a priority table or handler of another shape, a name the build
// didn't find) runs the game's own code, as before. RECOMP_NATIVE_IRQ=0: off (test aid).
#include "../cpu/cpu.h"
#include "../game_addrs.h"
#include "../hw/hw.h"
#include "../hw/dsp.h"
#include "../kernel/memory.h"
#include "../log.h"

#include <cstdlib>
#include <cstring>
#include <format>
#include <algorithm>
#include <iterator>
#include <string>

namespace
{
constexpr uint32_t kHandlerTable = 0x80003040;   // InterruptHandlerTable (__OSInterruptInit: OSPhysicalToCached(0x3040))
constexpr uint32_t kMaskGlobal = 0x800000C4;     // the OS's interrupt masks: the game's own
constexpr uint32_t kMaskLocal = 0x800000C8;      // ... and the current thread's
constexpr int kIntAI = 5, kIntARAM = 6, kIntDSP = 7;   // __OS_INTERRUPT_DSP_AI, _ARAM, _DSP

// InterruptPrioTable, GameCube (OSInterrupt.c) and Wii (with PI_ACR, the IPC interrupt, 0x10)
constexpr uint32_t kGcPrio[] = { 0x00000100, 0x00000040, 0xF8000000, 0x00000200, 0x00000080, 0x00003000,
                                 0x00000020, 0x03FF8C00, 0x04000000, 0x00004000, 0xFFFFFFFF };
constexpr uint32_t kWiiPrio[] = { 0x00000100, 0x00000040, 0xF8000000, 0x00000200, 0x00000080, 0x00000010,
                                  0x00003000, 0x00000020, 0x03FF8C00, 0x04000000, 0x00004000, 0xFFFFFFFF };

bool Enabled()
{
    static const bool on = [] { const char* e = std::getenv("RECOMP_NATIVE_IRQ"); return !(e && !std::strcmp(e, "0")); }();
    return on;
}

// What the helpers below found in the game's code and memory (the priority table, each interrupt's
// handler, the dispatcher's scheduler calls) is about the program in main.dol's place: it is kept
// here, at file scope, and forgotten when another program takes that place (NativeIrqProgramSwitched
// at the end of this file), so a handler at the same address in the new program is checked again.
// (PROGRAM_STATICS, game_addrs.h, is for the override bodies' own statics, not these helpers'.)
int s_prioState = -1;   // the priority table: -1 not looked for yet, 0 not the SDK's, 1 the SDK's
const uint32_t* s_prioTable = nullptr;
size_t s_prioCount = 0;

// The game's priority table is one we know: found word for word in its memory (once per program)
const uint32_t* PrioTable(size_t* count)
{
    int& state = s_prioState;
    const uint32_t*& table = s_prioTable;
    size_t& n = s_prioCount;
    if (state < 0)
    {
        table = g_isGameCube ? kGcPrio : kWiiPrio;
        n = g_isGameCube ? std::size(kGcPrio) : std::size(kWiiPrio);
        state = 0;
        for (uint32_t a = 0x80003100; a + 4 * n <= 0x80000000u + MEM1_SIZE && !state; a += 4)
        {
            size_t i = 0;
            while (i < n && Read32(a + 4 * (uint32_t)i) == table[i]) i++;
            if (i == n) state = 1;
        }
        LOG_INFO("interrupts: {}", state ? "dispatched natively (the OS's priority table is the SDK's)"
                                         : "the game's own dispatcher (its priority table isn't one RecompArch knows)");
    }
    *count = n;
    return state ? table : nullptr;
}

// Calls a game function with two arguments and its own stack frame below sp
void Call(PPCContext& ctx, uint8_t* base, uint32_t func, uint32_t r3, uint32_t r4, uint32_t sp)
{
    PPCContext saved = ctx;
    ctx.r[1] = sp;
    ctx.r[3] = r3;
    ctx.r[4] = r4;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, func);
    ctx = saved;
}

// A word of the game's code: from guest memory, or for code the game runs from virtual memory
// (Rogue Squadron III's interrupt handlers at 7F63...: its pages never reach guest memory here)
// from its program as built (cpu.cpp Cpu_VirtualCode32)
uint32_t CodeWord(uint32_t addr)
{
    uint32_t w;
    if (addr < 0x80000000u && Cpu_VirtualCode32(addr, w)) return w;
    return Read32(addr);
}

// The target of the bl at addr, or 0 if it isn't one
uint32_t BlTarget(uint32_t addr)
{
    const uint32_t w = CodeWord(addr);
    if ((w >> 26) != 18 || !(w & 1)) return 0;
    int32_t li = (int32_t)(w & 0x03FFFFFC);
    if (li & 0x02000000) li -= 0x04000000;
    return (w & 2) ? (uint32_t)li : addr + (uint32_t)li;
}

// What an SDK AI or ARAM interrupt handler (ai.c __AIDHandler, ar.c __ARHandler) keeps in its
// library's small-data variables, read from its code: the callback it calls, and for the AI
// handler its callback stack and (newer SDKs) its "active" guard. The handler must be the
// SDK's shape: it acknowledges the interrupt in the DSP control register with the bit it
// expects, then calls OSClearContext and OSSetCurrentContext, then loads the callback.
struct HandlerVars
{
    bool ok = false;
    int16_t callback = 0, stack = 0, active = 0;
    bool hasStack = false, hasActive = false;
    uint32_t clearCtx = 0, setCtx = 0;   // OSClearContext, OSSetCurrentContext
};

// (needCallback false: the DSP's handler, __DSPHandler, whose variables aren't read here)
HandlerVars ReadHandler(uint32_t handler, uint16_t ackBit, bool needCallback = true)
{
    HandlerVars v;
    // (its first two calls are OSClearContext and OSSetCurrentContext: the latter is checked
    // against the build's name, the former, tiny, taken from here)
    const uint32_t setCtx = GameAddr(GA::OSSetCurrentContext);
    if (!handler || !setCtx) return v;
    uint32_t clearCtx = 0;
    bool ack = false;
    int bls = 0;
    int16_t loads[4];
    int nLoads = 0;
    int16_t store = 0;
    bool hasStore = false;
    for (uint32_t a = handler; a < handler + 4 * 64; a += 4)
    {
        const uint32_t w = Read32(a);
        if (w == 0x4E800020) break;   // blr: the end
        const uint32_t op = w >> 26, ra = (w >> 16) & 31;
        const int16_t d = (int16_t)(w & 0xFFFF);
        if (op == 24 && (w & 0xFFFF) == ackBit) ack = true;   // ori rX, rY, ackBit
        if (const uint32_t t = BlTarget(a))
        {
            // its first two calls make its exception context current
            if (bls == 0) clearCtx = t;
            if (bls == 1 && t != setCtx) return v;
            bls++;
            continue;
        }
        if (bls == 2 && ra == 13 && op == 32 && nLoads < 4) loads[nLoads++] = d;   // lwz rX, d(r13)
        if (bls == 2 && ra == 13 && op == 36) { store = d; hasStore = true; }   // stw rX, d(r13)
    }
    if (!ack || bls < 2 || (needCallback && nLoads < 1)) return v;
    v.clearCtx = clearCtx;
    v.setCtx = setCtx;
    v.callback = nLoads ? loads[0] : 0;
    // the AI handler: "active" is the variable it also stores to; the stack is the other one
    for (int i = 1; i < nLoads; i++)
    {
        if (hasStore && loads[i] == store) { v.active = loads[i]; v.hasActive = true; }
        else if (!v.hasStack) { v.stack = loads[i]; v.hasStack = true; }
    }
    v.ok = true;
    return v;
}

// Where a handler's own stack frame is, and its exception context in it. The interrupt runs on
// the stack of the thread it interrupted, and takes no more of it than on the console: the
// dispatcher's frame (s_dispatcherFrame, read from its code) and below it the handler's, 736
// bytes in every SDK handler answered here (stwu r1,-736(r1)), with the 712-byte OSContext 16
// bytes up: 776 in all. More than that isn't there to take: these used 1,280 bytes, and Star Fox
// Adventures' movie threads have stacks of 4 KB. Its sound callbacks switch interrupts on inside
// the audio interrupt, so further interrupts nest on the first; with frames that much bigger than
// the console's the stack ran over its end into the thread's message queue after fewer of them,
// a back chain there was taken for a waiting thread, and the game crashed (1 boot in 20-40 on a
// quiet PC, most boots on a busy one).
uint32_t s_dispatcherFrame = 40;   // (Sched: from the dispatcher's code; per program)
constexpr uint32_t kHandlerFrame = 736;
struct ExceptionFrame
{
    uint32_t sp, exc;   // the frame, and the exception context in it
};
ExceptionFrame HandlerFrame(const PPCContext& ctx)
{
    const uint32_t sp = ((uint32_t)ctx.r[1] - s_dispatcherFrame - kHandlerFrame) & ~7u;
    return { sp, sp + 16 };
}

// The audio tick or the end of an ARAM copy, as the SDK's handler does it (ai.c __AIDHandler,
// ar.c __ARHandler): acknowledge, make an exception context current, call the callback (the AI
// one on its callback stack, once at a time), make the interrupted context current again
void RunHandler(PPCContext& ctx, uint8_t* base, const HandlerVars& v, bool ai, uint32_t context)
{
    // (acknowledge: the AI handler writes AID back to clear it and leaves ARAM and DSP pending,
    // the ARAM handler likewise for ARAM)
    const uint16_t c = DSP_Read16(0x0A);
    DSP_Write16(0x0A, ai ? (uint16_t)((c & ~0xA0) | 0x08) : (uint16_t)((c & ~0x88) | 0x20));
    const uint32_t r13 = ctx.r[13];
    const auto [sp, exc] = HandlerFrame(ctx);   // (its exception context on the stack)
    const uint32_t clearCtx = v.clearCtx, setCtx = v.setCtx;
    Call(ctx, base, clearCtx, exc, 0, sp);
    Call(ctx, base, setCtx, exc, 0, sp);
    const uint32_t cb = Read32(r13 + v.callback);
    if (cb && !(v.hasActive && Read32(r13 + v.active)))
    {
        if (v.hasActive) Write32(r13 + v.active, 1);
        const uint32_t stack = v.hasStack ? Read32(r13 + v.stack) : 0;
        Call(ctx, base, cb, 0, 0, stack ? stack - 8 : sp);   // (__AICallbackStackSwitch: the stack's top - 8)
        if (v.hasActive) Write32(r13 + v.active, 0);
    }
    Call(ctx, base, clearCtx, exc, 0, sp);
    Call(ctx, base, setCtx, context, 0, sp);
}

// The AX microcode's DSP_YIELD (and the Wii's DSP_SYNC) for the game's only DSP task, answered as
// the SDK's task manager (dsp_task.c __DSPHandler) does it for the only task: hw/dsp.cpp
// DSP_TakeYield acknowledges the interrupt, takes the mail and answers "continue"; here the
// task's resume (or request) callback runs in an exception context, as in the handler. Each
// frame still ends with the DSP's interrupt, where the game takes it, so the callbacks run where
// they did on the hardware, but without the game's handler reading the DSP's registers.
bool s_yieldLogged = false;   // (told once per program: another program's sound task is told again)
void RunYield(PPCContext& ctx, uint8_t* base, const HandlerVars& v, uint32_t task, uint32_t cbOffset, uint32_t context)
{
    if (!s_yieldLogged)
    {
        s_yieldLogged = true;
        LOG_INFO("interrupts: the AX microcode's frame ends for task {:08x} answered natively", task);
    }
    const auto [sp, exc] = HandlerFrame(ctx);
    Call(ctx, base, v.clearCtx, exc, 0, sp);
    Call(ctx, base, v.setCtx, exc, 0, sp);
    if (const uint32_t cb = Read32(task + cbOffset))   // (DSPTaskInfo res_cb or req_cb)
        Call(ctx, base, cb, task, 0, sp);
    Call(ctx, base, v.clearCtx, exc, 0, sp);
    Call(ctx, base, v.setCtx, context, 0, sp);
}

// A game's own DSP interrupt handler of the simplest shape: acknowledge the DSP interrupt, make
// an exception context current, call one function, make the interrupted context current again
// (Pikmin's and Luigi's Mansion's JAudio __DspSync, whose function tells the sound thread;
// Animal Crossing's own, the same). Its acknowledgement and context switches are done here and
// only that function is the game's. Returns the function (0: not this shape).
uint32_t s_simpleSeen = 0, s_simpleTarget = 0;   // (the handler checked, and its function: per program)
uint32_t SimpleDspHandler(uint32_t handler, const HandlerVars& v)
{
    uint32_t &seen = s_simpleSeen, &target = s_simpleTarget;
    if (seen == handler) return target;
    seen = handler;
    target = 0;
    uint32_t bls[8];
    int n = 0, stores = 0;
    for (uint32_t a = handler; a < handler + 4 * 64; a += 4)
    {
        const uint32_t w = Read32(a);
        if (w == 0x4E800020) break;
        if (const uint32_t t = BlTarget(a))
        {
            if (n == 8) return 0;
            bls[n++] = t;
        }
        else if ((w >> 26) == 44 || (w >> 26) == 36)   // sth / stw
        {
            if (((w >> 16) & 31) != 1) stores++;   // (anything but its own stack frame)
        }
    }
    // [OSClearContext, OSSetCurrentContext, the function, OSClearContext, OSSetCurrentContext],
    // and its one store is the acknowledgement
    if (n == 5 && stores == 1 && bls[0] == v.clearCtx && bls[1] == v.setCtx && bls[3] == v.clearCtx &&
        bls[4] == v.setCtx && bls[2] != v.clearCtx && bls[2] != v.setCtx)
        target = bls[2];
    LOG_INFO("interrupts: the DSP handler ({:08x}) {}", handler,
             target ? std::format("runs natively but for its call of {:08x}", target) : std::string("is the game's own, or the SDK's"));
    return target;
}

void RunSimpleDsp(PPCContext& ctx, uint8_t* base, const HandlerVars& v, uint32_t target, uint32_t context)
{
    const uint16_t c = DSP_Read16(0x0A);
    DSP_Write16(0x0A, (uint16_t)((c & ~0x28) | 0x80));   // (acknowledged: writing 1 clears the DSP bit)
    const auto [sp, exc] = HandlerFrame(ctx);
    Call(ctx, base, v.clearCtx, exc, 0, sp);
    Call(ctx, base, v.setCtx, exc, 0, sp);
    Call(ctx, base, target, 0, 0, sp);
    Call(ctx, base, v.clearCtx, exc, 0, sp);
    Call(ctx, base, v.setCtx, context, 0, sp);
}

// The handler in the table for the DSP's interrupt, if it has the SDK's __DSPHandler's shape
// (acknowledges with the DSP bit, then OSClearContext and OSSetCurrentContext)
uint32_t s_dspSeen = 0;   // (the handler checked, and what it keeps: per program)
HandlerVars s_dspVars;
const HandlerVars* DspHandler(uint32_t handler)
{
    uint32_t& seen = s_dspSeen;
    HandlerVars& vars = s_dspVars;
    if (seen != handler)
    {
        seen = handler;
        vars = ReadHandler(handler, 0x80, false);   // (what it is: logged where it is first answered)
    }
    return vars.ok ? &vars : nullptr;
}

// The handler in the table for this interrupt, if it is the SDK's AI or ARAM handler
uint32_t s_knownSeen[2] = {};   // (AI, ARAM: the handler checked, and what it keeps: per program)
HandlerVars s_knownVars[2];
const HandlerVars* KnownHandler(int interrupt, uint32_t handler)
{
    uint32_t (&seen)[2] = s_knownSeen;
    HandlerVars (&vars)[2] = s_knownVars;
    if (interrupt != kIntAI && interrupt != kIntARAM) return nullptr;
    const int i = interrupt == kIntAI ? 0 : 1;
    if (seen[i] != handler)
    {
        seen[i] = handler;
        vars[i] = ReadHandler(handler, interrupt == kIntAI ? 0x08 : 0x20);
        LOG_INFO("interrupts: the {} handler ({:08x}) {}", interrupt == kIntAI ? "audio DMA" : "ARAM DMA", handler,
                 vars[i].ok ? "runs natively" : "is the game's own (not the SDK's shape)");
    }
    return vars[i].ok ? &vars[i] : nullptr;
}
// ---- The pixel engine's token and draw-done interrupts (GXMisc.c GXTokenInterruptHandler,
// GXFinishInterruptHandler), natively: the graphics layer's stage d (docs/fully-native.md 3).
// Every frame's GXDrawDone and GXSetDrawSync end in one of them, and each read or acknowledged
// the pixel engine's registers through the game's code. The SDK's two handlers are the same in
// every game seen but for small-data offsets and call targets (masked), in a GameCube build
// (Batman Begins, Call of Duty 1 and 2, Chibi-Robo, NFS Most Wanted, Pokemon XD, Sonic Heroes,
// Spider-Man 2, Rebel Strike, TTYD, Timesplitters, TMNT 2 and 3) and a Wii one (Angry Birds
// Trilogy, Black Knight, Brawl, DKC Returns, Excite Truck, Kirby's Epic Yarn, Mario Kart Wii,
// Metroid Prime Trilogy, Super Paper Mario, Skyward Sword, Xenoblade, Zero Gravity); each word
// is the same position in both; and in the older GameCube SDK's (kTokenOld, kFinishOld).
// Another shape is left to the game.
constexpr int kIntPeToken = 18, kIntPeFinish = 19;   // __OS_INTERRUPT_PI_PE_TOKEN, _PE_FINISH
const uint32_t kTokenGC[] = {
    0x7C0802A6, 0x90010004, 0x9421FD20, 0x93E102DC, 0x93C102D8, 0x7C9E2378, 0x800D0000, 0x806D0000, 0x28000000, 0xA3E3000E,
    0x41820034, 0x38610010, 0x48000001, 0x38610010, 0x48000001, 0x818D0000, 0x387F0000, 0x7D8803A6, 0x4E800021, 0x38610010,
    0x48000001, 0x7FC3F378, 0x48000001, 0x806D0000, 0x38000001, 0xA083000A, 0x5004177A, 0xB083000A, 0x800102E4, 0x83E102DC,
    0x83C102D8, 0x382102E0, 0x7C0803A6, 0x4E800020 };
const uint32_t kTokenWii[] = {
    0x9421FD20, 0x7C0802A6, 0x900102E4, 0x93E102DC, 0x93C102D8, 0x7C9E2378, 0x800D0000, 0x806D0000, 0x2C000000, 0xA3E3000E,
    0x41820034, 0x38610008, 0x48000001, 0x38610008, 0x48000001, 0x818D0000, 0x7FE3FB78, 0x7D8903A6, 0x4E800421, 0x38610008,
    0x48000001, 0x7FC3F378, 0x48000001, 0x806D0000, 0xA003000A, 0x60000004, 0xB003000A, 0x800102E4, 0x83E102DC, 0x83C102D8,
    0x7C0803A6, 0x382102E0, 0x4E800020 };
const uint32_t kFinishGC[] = {
    0x7C0802A6, 0x38600001, 0x90010004, 0x9421FD20, 0x93E102DC, 0x3BE40000, 0x80AD0000, 0xA005000A, 0x50601F38, 0xB005000A,
    0x800D0000, 0x986D0000, 0x28000000, 0x41820030, 0x38610010, 0x48000001, 0x38610010, 0x48000001, 0x818D0000, 0x7D8803A6,
    0x4E800021, 0x38610010, 0x48000001, 0x7FE3FB78, 0x48000001, 0x386D0000, 0x48000001, 0x800102E4, 0x83E102DC, 0x382102E0,
    0x7C0803A6, 0x4E800020 };
const uint32_t kFinishWii[] = {
    0x9421FD20, 0x7C0802A6, 0x38600001, 0x900102E4, 0x93E102DC, 0x7C9F2378, 0x80AD0000, 0xA005000A, 0x60000008, 0xB005000A,
    0x800D0000, 0x986D0000, 0x2C000000, 0x41820030, 0x38610008, 0x48000001, 0x38610008, 0x48000001, 0x818D0000, 0x7D8903A6,
    0x4E800421, 0x38610008, 0x48000001, 0x7FE3FB78, 0x48000001, 0x386D0000, 0x48000001, 0x800102E4, 0x83E102DC, 0x7C0803A6,
    0x382102E0, 0x4E800020 };
// The older GameCube SDK's (Star Fox Adventures, Super Mario Sunshine, Melee, ...): its
// acknowledgement also clears the other interrupt's bit before setting its own (lhzu/rlwinm/
// ori/sth), so the token handler is the same length with other words at 24-28, and the draw-
// done handler has one more word (the rlwinm at 9): its later fields are one word on
const uint32_t kTokenOld[] = {
    0x7C0802A6, 0x90010004, 0x9421FD20, 0x93E102DC, 0x93C102D8, 0x7C9E2378, 0x800D0000, 0x806D0000, 0x28000000, 0xA3E3000E,
    0x41820034, 0x38610010, 0x48000001, 0x38610010, 0x48000001, 0x818D0000, 0x387F0000, 0x7D8803A6, 0x4E800021, 0x38610010,
    0x48000001, 0x7FC3F378, 0x48000001, 0x806D0000, 0xA403000A, 0x540007B8, 0x60000004, 0xB0030000, 0x800102E4, 0x83E102DC,
    0x83C102D8, 0x382102E0, 0x7C0803A6, 0x4E800020 };
const uint32_t kFinishOld[] = {
    0x7C0802A6, 0x38600001, 0x90010004, 0x9421FD20, 0x93E102DC, 0x3BE40000, 0x80AD0000, 0xA005000A, 0x54000776, 0x60000008,
    0xB005000A, 0x800D0000, 0x986D0000, 0x28000000, 0x41820030, 0x38610010, 0x48000001, 0x38610010, 0x48000001, 0x818D0000,
    0x7D8803A6, 0x4E800021, 0x38610010, 0x48000001, 0x7FE3FB78, 0x48000001, 0x386D0000, 0x48000001, 0x800102E4, 0x83E102DC,
    0x382102E0, 0x7C0803A6, 0x4E800020 };


// Whether the code at f is shape (small-data offsets and bl targets masked)
bool SameCode(uint32_t f, const uint32_t* shape, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        const uint32_t w = CodeWord(f + 4 * (uint32_t)i), want = shape[i];
        const uint32_t op = want >> 26, ra = (want >> 16) & 31;
        const uint32_t mask = ((op >= 32 && op <= 55) || op == 14) && ra == 13 ? 0xFFFF0000
                            : op == 18 && (want & 1) ? 0xFC000003 : 0xFFFFFFFF;
        if ((w & mask) != want) return false;
    }
    return true;
}

// SameCode with small-data offsets from r2 masked too
bool SameCode2(uint32_t f, const uint32_t* shape, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        const uint32_t w = CodeWord(f + 4 * (uint32_t)i), want = shape[i];
        const uint32_t op = want >> 26, ra = (want >> 16) & 31;
        const uint32_t mask = ((op >= 32 && op <= 55) || op == 14) && (ra == 13 || ra == 2) ? 0xFFFF0000
                            : op == 18 && (want & 1) ? 0xFC000003 : 0xFFFFFFFF;
        if ((w & mask) != want) return false;
    }
    return true;
}

// What a pixel engine handler keeps in small data, read from its code (word positions are the
// same in both builds): the callback (TokenCB / DrawDoneCB), for the draw-done one DrawDone and
// FinishQueue, and the OS functions it calls
struct PeHandler
{
    bool ok = false;
    int16_t callback = 0, drawDone = 0, queue = 0;
    uint32_t clearCtx = 0, setCtx = 0, wakeup = 0;
};

uint32_t s_peSeen[2] = {};   // (token, draw done: the handler checked, and what it keeps: per program)
PeHandler s_peVars[2];
const PeHandler* KnownPeHandler(int interrupt, uint32_t handler)
{
    uint32_t (&seen)[2] = s_peSeen;
    PeHandler (&vars)[2] = s_peVars;
    if (interrupt != kIntPeToken && interrupt != kIntPeFinish) return nullptr;
    const bool token = interrupt == kIntPeToken;
    const int i = token ? 0 : 1;
    if (seen[i] != handler)
    {
        seen[i] = handler;
        PeHandler v;
        auto sda = [&](uint32_t word) { return (int16_t)(CodeWord(handler + 4 * word) & 0xFFFF); };
        const bool finishOld = !token && SameCode(handler, kFinishOld, std::size(kFinishOld));
        const int k = finishOld ? 1 : 0;   // (the older draw-done handler's fields after word 9: one word on)
        if (token ? SameCode(handler, kTokenGC, std::size(kTokenGC)) || SameCode(handler, kTokenWii, std::size(kTokenWii)) ||
                        SameCode(handler, kTokenOld, std::size(kTokenOld))
                  : finishOld || SameCode(handler, kFinishGC, std::size(kFinishGC)) || SameCode(handler, kFinishWii, std::size(kFinishWii)))
        {
            // (token: lwz r0,TokenCB at word 6, its context calls at 12 and 14; draw done:
            // lwz r0,DrawDoneCB at 10, stb DrawDone at 11, calls at 15 and 17, addi r3,r13,
            // FinishQueue at 25 and bl OSWakeupThread at 26)
            v.callback = sda(token ? 6 : 10 + k);
            v.clearCtx = BlTarget(handler + 4 * (token ? 12 : 15 + k));
            v.setCtx = BlTarget(handler + 4 * (token ? 14 : 17 + k));
            if (!token)
            {
                v.drawDone = sda(11 + k);
                v.queue = sda(25 + k);
                v.wakeup = BlTarget(handler + 4 * (26 + k));
            }
            v.ok = v.clearCtx && v.setCtx && (token || v.wakeup);
        }
        vars[i] = v;
        LOG_INFO("interrupts: the pixel engine's {} handler ({:08x}) {}", token ? "token" : "draw-done", handler,
                 v.ok ? "runs natively" : "is the game's own (not the SDK's shape)");
    }
    return vars[i].ok ? &vars[i] : nullptr;
}

// The handler's work: the token handler calls TokenCB(token) in an exception context, then
// acknowledges (PE interrupt register 0x0A, bit 2); the draw-done one acknowledges (bit 3), sets
// DrawDone, calls DrawDoneCB in an exception context and wakes the threads in GXWaitDrawDone
void RunPeHandler(PPCContext& ctx, uint8_t* base, const PeHandler& v, bool token, uint32_t context, uint32_t sp)
{
    const uint32_t r13 = ctx.r[13];
    const auto [csp, exc] = HandlerFrame(ctx);   // (its exception context, below the dispatcher's frame)
    const uint16_t tokenValue = token ? PE_Read16(0x0E) : 0;
    if (!token)
    {
        PE_Write16(0x0A, PE_Read16(0x0A) | 0x08);
        Write8(r13 + v.drawDone, 1);
    }
    if (const uint32_t cb = Read32(r13 + v.callback))
    {
        Call(ctx, base, v.clearCtx, exc, 0, csp);
        Call(ctx, base, v.setCtx, exc, 0, csp);
        Call(ctx, base, cb, tokenValue, 0, csp);
        Call(ctx, base, v.clearCtx, exc, 0, csp);
        Call(ctx, base, v.setCtx, context, 0, csp);
    }
    if (token)
        PE_Write16(0x0A, PE_Read16(0x0A) | 0x04);   // (bits 2 and 3 read as 0: gx_fifo.cpp PE_Read16)
    else
        Call(ctx, base, v.wakeup, r13 + v.queue, 0, sp);
}

// ---- The command processor's interrupt (GXFifo.c GXCPInterruptHandler), natively: FIFO
// underflow (resume the thread the overflow suspended), overflow (suspend the writing thread
// until the GP has read it below the low watermark) and the FIFO breakpoint (its callback, the
// frame queues' pacing). Games with a frame queue take it every frame or more (Pokemon XD some
// 8,000 times in 45 s, Timesplitters some 2,000), each reading the CP's status and writing its
// control register through the game's code. The GameCube SDK's later build (Chibi-Robo, Pokemon
// XD, Sonic Heroes, TTYD, Timesplitters, TMNT 2 and 3), the older one (kCPHandlerOld) and the Wii's
// (kCPHandlerWii), checked
// word for word; the later build's variables at
// the words that use them: __GXData (6), __GXCurrentThread (15), OSResumeThread (16),
// GXOverflowSuspendInProgress (18), __GXOverflowCount (32), OSSuspendThread (44), BreakPointCB
// (58), the context calls (62, 64).
constexpr int kIntCP = 17;   // __OS_INTERRUPT_PI_CP
const uint32_t kCPHandler[] = {
    0x7C0802A6, 0x90010004, 0x9421FD20, 0x93E102DC, 0x7C9F2378, 0x80AD0000, 0x80620000, 0xA0050000, 0x9003000C, 0x80030008,
    0x5400EFFF, 0x41820038, 0x8003000C, 0x5400FFFF, 0x4182002C, 0x806D0000, 0x48000001, 0x38000000, 0x900D0000, 0x38600001,
    0x38800001, 0x48000001, 0x38600001, 0x38800000, 0x48000001, 0x80620000, 0x80030008, 0x5400F7FF, 0x41820044, 0x8003000C,
    0x540007FF, 0x41820038, 0x80AD0000, 0x38600000, 0x38800001, 0x38050001, 0x900D0000, 0x48000001, 0x38600001, 0x38800000,
    0x48000001, 0x38000001, 0x806D0000, 0x900D0000, 0x48000001, 0x80620000, 0x80830008, 0x5480DFFF, 0x41820060, 0x8003000C,
    0x5400E7FF, 0x41820054, 0x38000000, 0x50042EB4, 0x90830008, 0x80030008, 0x806D0000, 0xB0030002, 0x800D0000, 0x28000000,
    0x41820030, 0x38610010, 0x48000001, 0x38610010, 0x48000001, 0x818D0000, 0x7D8803A6, 0x4E800021, 0x38610010, 0x48000001,
    0x7FE3FB78, 0x48000001, 0x800102E4, 0x83E102DC, 0x382102E0, 0x7C0803A6, 0x4E800020 };
// The older GameCube SDK's (Star Fox Adventures, Super Mario Sunshine, ...): __GXData from r13
// and loaded once more before the underflow check, so its later fields are one word on (two from
// the breakpoint part, which keeps the shadow's address in a register: thread 16, OSResumeThread
// 17, GXOverflowSuspendInProgress 19, __GXOverflowCount 33, OSSuspendThread 45, BreakPointCB 60,
// context calls 64 and 66)
const uint32_t kCPHandlerOld[] = {
    0x7C0802A6, 0x90010004, 0x9421FD20, 0x93E102DC, 0x7C9F2378, 0x80AD0000, 0x806D0000, 0xA0050000, 0x9003000C, 0x806D0000,
    0x80030008, 0x5400EFFF, 0x41820038, 0x8003000C, 0x5400FFFF, 0x4182002C, 0x806D0000, 0x48000001, 0x38000000, 0x900D0000,
    0x38600001, 0x38800001, 0x48000001, 0x38600001, 0x38800000, 0x48000001, 0x806D0000, 0x80030008, 0x5400F7FF, 0x41820044,
    0x8003000C, 0x540007FF, 0x41820038, 0x80AD0000, 0x38600000, 0x38800001, 0x38050001, 0x900D0000, 0x48000001, 0x38600001,
    0x38800000, 0x48000001, 0x38000001, 0x806D0000, 0x900D0000, 0x48000001, 0x806D0000, 0x80830008, 0x38A30008, 0x5480DFFF,
    0x41820060, 0x8003000C, 0x5400E7FF, 0x41820054, 0x548006F2, 0x90050000, 0x808D0000, 0x806D0000, 0x80040008, 0xB0030002,
    0x800D0000, 0x28000000, 0x41820030, 0x38610010, 0x48000001, 0x38610010, 0x48000001, 0x818D0000, 0x7D8803A6, 0x4E800021,
    0x38610010, 0x48000001, 0x7FE3FB78, 0x48000001, 0x800102E4, 0x83E102DC, 0x382102E0, 0x7C0803A6, 0x4E800020 };
// The Wii SDK's (Black Knight, Brawl, DKC Returns, Excite Truck, Mario Kart Wii, Metroid Prime
// Trilogy, Super Paper Mario, Zero Gravity): the helpers inlined, __GXData kept in r31 (word 4,
// from r2); thread 16, OSResumeThread 17, GXOverflowSuspendInProgress 20, __GXOverflowCount 38,
// OSSuspendThread 57, BreakPointCB 68, context calls 72 and 74
const uint32_t kCPHandlerWii[] = {
    0x9421FD20, 0x7C0802A6, 0x900102E4, 0x93E102DC, 0x83E20000, 0x93C102D8, 0x7C9E2378, 0x806D0000, 0xA0030000, 0x901F000C,
    0x801F0008, 0x5400EFFF, 0x41820050, 0x801F000C, 0x5400FFFF, 0x41820044, 0x806D0000, 0x48000001, 0x38000000, 0x80620000,
    0x900D0000, 0x80030010, 0x60000003, 0x90030010, 0x806D0000, 0xB0030004, 0x801F0008, 0x60000004, 0x54000776, 0x901F0008,
    0x806D0000, 0xB0030002, 0x801F0008, 0x5400F7FF, 0x41820060, 0x801F000C, 0x540007FF, 0x41820054, 0x806D0000, 0x38000001,
    0x80A20000, 0x38630001, 0x906D0000, 0x807F0008, 0x546407B8, 0x60840008, 0x909F0008, 0x806D0000, 0xB0830002, 0x80650010,
    0x60630001, 0x546407FA, 0x90850010, 0x806D0000, 0xB0830004, 0x900D0000, 0x806D0000, 0x48000001, 0x807F0008, 0x5460DFFF,
    0x41820058, 0x801F000C, 0x5400E7FF, 0x4182004C, 0x546006F2, 0x901F0008, 0x806D0000, 0xB0030002, 0x800D0000, 0x2C000000,
    0x41820030, 0x38610008, 0x48000001, 0x38610008, 0x48000001, 0x818D0000, 0x7D8903A6, 0x4E800421, 0x38610008, 0x48000001,
    0x7FC3F378, 0x48000001, 0x800102E4, 0x83E102DC, 0x83C102D8, 0x7C0803A6, 0x382102E0, 0x4E800020 };



struct CpHandler
{
    bool ok = false;
    int16_t gxData = 0, thread = 0, suspending = 0, overflows = 0, bpCallback = 0;
    int gxBase = 2;   // (the register __GXData's word is addressed from: r2, r13 in the older build)
    uint32_t resume = 0, suspend = 0, clearCtx = 0, setCtx = 0;
};

uint32_t s_cpSeen = 0;   // (the handler checked, and what it keeps: per program)
CpHandler s_cpVars;
const CpHandler* KnownCpHandler(int interrupt, uint32_t handler)
{
    uint32_t& seen = s_cpSeen;
    CpHandler& v = s_cpVars;
    if (interrupt != kIntCP) return nullptr;
    if (seen != handler)
    {
        seen = handler;
        v = CpHandler{};
        auto sda = [&](uint32_t word) { return (int16_t)(CodeWord(handler + 4 * word) & 0xFFFF); };
        const bool laterR2 = SameCode2(handler, kCPHandler, std::size(kCPHandler));
        // (the later build with __GXData's word in r13's small data instead of r2's: Call of Duty 2,
        // whose CP interrupt comes some 1,000 times in 45 s; the same code otherwise)
        bool laterR13 = false;
        if (!laterR2)
        {
            uint32_t r13Shape[std::size(kCPHandler)];
            std::copy(std::begin(kCPHandler), std::end(kCPHandler), r13Shape);
            for (size_t w : { 6, 25, 45 }) r13Shape[w] = (r13Shape[w] & ~0x001F0000u) | (13u << 16);   // (lwz r3,__GXData)
            laterR13 = SameCode2(handler, r13Shape, std::size(r13Shape));
        }
        // (the 2002 build: the later code with the older breakpoint part, "addi r5,r3,8 ... rlwinm
        // r0,r4,0,27,25; stw r0,0(r5)" for "li r0,0; rlwimi r4,r0,5,26,26; stw r4,8(r3)", the same
        // cpEnable with the breakpoint interrupt off; one word more before it and one fewer in it,
        // so every variable and call is where the later build has it: Batman: Dark Tomorrow, the
        // Ocarina of Time MultiPack disc)
        bool later2002 = false;
        if (!laterR2 && !laterR13)
        {
            static const uint32_t kBp2002[] = { 0x38A30008, 0x5480DFFF, 0x4182005C, 0x8003000C,
                                                0x5400E7FF, 0x41820050, 0x548006F2, 0x90050000 };   // (words 47-54)
            uint32_t shape[std::size(kCPHandler)];
            std::copy(std::begin(kCPHandler), std::end(kCPHandler), shape);
            std::copy(std::begin(kBp2002), std::end(kBp2002), shape + 47);
            later2002 = SameCode2(handler, shape, std::size(shape));
        }
        const bool later = laterR2 || laterR13 || later2002;
        // (the later Wii SDK's, Xenoblade, Kirby's Epic Yarn, Skyward Sword, Angry Birds Trilogy:
        // words 19 and 20 in the other order, "stw r0,GXOverflowSuspendInProgress" first)
        uint32_t wiiSwapped[std::size(kCPHandlerWii)];
        std::copy(std::begin(kCPHandlerWii), std::end(kCPHandlerWii), wiiSwapped);
        std::swap(wiiSwapped[19], wiiSwapped[20]);
        const bool wiiLater = SameCode2(handler, wiiSwapped, std::size(wiiSwapped));
        if (wiiLater || SameCode2(handler, kCPHandlerWii, std::size(kCPHandlerWii)))
        {
            v.gxBase = 2;
            v.gxData = sda(4);
            v.thread = sda(16);
            v.resume = BlTarget(handler + 4 * 17);
            v.suspending = sda(wiiLater ? 19 : 20);
            v.overflows = sda(38);
            v.suspend = BlTarget(handler + 4 * 57);
            v.bpCallback = sda(68);
            v.clearCtx = BlTarget(handler + 4 * 72);
            v.setCtx = BlTarget(handler + 4 * 74);
            v.ok = v.resume && v.suspend && v.clearCtx && v.setCtx;
        }
        else if (later || SameCode2(handler, kCPHandlerOld, std::size(kCPHandlerOld)))
        {
            const uint32_t k = later ? 0 : 1, kb = later ? 0 : 2;   // (the older build's words one / two on)
            v.gxBase = laterR2 || later2002 ? 2 : 13;
            v.gxData = sda(6);
            v.thread = sda(15 + k);
            v.resume = BlTarget(handler + 4 * (16 + k));
            v.suspending = sda(18 + k);
            v.overflows = sda(32 + k);
            v.suspend = BlTarget(handler + 4 * (44 + k));
            v.bpCallback = sda(58 + kb);
            v.clearCtx = BlTarget(handler + 4 * (62 + kb));
            v.setCtx = BlTarget(handler + 4 * (64 + kb));
            v.ok = v.resume && v.suspend && v.clearCtx && v.setCtx;
        }
        LOG_INFO("interrupts: the command processor's handler ({:08x}) {}", handler,
                 v.ok ? "runs natively" : "is the game's own (not the SDK's shape)");
    }
    return v.ok ? &v : nullptr;
}

// The handler's work, in its order (see above). __GXData's cpEnable (+8) and clear shadow (+16)
// as the SDK's helpers keep them: __GXWriteFifoIntEnable(hi, lo) = bits 2, 3 of cpEnable,
// __GXWriteFifoIntReset(hi, lo) = bits 0, 1 of the clear register (CP 0x04)
void RunCpHandler(PPCContext& ctx, uint8_t* base, const CpHandler& v, uint32_t context, uint32_t sp)
{
    const uint32_t r13 = ctx.r[13];
    const uint32_t gd = Read32((uint32_t)ctx.r[v.gxBase] + v.gxData);
    const uint16_t st = CP_Read16(0x00);
    Write32(gd + 12, st);   // (__GXData->cpStatus)
    auto intEnable = [&](uint32_t hi, uint32_t lo) {
        const uint32_t en = (Read32(gd + 8) & ~0x0Cu) | (hi << 2) | (lo << 3);
        Write32(gd + 8, en);
        CP_Write16(0x02, (uint16_t)en);
    };
    auto intReset = [&](uint32_t hi, uint32_t lo) {
        const uint32_t clr = (Read32(gd + 16) & ~3u) | hi | (lo << 1);
        Write32(gd + 16, clr);
        CP_Write16(0x04, (uint16_t)clr);
    };
    if ((Read32(gd + 8) & 0x08) && (st & 0x02))   // underflow: the GP has caught up
    {
        Call(ctx, base, v.resume, Read32(r13 + v.thread), 0, sp);
        Write32(r13 + v.suspending, 0);
        intReset(1, 1);
        intEnable(1, 0);
    }
    if ((Read32(gd + 8) & 0x04) && (st & 0x01))   // overflow: hold the writer
    {
        Write32(r13 + v.overflows, Read32(r13 + v.overflows) + 1);
        intEnable(0, 1);
        intReset(1, 0);
        Write32(r13 + v.suspending, 1);
        Call(ctx, base, v.suspend, Read32(r13 + v.thread), 0, sp);
    }
    if ((Read32(gd + 8) & 0x20) && (st & 0x10))   // the breakpoint: its interrupt off, its callback
    {
        const uint32_t en = Read32(gd + 8) & ~0x20u;
        Write32(gd + 8, en);
        CP_Write16(0x02, (uint16_t)en);
        if (const uint32_t cb = Read32(r13 + v.bpCallback))
        {
            const auto [csp, exc] = HandlerFrame(ctx);
            Call(ctx, base, v.clearCtx, exc, 0, csp);
            Call(ctx, base, v.setCtx, exc, 0, csp);
            Call(ctx, base, cb, 0, 0, csp);
            Call(ctx, base, v.clearCtx, exc, 0, csp);
            Call(ctx, base, v.setCtx, context, 0, csp);
        }
    }
}

// The OS functions the dispatcher calls around the handler, from its own code (once): its calls
// end ..., OSDisableScheduler, (the handler, through a register), OSEnableScheduler,
// __OSReschedule, OSLoadContext, OSLoadContext (OSInterrupt.c). The three before the first
// OSLoadContext after its start are taken; they are tiny, so the build's names don't always
// reach the runtime (tools/native_layers.py MIN_WORDS)
struct SchedCalls
{
    uint32_t disable = 0, enable = 0, reschedule = 0;
};

uint32_t s_schedFor = 0;   // (the dispatcher looked at, and its calls: per program)
SchedCalls s_sched;
const SchedCalls& Sched(uint32_t dispatcher, uint32_t loadCtx)
{
    // (looked up once per dispatcher: another program in main.dol's place has its own)
    uint32_t& doneFor = s_schedFor;
    SchedCalls& c = s_sched;
    if (doneFor == dispatcher) return c;
    doneFor = dispatcher;
    c = {};
    // its stack frame: the stwu r1,-N(r1) it begins with
    s_dispatcherFrame = 40;
    for (uint32_t a = dispatcher; a < dispatcher + 4 * 8; a += 4)
        if (const uint32_t w = Read32(a); (w >> 16) == 0x9421 && (w & 0x8000))
        {
            s_dispatcherFrame = 0x10000 - (w & 0xFFFF);
            break;
        }
    uint32_t bls[32];
    int n = 0;
    for (uint32_t a = dispatcher; a < dispatcher + 4 * 400 && n < 32; a += 4)
    {
        if (Read32(a) == 0x4E800020) break;
        if (const uint32_t t = BlTarget(a)) bls[n++] = t;
    }
    // (the first call is the early OSLoadContext for a spurious interrupt: skip it)
    for (int i = 4; i < n; i++)
        if (bls[i] == loadCtx && bls[i - 1] != loadCtx)
        {
            c = { bls[i - 3], bls[i - 2], bls[i - 1] };
            break;
        }
    LOG_INFO("interrupts: scheduler calls {:08x} {:08x} {:08x}, the dispatcher's stack frame {} bytes", c.disable, c.enable,
             c.reschedule, s_dispatcherFrame);
    return c;
}
}   // namespace

// void __OSDispatchInterrupt(__OSException exception, OSContext* context)
PPC_OVERRIDE(__OSDispatchInterrupt)
{
    size_t n = 0;
    const uint32_t* prio = Enabled() ? PrioTable(&n) : nullptr;
    const uint32_t loadCtx = GameAddr(GA::OSLoadContext);
    const SchedCalls& sc = prio && loadCtx ? Sched(GameAddr(GA::__OSDispatchInterrupt), loadCtx) : SchedCalls{};
    const uint32_t disSched = sc.disable, enSched = sc.enable, resched = sc.reschedule;
    if (!prio || !loadCtx || !disSched || !enSched || !resched)
    {
        PPC_ORIGINAL(__OSDispatchInterrupt);
        return;
    }
    const uint32_t context = ctx.r[4];
    const uint32_t sp = (uint32_t)ctx.r[1] - s_dispatcherFrame;
    const uint32_t intsr = PI_Read32(0x00) & ~0x00010000u;
    uint32_t cause = 0;
    if (intsr && (intsr & PI_Read32(0x04)))
    {
        // which interrupt: the device registers behind the controller's cause bits
        if (intsr & 0x80)
        {
            const uint16_t r = MI_Read16(0x1E);   // (__MEMRegs[15])
            for (int b = 0; b < 5; b++)
                if (r & (1 << b)) cause |= 0x80000000u >> b;
        }
        if (intsr & 0x40)
        {
            const uint16_t r = DSP_Read16(0x0A);
            if (r & 0x08) cause |= 0x80000000u >> 5;
            if (r & 0x20) cause |= 0x80000000u >> 6;
            if (r & 0x80) cause |= 0x80000000u >> 7;
        }
        if ((intsr & 0x20) && (AI_Read32(0x00) & 0x08)) cause |= 0x80000000u >> 8;
        if (intsr & 0x10)
        {
            const uint32_t e0 = EXI_Read32(0x00), e1 = EXI_Read32(0x14), e2 = EXI_Read32(0x28);
            if (e0 & 0x002) cause |= 0x80000000u >> 9;
            if (e0 & 0x008) cause |= 0x80000000u >> 10;
            if (e0 & 0x800) cause |= 0x80000000u >> 11;
            if (e1 & 0x002) cause |= 0x80000000u >> 12;
            if (e1 & 0x008) cause |= 0x80000000u >> 13;
            if (e1 & 0x800) cause |= 0x80000000u >> 14;
            if (e2 & 0x002) cause |= 0x80000000u >> 15;
            if (e2 & 0x008) cause |= 0x80000000u >> 16;
        }
        // the controller's own sources: HSP, DEBUG, PE finish, PE token, VI, SI, DI, RSW, CP,
        // error, and the Wii's IPC (ACR)
        static constexpr struct { uint32_t pi; int n; } kPi[] = {
            { 0x2000, 26 }, { 0x1000, 25 }, { 0x400, 19 }, { 0x200, 18 }, { 0x100, 24 }, { 0x8, 20 },
            { 0x4, 21 }, { 0x2, 22 }, { 0x800, 17 }, { 0x1, 23 }, { 0x4000, 27 } };
        for (const auto& p : kPi)
            if (intsr & p.pi) cause |= 0x80000000u >> p.n;
        const uint32_t unmasked = cause & ~(Read32(kMaskGlobal) | Read32(kMaskLocal));
        if (unmasked)
        {
            int interrupt = 0;
            for (size_t i = 0; i < n; i++)
                if (unmasked & prio[i]) { interrupt = __builtin_clz(unmasked & prio[i]); break; }
            const uint32_t handler = Read32(kHandlerTable + 4 * interrupt);
            if (handler)
            {
                // (the OS's __OSLastInterrupt bookkeeping, for its error reports, isn't kept)
                Call(ctx, base, disSched, 0, 0, sp);
                const HandlerVars* dv = interrupt == kIntDSP ? DspHandler(handler) : nullptr;
                const bool jaudio = interrupt == kIntDSP && handler == GameAddr(GA::__DSPHandler) && DSP_PriorTask();
                uint32_t task = 0, cbOffset = 0, simple = 0;
                if (const HandlerVars* v = KnownHandler(interrupt, handler))
                    RunHandler(ctx, base, *v, interrupt == kIntAI, context);
                else if (const PeHandler* pv = KnownPeHandler(interrupt, handler))
                    RunPeHandler(ctx, base, *pv, interrupt == kIntPeToken, context, sp);
                else if (const CpHandler* cv = KnownCpHandler(interrupt, handler))
                    RunCpHandler(ctx, base, *cv, context, sp);
                else if (dv && (task = DSP_TakeYield(&cbOffset)) != 0)
                    RunYield(ctx, base, *dv, task, cbOffset, context);
                else if (jaudio && (task = DSP_TakeJAudioMail(DSP_PriorTask(), &cbOffset)) != 0)
                {
                    // (JAudio's handler makes no exception context of its own: its callback runs as is)
                    static bool logged = false;
                    PROGRAM_STATICS(logged);   // (game_addrs.h: told again in another program)
                    if (!logged)
                    {
                        logged = true;
                        LOG_INFO("interrupts: JAudio's frame ends and syncs for task {:08x} answered natively", task);
                    }
                    if (const uint32_t cb = cbOffset ? Read32(task + cbOffset) : 0)
                        Call(ctx, base, cb, task, 0, sp);
                }
                else if (dv && (simple = SimpleDspHandler(handler, *dv)) != 0)
                    RunSimpleDsp(ctx, base, *dv, simple, context);
                else
                    Call(ctx, base, handler, (uint32_t)interrupt, context, sp);
                Call(ctx, base, enSched, 0, 0, sp);
                Call(ctx, base, resched, 0, 0, sp);
            }
        }
    }
    // back to the interrupted context (the runtime's OSLoadContext ends the exception)
    ctx.r[3] = context;
    ppc_call_indirect(ctx, base, loadCtx);
}

// u32 SetInterruptMask(OSInterruptMask mask, OSInterruptMask current), GameCube (OSInterrupt.c):
// the mask bits of the first device in mask, from current (the sources the game has masked);
// returns mask without that device's bits. Wii (the RVL SDK's): its DSP and AI cases are the
// GameCube's (the AI's registers at 0xCD006C00, the same interface), done here too; its other
// devices (the memory interface's and the EXI's at other addresses, IPC) the game's own
PPC_OVERRIDE(__OSSetInterruptMask)
{
    const int first = ctx.r[3] ? __builtin_clz((uint32_t)ctx.r[3]) : 32;
    if (!Enabled() || (!g_isGameCube && (first < 5 || first > 8)))
    {
        PPC_ORIGINAL(__OSSetInterruptMask);
        return;
    }
    uint32_t mask = ctx.r[3];
    const uint32_t current = ctx.r[4];
    auto off = [&](int n) { return !(current & (0x80000000u >> n)); };   // (source n not masked)
    if (!mask)
    {
        ctx.r[3] = 0;
        return;
    }
    switch (__builtin_clz(mask))
    {
    case 0: case 1: case 2: case 3: case 4:   // MEM
    {
        uint16_t reg = 0;
        for (int b = 0; b < 5; b++)
            if (off(b)) reg |= 1 << b;
        MI_Write16(0x1C, reg);   // (__MEMRegs[14])
        mask &= ~0xF8000000u;
        break;
    }
    case 5: case 6: case 7:   // DSP: AI DMA, ARAM DMA, DSP
    {
        uint16_t reg = DSP_Read16(0x0A) & ~0x1F8;
        if (off(5)) reg |= 0x10;
        if (off(6)) reg |= 0x40;
        if (off(7)) reg |= 0x100;
        DSP_Write16(0x0A, reg);
        mask &= ~0x07000000u;
        break;
    }
    case 8:   // AI (streaming)
    {
        uint32_t reg = AI_Read32(0x00) & ~0x2Cu;
        if (off(8)) reg |= 0x4;
        AI_Write32(0x00, reg);
        mask &= ~0x00800000u;
        break;
    }
    case 9: case 10: case 11:   // EXI channel 0
    {
        uint32_t reg = EXI_Read32(0x00) & ~0x2C0Fu;
        if (off(9)) reg |= 0x1;
        if (off(10)) reg |= 0x4;
        if (off(11)) reg |= 0x400;
        EXI_Write32(0x00, reg);
        mask &= ~0x00700000u;
        break;
    }
    case 12: case 13: case 14:   // EXI channel 1
    {
        uint32_t reg = EXI_Read32(0x14) & ~0xC0Fu;
        if (off(12)) reg |= 0x1;
        if (off(13)) reg |= 0x4;
        if (off(14)) reg |= 0x400;
        EXI_Write32(0x14, reg);
        mask &= ~0x000E0000u;
        break;
    }
    case 15: case 16:   // EXI channel 2
    {
        uint32_t reg = EXI_Read32(0x28) & ~0xFu;
        if (off(15)) reg |= 0x1;
        if (off(16)) reg |= 0x4;
        EXI_Write32(0x28, reg);
        mask &= ~0x00018000u;
        break;
    }
    case 17: case 18: case 19: case 20: case 21: case 22: case 23: case 24: case 25: case 26:   // PI
    {
        uint32_t reg = 0xF0;
        if (off(17)) reg |= 0x800;    // CP
        if (off(20)) reg |= 0x8;      // SI
        if (off(21)) reg |= 0x4;      // DI
        if (off(22)) reg |= 0x2;      // RSW
        if (off(23)) reg |= 0x1;      // error
        if (off(24)) reg |= 0x100;    // VI
        if (off(25)) reg |= 0x1000;   // debug
        if (off(18)) reg |= 0x200;    // PE token
        if (off(19)) reg |= 0x400;    // PE finish
        if (off(26)) reg |= 0x2000;   // HSP
        PI_Write32(0x04, reg);
        mask &= ~0x00007FE0u;
        break;
    }
    default:   // (no device: dropped, so the caller's loop ends; the SDK's GameCube never asks)
        mask &= ~(0x80000000u >> __builtin_clz(mask));
        break;
    }
    ctx.r[3] = mask;
}

// Another program in main.dol's place (game_addrs.h): its priority table, interrupt handlers and
// dispatcher are checked again there (a handler at an address the old program's had may be
// another function), not answered from what the old program's code was
ON_PROGRAM_SWITCH(NativeIrqProgramSwitched)
{
    s_prioState = -1;
    s_prioTable = nullptr;
    s_prioCount = 0;
    s_simpleSeen = s_simpleTarget = 0;
    s_dspSeen = 0;
    s_dspVars = HandlerVars{};
    for (int i = 0; i < 2; i++)
    {
        s_knownSeen[i] = 0;
        s_knownVars[i] = HandlerVars{};
        s_peSeen[i] = 0;
        s_peVars[i] = PeHandler{};
    }
    s_cpSeen = 0;
    s_cpVars = CpHandler{};
    s_schedFor = 0;
    s_sched = SchedCalls{};
    s_dispatcherFrame = 40;
    s_yieldLogged = false;
}
