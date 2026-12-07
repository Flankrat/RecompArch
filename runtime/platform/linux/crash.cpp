// SPDX-License-Identifier: GPL-2.0-only
// Crash reports on Linux: SIGSEGV/SIGBUS/SIGILL/SIGFPE handler with a host backtrace,
// and the watchdog's guest thread sampling (a signal that reads the interrupted pc).
// The Windows-only debugging aids (--watch, --profile, RECOMP_SLOW_SAMPLE, RECOMP_IRQ_STALLS)
// are not available here.
#include "../../kernel/crash.h"
#include "../../crash_report.h"
#include "app_info.h"
#include "../../kernel/memory.h"
#include "../../kernel/threads.h"
#include "../../log.h"
#include "../platform.h"

#include <atomic>
#include <csignal>
#include <cstring>
#include <cstdlib>
#include <dlfcn.h>
#include <execinfo.h>
#include <pthread.h>
#include <ucontext.h>
#include <unistd.h>

extern bool g_noMessageBox;
void Gamepad_StopRumble();

static std::atomic<bool> s_guestKnown{ false };
static pthread_t s_guestThread;
static std::atomic<uintptr_t> s_sampledPC{ 0 };
static std::atomic<bool> s_sampled{ false };
static const int SIG_SAMPLE = SIGRTMIN + 3;

// the faulting instruction's address from the signal context
#if defined(__x86_64__)
static uintptr_t ContextPC(void* uc) { return (uintptr_t)((ucontext_t*)uc)->uc_mcontext.gregs[REG_RIP]; }
#elif defined(__aarch64__)
static uintptr_t ContextPC(void* uc) { return (uintptr_t)((ucontext_t*)uc)->uc_mcontext.pc; }
#endif

static const char* SignalName(int sig)
{
    switch (sig)
    {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
    case SIGABRT: return "SIGABRT (the program aborted: a library gave up, or an unhandled C++ exception)";
    default: return "signal";
    }
}

// how long the crash handler may take to write its report before the process is ended anyway
static constexpr unsigned kCrashSeconds = 10;

static void CrashHandler(int sig, siginfo_t* si, void* uc)
{
    static std::atomic<bool> inHandler{ false };
    if (inHandler.exchange(true)) _exit(2);
    // What follows (the log, the report's files) isn't async-signal-safe: a crash while this
    // thread held the heap's lock (inside malloc) would wait on it forever, and the game would
    // hang instead of reporting. So a time limit first, with what is safe in a signal handler:
    // the signal's name on stderr (write), and alarm() with SIGALRM's default action, which ends
    // the process if the report isn't done in kCrashSeconds (Dec 5 bug scan).
    {
        const char* name = SignalName(sig);
        const char head[] = "\n=== crash: ";
        (void)!write(STDERR_FILENO, head, sizeof(head) - 1);
        (void)!write(STDERR_FILENO, name, strlen(name));
        (void)!write(STDERR_FILENO, " ===\n", 5);
        struct sigaction dfl{};
        dfl.sa_handler = SIG_DFL;
        sigaction(SIGALRM, &dfl, nullptr);
        alarm(kCrashSeconds);
    }
    uintptr_t rip = ContextPC(uc);
    uintptr_t addr = (sig == SIGSEGV || sig == SIGBUS) ? (uintptr_t)si->si_addr : 0;
    LOG_ERROR("=== host exception {} (code {}) at rip={:x} (fault addr {:x}) ===", SignalName(sig), si->si_code, rip, addr);
    if (g_base && addr >= (uintptr_t)g_base && addr < (uintptr_t)g_base + 0x100000000ull)
        LOG_ERROR("  guest address {:08x}", (uint32_t)(addr - (uintptr_t)g_base));
    // the recompiled function it happened in (named from the recipe's symbols when known)
    uintptr_t first = Crash_FirstHostFunction(), last = Crash_LastHostFunction();
    bool inGame = rip >= first && rip <= last + 0x100000;
    std::string where = inGame ? "in guest function ~" + Crash_GuestLabelForHost(rip) : "in the program's own code";
    LOG_ERROR("  {} (host offset +{:x})", where, inGame ? rip - first : 0);
    void* frames[62];
    int n = backtrace(frames, 62);
    for (int i = 0; i < n; i++)
    {
        Dl_info di{};
        bool ok = dladdr(frames[i], &di) != 0;
        const char* mod = ok && di.dli_fname ? di.dli_fname : "?";
        if (const char* slash = strrchr(mod, '/')) mod = slash + 1;
        uintptr_t symOff = ok && di.dli_saddr ? (uintptr_t)frames[i] - (uintptr_t)di.dli_saddr : 0;
        uintptr_t modOff = ok && di.dli_fbase ? (uintptr_t)frames[i] - (uintptr_t)di.dli_fbase : 0;
        // the game's code library exports nothing: its frames get the guest function instead
        std::string guest;
        if ((uintptr_t)frames[i] >= first && (uintptr_t)frames[i] <= last + 0x100000)
            guest = "  = " + Crash_GuestLabelForHost((uintptr_t)frames[i]);
        LOG_ERROR("  host frame {:2}: {} {}+{:x} ({}+{:x}){}", i, frames[i], ok && di.dli_sname ? di.dli_sname : "?", symOff, mod,
                  modOff, guest);
    }
    if (g_curThread) Crash_DumpContext(g_curThread->ctx);
    fflush(stdout);
    // the crash report (crash_report.h; not async-signal-safe, like the logging above: the
    // process is going down either way)
    CrashReport_SetHostFrames(rip, frames, n);   // (stack.txt: Sentry's stack trace)
    std::filesystem::path report = CrashReport_Write(
        "crash", std::format("host exception {} {} (fault address {:x})", SignalName(sig), where, addr));
    CrashReport_SessionEnd();
    alarm(0);   // (the report is written: the message box below may stay open as long as the player reads it)
    Gamepad_StopRumble();
    if (!g_noMessageBox)
        Platform_ErrorBox(AppInfo::kName, report.empty() ? std::string("The game crashed. See ") + AppInfo::kName + ".log for details."
                                                         : "The game crashed. A crash report was saved in " + report.string() +
                                                               " (nothing in it is game data, so it can be shared).");
    _exit(2);
}

// Each thread that can fault on a full stack needs its own signal stack.
static void AddSignalStack()
{
    stack_t ss{};
    ss.ss_size = 1 << 20;
    ss.ss_sp = malloc(ss.ss_size);
    sigaltstack(&ss, nullptr);
}

static void SampleHandler(int, siginfo_t*, void* uc)
{
    s_sampledPC.store(ContextPC(uc), std::memory_order_relaxed);
    s_sampled.store(true, std::memory_order_release);
}

void Crash_Init()
{
    Crash_BuildMap();
    AddSignalStack();
    // (backtrace's first call loads libgcc's unwinder, which allocates: done here, not first in
    // the crash handler)
    void* prime[1];
    backtrace(prime, 1);
    struct sigaction sa{};
    sa.sa_sigaction = CrashHandler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    // (SIGABRT too: abort() from a library, or std::terminate after an unhandled exception,
    // otherwise ends the program without a report)
    for (int sig : { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT }) sigaction(sig, &sa, nullptr);
    struct sigaction ss{};
    ss.sa_sigaction = SampleHandler;
    ss.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&ss.sa_mask);
    sigaction(SIG_SAMPLE, &ss, nullptr);
}

void Crash_StartSamplers()
{
    if (getenv("RECOMP_SLOW_SAMPLE") || getenv("RECOMP_IRQ_STALLS")) LOG_WARN("RECOMP_SLOW_SAMPLE / RECOMP_IRQ_STALLS are not available on Linux");
    s_guestThread = pthread_self();
    s_guestKnown = true;
}

bool Crash_GuestThreadKnown() { return s_guestKnown; }

uintptr_t Crash_SampleGuestPC()
{
    s_sampled.store(false, std::memory_order_relaxed);
    if (pthread_kill(s_guestThread, SIG_SAMPLE) != 0) return 0;
    for (int i = 0; i < 1000 && !s_sampled.load(std::memory_order_acquire); i++) usleep(50);
    return s_sampled.load(std::memory_order_acquire) ? s_sampledPC.load(std::memory_order_relaxed) : 0;
}

void Crash_SetGxThread() { AddSignalStack(); }

void Crash_SetWatch(uint32_t) { LOG_WARN("--watch is not available on Linux"); }

int Crash_GuestCallers(uint32_t* out, int max)
{
    void* frames[48];
    int n = backtrace(frames, 48), k = 0;
    // only frames in the recompiled code (runtime code after it isn't a guest function)
    uintptr_t first = Crash_FirstHostFunction(), last = Crash_LastHostFunction();
    for (int i = 1; i < n && k < max; i++)   // 0: this function
        if ((uintptr_t)frames[i] >= first && (uintptr_t)frames[i] < last)
            if (uint32_t g = Crash_GuestFunctionForHost((uintptr_t)frames[i]); g && (k == 0 || out[k - 1] != g)) out[k++] = g;
    return k;
}

void Crash_StartProfiler(int, int) { LOG_WARN("--profile is not available on Linux"); }

void Crash_SampleSlowGuest() {}
bool g_profileGX = false;   // --profile-gx (Windows profiler only)

// (Windows only: a window thread there can be frozen by the other process's window sharing
// its input queue; SDL's windows here have no such link)
void Crash_WatchWindowThread(void*, const char*) {}
