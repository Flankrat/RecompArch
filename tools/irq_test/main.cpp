// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_irq_test: the native interrupt dispatcher and handlers (runtime/audio/native_irq.cpp,
// #included whole) take as much of the interrupted thread's stack as the console's do, no more (it may
// not be there) and no less (what is above is the interrupted code's own). A made-up
// OS in guest memory: the SDK's priority and handler tables, a dispatcher and handlers of the SDK's
// shape; the functions they call are recorded here with the stack pointer they got.
//
// Star Fox Adventures crashed over this: its movie threads have 4 KB stacks, its sound library
// switches interrupts on inside the audio interrupt's callback, and another interrupt nested on it
// ran over the end of the stack (tools/gx_fifo_test has the same kind of test for the
// FIFO).
#include "audio/native_irq.cpp"

#include <cstdio>
#include <vector>

static int g_checks = 0, g_fails = 0;
#define CHECK(c)                                                    \
    do                                                              \
    {                                                               \
        g_checks++;                                                 \
        if (!(c))                                                   \
        {                                                           \
            g_fails++;                                              \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);     \
        }                                                           \
    } while (0)

// ---------------------------------------------------------------- stand-ins
static std::vector<uint8_t> s_ram(0x02000000);
uint8_t* g_base = nullptr;
bool g_isGameCube = true;
static uint32_t s_addrs[(size_t)GA::Count + 1];
static PPCFunc s_originals[(size_t)GA::Count + 1];
const uint32_t* g_gameAddrs = s_addrs;
const PPCFunc* g_ppcOriginals = s_originals;
static uint32_t s_piCause = 0;
static uint16_t s_dspControl = 0;
uint32_t PI_Read32(uint32_t off) { return off ? 0xFFFFu : s_piCause; }
void PI_Write32(uint32_t, uint32_t) {}
uint16_t DSP_Read16(uint32_t) { return s_dspControl; }
void DSP_Write16(uint32_t, uint16_t) {}
uint32_t DSP_PriorTask() { return 0; }
uint32_t DSP_TakeJAudioMail(uint32_t, uint32_t*) { return 0; }
uint32_t DSP_TakeYield(uint32_t*) { return 0; }
uint16_t PE_Read16(uint32_t) { return 0; }
void PE_Write16(uint32_t, uint16_t) {}
static uint16_t s_cpStatus = 0;
uint16_t CP_Read16(uint32_t) { return s_cpStatus; }
void CP_Write16(uint32_t, uint16_t) {}
uint16_t MI_Read16(uint32_t) { return 0; }
void MI_Write16(uint32_t, uint16_t) {}
uint32_t EXI_Read32(uint32_t) { return 0; }
void EXI_Write32(uint32_t, uint32_t) {}
uint32_t AI_Read32(uint32_t) { return 0; }
void AI_Write32(uint32_t, uint32_t) {}
bool Cpu_VirtualCode32(uint32_t, uint32_t&) { return false; }
void Log_Write(int, const std::string&) {}
[[noreturn]] void Fatal(const std::string& text)
{
    printf("FATAL %s\n", text.c_str());
    exit(3);
}

// ---------------------------------------------------------------- the made-up OS
constexpr uint32_t kPrioTable = 0x80003200, kDispatcher = 0x80010000, kAudioHandler = 0x80011000, kAramHandler = 0x80012000;
constexpr uint32_t kClearContext = 0x80020000, kSetContext = 0x80020100, kDisable = 0x80020200, kEnable = 0x80020300,
                   kReschedule = 0x80020400, kLoadContext = 0x80020500, kOther = 0x80020600;
constexpr uint32_t kAudioCallback = 0x80021000, kAramCallback = 0x80021100;
constexpr uint32_t kOtherCallback = 0x80021200;   // the pixel engine's, the command processor's, a small DSP handler's
constexpr uint32_t kSmallData = 0x80100000;   // r13
constexpr uint32_t kDispatcherFrame = 40, kHandlerFrameBytes = 736, kEntryFrame = 8;   // the console's

static uint32_t s_audioSp = 0, s_aramSp = 0, s_otherSp = 0, s_lowest = ~0u;
static std::vector<uint32_t> s_contexts;   // what was made current
static bool s_nest = false;

static void Interrupt(PPCContext& ctx, uint32_t cause, uint16_t dspControl)
{
    // the external interrupt's entry (ExternalInterruptHandler: stwu r1,-8(r1)), then the dispatcher
    const PPCContext saved = ctx;
    s_piCause = cause;
    s_dspControl = dspControl;
    ctx.r[1] -= kEntryFrame;
    ctx.r[3] = 4;
    ctx.r[4] = 0x80200000;
    ovr___OSDispatchInterrupt(ctx, g_base);
    ctx = saved;
}

extern "C" void ppc_call_indirect(PPCContext& ctx, uint8_t*, uint32_t addr)
{
    if (addr != kLoadContext) s_lowest = std::min<uint32_t>(s_lowest, ctx.r[1]);
    if (addr == kSetContext) s_contexts.push_back(ctx.r[3]);
    if (addr == kAramCallback) s_aramSp = ctx.r[1];
    if (addr == kOtherCallback) s_otherSp = ctx.r[1];
    if (addr == kAudioCallback)
    {
        s_audioSp = ctx.r[1];
        // MusyX's callback: a frame of its own, interrupts on, and the end of an ARAM copy comes
        ctx.r[1] -= 8;
        if (s_nest) Interrupt(ctx, 0x40, 0x20);
    }
}

static void Bl(uint32_t at, uint32_t to) { Write32(at, 0x48000001u | ((to - at) & 0x03FFFFFCu)); }

static void MakeOS(uint32_t dispatcherFrame = kDispatcherFrame)
{
    for (size_t i = 0; i < std::size(kGcPrio); i++) Write32(kPrioTable + 4 * (uint32_t)i, kGcPrio[i]);
    Write32(kHandlerTable + 4 * kIntAI, kAudioHandler);
    Write32(kHandlerTable + 4 * kIntARAM, kAramHandler);
    // the dispatcher: its frame, and its calls in the SDK's order
    uint32_t a = kDispatcher;
    for (uint32_t w : { 0x7C0802A6u, 0x90010004u, 0x94210000u | (0x10000 - dispatcherFrame) }) { Write32(a, w); a += 4; }   // (stwu r1,-40(r1))
    for (uint32_t f : { kLoadContext, kOther, kDisable, kEnable, kReschedule, kLoadContext }) { Bl(a, f); a += 4; }
    Write32(a, 0x4E800020);
    // __AIDHandler and __ARHandler: acknowledge, context calls, the callback's variable
    for (int aram = 0; aram < 2; aram++)
    {
        a = aram ? kAramHandler : kAudioHandler;
        Write32(a, 0x9421FD20); a += 4;                       // stwu r1,-736(r1)
        Write32(a, 0x60000000 | (aram ? 0x20 : 0x08)); a += 4;   // ori r0,r0,(its bit)
        Bl(a, kClearContext); a += 4;
        Bl(a, kSetContext); a += 4;
        Write32(a, aram ? 0x806D0024 : 0x806D0020); a += 4;   // lwz r3,(its callback)(r13)
        Write32(a, 0x4E800020);
    }
    Write32(kSmallData + 0x20, kAudioCallback);
    Write32(kSmallData + 0x24, kAramCallback);
    s_addrs[(size_t)GA::__OSDispatchInterrupt] = kDispatcher;
    s_addrs[(size_t)GA::OSLoadContext] = kLoadContext;
    s_addrs[(size_t)GA::OSSetCurrentContext] = kSetContext;
}

// The other handlers answered natively, run as the dispatcher runs them (they are told by their whole
// code, which isn't made up here): the callback gets the same room below the interrupted code
static void OtherHandlers(PPCContext& ctx, uint32_t dispatcherFrame)
{
    const uint32_t at = ctx.r[1], sp = at - dispatcherFrame, context = 0x80200000, gx = 0x80101000;
    Write32(kSmallData + 0x40, kOtherCallback);
    auto same = [&](auto&& run) {
        s_otherSp = 0;
        s_contexts.clear();
        run();
        return s_otherSp == sp - kHandlerFrameBytes && ctx.r[1] == at && s_contexts.size() == 2 && s_contexts[1] == context &&
               s_contexts[0] >= s_otherSp + 8 && s_contexts[0] + 0x2C8 <= sp;
    };
    PeHandler pe;
    pe.callback = 0x40, pe.drawDone = 0x44, pe.queue = 0x48;
    pe.clearCtx = kClearContext, pe.setCtx = kSetContext, pe.wakeup = kOther;
    CHECK(same([&] { RunPeHandler(ctx, g_base, pe, true, context, sp); }));
    CHECK(same([&] { RunPeHandler(ctx, g_base, pe, false, context, sp); }));
    CpHandler cp;
    cp.gxBase = 13, cp.gxData = 0x4C, cp.bpCallback = 0x40, cp.clearCtx = kClearContext, cp.setCtx = kSetContext;
    Write32(kSmallData + 0x4C, gx);
    Write32(gx + 8, 0x20);   // (the breakpoint's interrupt is on, and it was hit)
    s_cpStatus = 0x10;
    CHECK(same([&] { RunCpHandler(ctx, g_base, cp, context, sp); }));
    HandlerVars dsp;
    dsp.clearCtx = kClearContext, dsp.setCtx = kSetContext;
    CHECK(same([&] { RunSimpleDsp(ctx, g_base, dsp, kOtherCallback, context); }));
}

int main()
{
    g_base = s_ram.data() - 0x80000000ull;
    MakeOS();
    PPCContext ctx{};
    ctx.r[13] = kSmallData;
    const uint32_t top = 0x80300000;
    ctx.r[1] = top;

    // one interrupt: its callback runs right below the entry's, the dispatcher's and the handler's frames
    Interrupt(ctx, 0x40, 0x08);
    constexpr uint32_t one = kEntryFrame + kDispatcherFrame + kHandlerFrameBytes;
    CHECK(s_audioSp != 0);
    CHECK(top - s_audioSp == one);
    CHECK(s_audioSp % 8 == 0);
    CHECK(s_contexts.size() == 2 && s_contexts[1] == 0x80200000);
    // its exception context (712 bytes) is inside the handler's frame, clear of the callee's link word
    CHECK(s_contexts[0] >= s_audioSp + 8 && s_contexts[0] + 0x2C8 <= s_audioSp + kHandlerFrameBytes);

    // the ARAM copy's nested on it
    s_nest = true;
    s_contexts.clear();
    s_lowest = ~0u;
    Interrupt(ctx, 0x40, 0x08);
    CHECK(s_aramSp != 0);
    CHECK(top - s_aramSp == 2 * one + 8);
    CHECK(s_lowest == s_aramSp);
    CHECK(s_contexts.size() == 4 && s_contexts[1] + 0x2C8 <= s_contexts[0]);
    OtherHandlers(ctx, kDispatcherFrame);

    // another program, whose dispatcher has a smaller frame (the Wii's)
    const uint32_t audioSp = s_audioSp, aramSp = s_aramSp;
    s_nest = false;
    NativeIrqProgramSwitched();
    MakeOS(32);
    Interrupt(ctx, 0x40, 0x08);
    CHECK(top - s_audioSp == one - 8);
    OtherHandlers(ctx, 32);
    s_audioSp = audioSp, s_aramSp = aramSp;
    printf("irq: %d checks, %d failed (one interrupt: %u bytes of stack, two nested: %u; the console's %u and %u)\n", g_checks, g_fails,
           top - s_audioSp, top - s_aramSp, one, 2 * one + 8);
    return g_fails ? 1 : 0;
}
