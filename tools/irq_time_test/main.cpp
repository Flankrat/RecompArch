// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_irq_time_test: when the guest's interrupts are taken (runtime/kernel/threads.cpp,
// ppc_check_irq, #included whole) while a handler runs that switches interrupts on. A made-up OS in
// guest memory, a clock and a processor time that only this test moves.
//
// The host can take the processor away in the middle of a handler, for longer than an audio tick (5
// ms). By the clock the next tick was then due inside the handler of the last one and nested on it,
// eight deep in the end; on a 4 KB stack (Star Fox Adventures' movie threads) the game crashed long
// before. So inside a handler the time is when it was taken plus the processor time used since.
#include "kernel/threads.cpp"
#include "cpu/game_clock.h"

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

// ---------------------------------------------------------------- the clock, and what comes due
static uint64_t s_clock = 1000000000, s_cpuNs = 5000000;
static uint64_t Ticks(double ms) { return (uint64_t)(ms * (double)TB_FREQ / 1000); }
// time passes; busy: the game thread had the processor meanwhile
static void Pass(double ms, bool busy)
{
    s_clock += Ticks(ms);
    if (busy) s_cpuNs += (uint64_t)(ms * 1e6);
}
static std::vector<uint64_t> s_ticks;   // when the audio interrupt comes
static bool s_audio = false;            // it is asked for
static uint64_t s_decrementerAt = ~0ull;
static double s_dueMs = 0;              // the processor lost while the next check looks for what is due

uint64_t Timebase_Now() { return s_clock; }
uint64_t Platform_ThreadCpuNs() { return s_cpuNs; }
void Sched_RunDue(uint64_t upTo)
{
    if (std::erase_if(s_ticks, [&](uint64_t at) { return at <= std::min(upTo, s_clock); })) s_audio = true;
    Pass(std::exchange(s_dueMs, 0.0), false);
}
bool HW_PIInterruptPending() { return s_audio; }
bool Dec_Expired() { return s_clock >= s_decrementerAt; }
uint64_t Dec_Deadline(bool* armed)
{
    if (armed) *armed = s_decrementerAt != ~0ull;
    return s_decrementerAt;
}
void Dec_Ack() { s_decrementerAt = ~0ull; }
void Sched_IdleWait() {}

// ---------------------------------------------------------------- stand-ins
static std::vector<uint8_t> s_ram(0x02000000);
uint8_t* g_base = nullptr;
static uint32_t s_addrs[(size_t)GA::Count + 1];
static PPCFunc s_originals[(size_t)GA::Count + 1];
const uint32_t* g_gameAddrs = s_addrs;
const PPCFunc* g_ppcOriginals = s_originals;
static volatile uint32_t s_irqPending = 0;
extern "C" PPCGuestVars g_ppcGuest{ &s_irqPending };   // (only its first pointer is used here)
uint32_t g_diffThread = 0, g_irqInterpResume = 0, g_lastDecWrite = 0, g_lastDecWriteLr = 0, g_cpuSr[16];
bool g_cpuSrSet = false;
uint32_t PI_Read32(uint32_t) { return 0; }
uint16_t DSP_Read16(uint32_t) { return 0; }
uint16_t VI_Read16(uint32_t) { return 0; }
uint32_t Cpu_CodeAddr(uint32_t a) { return a; }
void Cpu_PauseIfRequested() {}
void Interp_RunVector(PPCContext&, uint8_t*, uint32_t) {}
void WPAD_PollConnections(PPCContext&, uint8_t*) {}
void Sched_WakeIdle() {}
void Platform_SleepMs(uint32_t) {}
void* Fiber_Create(size_t, FiberProc, void*) { return nullptr; }
void Fiber_Delete(void*) {}
void Fiber_Switch(void*) {}
void* Fiber_FromThread() { return &s_ram; }
void Log_Write(int, const std::string&) {}
[[noreturn]] void Fatal(const std::string& text)
{
    printf("FATAL %s\n", text.c_str());
    exit(3);
}

// ---------------------------------------------------------------- the game's handlers
constexpr uint32_t kAudioHandler = 0x80010000, kDecHandler = 0x80010100, kContext = 0x80200000, kThread = 0x80201000,
                   kIdleReturn = 0x80010200;
static int s_depth = 0, s_deepest = 0, s_taken = 0, s_decTaken = 0, s_decInside = 0;
static double s_awayMs = 0, s_workMs = 0;   // in the next audio handler: the processor lost, and work done
static uint32_t s_handlerLr = 0;

static void AudioHandler(PPCContext& ctx, uint8_t* base)
{
    s_audio = false;
    s_taken++;
    s_deepest = std::max(s_deepest, ++s_depth);
    Pass(std::exchange(s_awayMs, 0.0), false);
    Pass(std::exchange(s_workMs, 0.0), true);
    CHECK((ctx.msr & MSR_EE) == 0);   // (taken with interrupts off)
    ctx.msr |= MSR_EE;                // the sound library's callback switches them on, and the game's code asks
    if (s_handlerLr) ctx.lr = s_handlerLr;
    ppc_check_irq(ctx, base);
    ctx.msr &= ~MSR_EE;
    s_depth--;
}
static void DecHandler(PPCContext&, uint8_t*)
{
    s_decTaken++;
    s_decInside += s_depth > 0;
}
extern "C" PPCFunc ppc_lookup(uint32_t addr)
{
    return addr == kAudioHandler ? AudioHandler : addr == kDecHandler ? DecHandler : nullptr;
}
extern "C" void ppc_call_indirect(PPCContext&, uint8_t*, uint32_t) {}

static void Start(double awayMs, double workMs)
{
    s_ticks.clear();
    s_audio = false;
    s_decrementerAt = ~0ull;
    s_depth = s_deepest = s_taken = s_decTaken = s_decInside = 0;
    s_awayMs = awayMs;
    s_workMs = workMs;
    s_handlerLr = s_idleLr = 0;
    Write32(LOWMEM_RUNNING_THREAD_PTR, kThread);
    Pass(100, true);
}

// An alarm of one second the way the SDK keeps it (OSSetPeriodicAlarm, InsertAlarm and the decrementer's handler), set while guest time
// stands still: how often does it go off before time moves on?
static int AlarmsWhileTimeStands(bool gameClock)
{
    const uint64_t standing = 1000000000, period = TB_FREQ;
    GameClock clock;
    const auto now = [&] { return gameClock ? clock.Read(standing, TB_FREQ / 1000) : standing; };
    const uint64_t start = now();
    const auto insert = [&] { const uint64_t time = now(); return start < time ? start + period * ((time - start) / period + 1) : start; };
    int off = 0;
    for (uint64_t fire = insert(); off < 100 && now() >= fire; fire = insert()) off++;
    return off;
}

static void GameClocks()
{
    CHECK(AlarmsWhileTimeStands(false) == 100);   // (what the game met)
    CHECK(AlarmsWhileTimeStands(true) == 0);
    GameClock c;
    CHECK(c.Read(50, 5) == 50 && c.Read(50, 5) == 51 && c.Read(50, 5) == 52 && c.Read(52, 5) == 53 && c.Read(90, 5) == 90);
    // a game that only waits for time to pass: it stands still for that one too, until the clock is past it
    uint64_t v = 0;
    for (int i = 0; i < 1000; i++) v = c.Read(90, 5);
    CHECK(v == 95 && c.Read(95, 5) == 95 && c.Read(96, 5) == 96 && c.Read(96, 5) == 97);
    c.Set(99);   // (on)
    CHECK(c.Read(90, 5) == 98);
    c.Set(10);   // (and back)
    CHECK(c.Read(10, 5) == 10 && c.Read(10, 5) == 11);
}

int main()
{
    GameClocks();
    g_base = s_ram.data() - 0x80000000ull;
    Write32(0x80000500, 0x80A03000);   // the OS's vectors: they go through its table
    Write32(0x80000900, 0x80A03000);
    Write32(0x80003000 + 4 * EXC_EXTERNAL, kAudioHandler);
    Write32(0x80003000 + 4 * EXC_DECREMENTER, kDecHandler);
    Write32(LOWMEM_RUNNING_CONTEXT_PTR, kContext);
    Threads_Init();
    PPCContext& ctx = g_curThread->ctx;
    ctx.msr = MSR_EE;
    ctx.r[1] = 0x80300000;

    // the processor is lost for four ticks inside the first one's handler: none of them nests on it, and
    // the game's next check takes them
    Start(20, 0);
    for (int i = 0; i < 5; i++) s_ticks.push_back(s_clock + Ticks(5 * i));
    ppc_check_irq(ctx, g_base);
    CHECK(s_deepest == 1 && s_taken == 1 && s_ticks.size() == 4);
    CHECK(g_curThread->irqDepth == 0 && (ctx.msr & MSR_EE));
    ppc_check_irq(ctx, g_base);
    CHECK(s_deepest == 1 && s_taken == 2 && s_ticks.empty());

    // a handler that really works that long is interrupted, as on the console: time goes on in it
    Start(0, 12);
    s_ticks = { s_clock, s_clock + Ticks(10) };
    ppc_check_irq(ctx, g_base);
    CHECK(s_deepest == 2 && s_taken == 2);
    // ... but not by what comes due after the work it did
    Start(20, 12);
    s_ticks = { s_clock, s_clock + Ticks(13) };
    ppc_check_irq(ctx, g_base);
    CHECK(s_deepest == 1 && s_taken == 1);

    // the processor lost in the check itself, before the handler began: the handler's time begins with the
    // check's
    Start(0, 0);
    s_dueMs = 20;
    s_ticks = { s_clock, s_clock + Ticks(5) };
    ppc_check_irq(ctx, g_base);
    CHECK(s_deepest == 1 && s_taken == 1);

    // the decrementer, due while the processor was away: not inside the handler, but after it
    Start(20, 0);
    s_ticks = { s_clock };
    s_decrementerAt = s_clock + Ticks(5);
    ppc_check_irq(ctx, g_base);
    CHECK(s_deepest == 1 && s_decInside == 0 && s_decTaken == 1);
    // ... and inside it when it works that long
    Start(0, 12);
    s_ticks = { s_clock };
    s_decrementerAt = s_clock + Ticks(5);
    ppc_check_irq(ctx, g_base);
    CHECK(s_decInside == 1 && s_decTaken == 1);

    // the OS's idle loop inside a handler (no thread left to run) waits for whatever comes: the clock counts
    Start(20, 0);
    Write32(LOWMEM_RUNNING_THREAD_PTR, 0);
    s_idleLr = s_handlerLr = kIdleReturn;
    s_ticks = { s_clock, s_clock + Ticks(5) };
    ppc_check_irq(ctx, g_base);
    CHECK(s_deepest == 2 && s_taken == 2);

    // interrupts off: nothing is taken, and the next thread switch knows that something waits
    Start(0, 0);
    s_ticks = { s_clock };
    ctx.msr = 0;
    g_irqDeferred = false;
    ppc_check_irq(ctx, g_base);
    CHECK(s_taken == 0 && g_irqDeferred);
    printf("irq time: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
