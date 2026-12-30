// SPDX-License-Identifier: GPL-3.0-or-later
// Linux/Android/macOS crash handling: a signal handler that logs where the program faulted, walks
// the host stack, writes a crash report and tells the player; plus the guest-pc sampler the
// watchdog uses (a real-time signal sent to the guest thread).
#include "../../crash_report.h"
#include "../../family/family_core.h"
#include "app_info.h"
#include "../../kernel/crash.h"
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
#include <filesystem>
#include <format>
#include <pthread.h>
#include <string>
#ifdef __APPLE__
#include <sys/ucontext.h>   // (macOS: <ucontext.h> is for swapcontext, which this doesn't use)
#else
#include <ucontext.h>
#endif
#include <unistd.h>

extern bool g_noMessageBox;     // --no-message-box: no dialog after a crash
void Gamepad_StopRumble();      // input/gamepad.h: all motors off

// The guest thread (the one Crash_SampleGuestPC interrupts), and whether it is known yet.
static pthread_t s_samplingTarget;
static std::atomic<bool> s_samplingTargetSet{false};
// What the sample handler leaves behind: the interrupted pc, and a flag that it ran.
static std::atomic<uintptr_t> s_sampledPc{0};
static std::atomic<bool> s_addressStored{false};
// The real-time signal used to interrupt the guest thread for a sample.
#ifdef __APPLE__
static int SampleSignal() { return SIGUSR2; }   // (macOS has no real-time signals)
#else
static int SampleSignal() { return SIGRTMIN + 3; }
#endif

// the faulting instruction's address from the signal context
#if defined(__APPLE__) && defined(__aarch64__)
static uintptr_t ContextPc(const ucontext_t* uc) { return (uintptr_t)uc->uc_mcontext->__ss.__pc; }
#elif defined(__x86_64__)
static uintptr_t ContextPc(const ucontext_t* uc) { return (uintptr_t)uc->uc_mcontext.gregs[REG_RIP]; }
#elif defined(__aarch64__)
static uintptr_t ContextPc(const ucontext_t* uc) { return (uintptr_t)uc->uc_mcontext.pc; }
#else
#error "crash handler: no pc-from-context for this CPU"
#endif

// A readable name for a fatal signal (for the log, stderr and the report).
static const char* DescribeSignal(int sig)
{
    switch (sig)
    {
    case SIGSEGV: return "SIGSEGV (invalid memory access)";
    case SIGBUS: return "SIGBUS (bad memory access)";
    case SIGILL: return "SIGILL (illegal instruction)";
    case SIGTRAP: return "SIGTRAP (the program stopped itself: a check in its code failed)";
    case SIGFPE: return "SIGFPE (arithmetic fault)";
    case SIGABRT: return "SIGABRT (aborted: a library gave up, or a C++ exception was never caught)";
    default: return "signal";
    }
}

// how long the crash handler may take to write its report before the process is ended anyway
static constexpr unsigned kCrashSeconds = 10;

// The handler for the fatal signals: logs, writes the report, shows the box, ends the process.
static void OnFatalSignal(int sig, siginfo_t* info, void* ucv)
{
    // Only the first thread that crashes reports. A fault inside this handler itself: give up at once
    // instead of looping. Another thread's (one fault often makes several threads fall over each other):
    // it waits here, or it would end the process before the report is written; that ends with the first
    // one's report, or with its time limit below.
    static std::atomic<pid_t> s_reporting{0};
    pid_t reporter = 0;
#ifdef __APPLE__
    const pid_t me = (pid_t)pthread_mach_thread_np(pthread_self());   // (a thread's number there)
#else
    const pid_t me = gettid();
#endif
    if (!s_reporting.compare_exchange_strong(reporter, me))
    {
        if (reporter == me) _exit(2);
        for (;;) pause();
    }
    // What follows (the log, the report's files) isn't async-signal-safe: a crash while this
    // thread held the heap's lock (inside malloc) would wait on it forever, and the game would
    // hang instead of reporting. So a time limit first, with what is safe in a signal handler:
    // the signal's name on stderr (write), and alarm() with SIGALRM's default action, which ends
    // the process if the report isn't done in kCrashSeconds (Dec 5 bug scan).
    {
        const char* name = DescribeSignal(sig);
        const char head[] = "\n=== crash: ";
        (void)!write(STDERR_FILENO, head, sizeof(head) - 1);
        (void)!write(STDERR_FILENO, name, strlen(name));
        (void)!write(STDERR_FILENO, " ===\n", 5);
        struct sigaction dfl{};
        dfl.sa_handler = SIG_DFL;
        sigaction(SIGALRM, &dfl, nullptr);
        alarm(kCrashSeconds);
    }
    // a console family playing in a library of its own (family/family.h on_crash, the Xbox 360 on
    // Android and Linux): its log lines up to the crash reach the log before the report is
    // written from it, as on Windows (win32/crash.cpp)
    Family_OnCrash();
    // Where it happened, and (for bad memory accesses) the address that was touched.
    uintptr_t rip = ContextPc((const ucontext_t*)ucv);
    uintptr_t addr = (sig == SIGSEGV || sig == SIGBUS) ? (uintptr_t)info->si_addr : 0;
    LOG_ERROR("CRASH: {} (code {}) at pc {:#x}, fault address {:#x}", DescribeSignal(sig), info->si_code, rip, addr);
    // A fault inside the guest's 4 GiB window: say which guest address that is.
    if (g_base && addr >= (uintptr_t)g_base && addr < (uintptr_t)g_base + 0x100000000ull)
        LOG_ERROR("  that is guest address {:08x}", (uint32_t)(addr - (uintptr_t)g_base));
    // the recompiled function it happened in (named from the recipe's symbols when known)
    uintptr_t first = Crash_FirstHostFunction(), last = Crash_LastHostFunction();
    bool inGame = rip >= first && rip <= last + 0x100000;
    std::string where = inGame ? "in guest function ~" + Crash_GuestLabelForHost(rip) : "in the program's own code";
    if (inGame)
        LOG_ERROR("  {} (host offset {:#x} from the first recompiled function)", where, rip - first);
    else
        LOG_ERROR("  {}", where);
    // The host call chain: module, symbol and offsets for each return address.
    constexpr int kMaxReturnAddresses = 62;
    constexpr uintptr_t kGuestSlack = 0x100000;
    constexpr const char* kNoSymbol = "<no symbol>";
    constexpr const char* kNoModule = "?";
    constexpr const char* kGuestSuffixPrefix = "  = ";
    void* frames[kMaxReturnAddresses];
    const int n = backtrace(frames, kMaxReturnAddresses);
    for (int chainPos = 0; chainPos < n; ++chainPos)
    {
        void* const frame = frames[chainPos];
        const uintptr_t address = reinterpret_cast<uintptr_t>(frame);
        Dl_info lookup{};
        const bool lookupOk = dladdr(frame, &lookup) != 0;

        const char* symbolName = (lookupOk && lookup.dli_sname) ? lookup.dli_sname : kNoSymbol;
        uintptr_t symbolDistance = 0;
        if (lookupOk && lookup.dli_saddr)
            symbolDistance = address - reinterpret_cast<uintptr_t>(lookup.dli_saddr);

        const char* moduleName = kNoModule;
        if (lookupOk && lookup.dli_fname)
        {
            const char* lastSlash = strrchr(lookup.dli_fname, '/');
            moduleName = lastSlash ? lastSlash + 1 : lookup.dli_fname;
        }
        uintptr_t moduleDistance = 0;
        if (lookupOk && lookup.dli_fbase)
            moduleDistance = address - reinterpret_cast<uintptr_t>(lookup.dli_fbase);

        std::string guestSuffix;
        if (address >= first && address <= last + kGuestSlack)
            guestSuffix = std::string(kGuestSuffixPrefix) + Crash_GuestLabelForHost(address);

        LOG_ERROR("  #{:<2} {} in {} at sym+0x{:x}, {}+0x{:x}{}", chainPos, frame, symbolName, symbolDistance,
                  moduleName, moduleDistance, guestSuffix);
    }
    // If a guest thread was on the CPU, dump its registers too.
    if (g_curThread) Crash_DumpContext(g_curThread->ctx);
    fflush(stdout);
    // Write the crash report (crash_report.h). Like the logging, this is not safe inside a
    // signal handler; it is accepted because the process ends right after.
    CrashReport_SetHostFrames(rip, frames, n);   // (becomes stack.txt, the trace Sentry shows)
    std::filesystem::path report = CrashReport_Write(
        "crash", std::format("host exception {} {} (fault address {:x})", DescribeSignal(sig), where, addr));
    CrashReport_SessionEnd();
    alarm(0);   // (report done: the watchdog is off, so the box can stay up while the player reads)
    Gamepad_StopRumble();   // otherwise a rumbling pad keeps shaking behind the message box
    if (!g_noMessageBox)
        Platform_ErrorBox(AppInfo::kName,
            report.empty()
                ? std::format("The game crashed and had to close. The details are in {}.log.", AppInfo::kName)
                : std::format("The game crashed and had to close. A crash report was saved to {}\n"
                              "The report contains no game files or game data, so it is fine to send it to the developers.",
                              report.string()));
    _exit(2);
}

// Gives the calling thread its own 1 MiB signal stack, so a stack overflow can still be reported.
static void UseAltStack()
{
    stack_t ss{};
    ss.ss_size = 1 << 20;
    ss.ss_sp = malloc(ss.ss_size);
    if (!ss.ss_sp) return;
    ss.ss_flags = 0;
    sigaltstack(&ss, nullptr);
}

// Runs on the guest thread when Crash_SampleGuestPC signals it: note where it was.
static void NoteInterruptedAddress(int, siginfo_t*, void* ucv)
{
    s_sampledPc.store(ContextPc((const ucontext_t*)ucv), std::memory_order_relaxed);
    s_addressStored.store(true, std::memory_order_release);
}

void Crash_Init()
{
    Crash_BuildMap();
    UseAltStack();
    // backtrace() allocates on its first call (it loads the unwinder): do that now, not in a crash.
    void* warm[1];
    backtrace(warm, 1);
    // The fatal signals, on the alternate stack. (SIGTRAP: what a compiler's __builtin_trap arrives as on ARM; on a PC that is SIGILL)
    struct sigaction sa{};
    sa.sa_sigaction = OnFatalSignal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE, SIGABRT}) sigaction(sig, &sa, nullptr);
    // The sampling signal.
    struct sigaction ss{};
    ss.sa_sigaction = NoteInterruptedAddress;
    ss.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&ss.sa_mask);
    sigaction(SampleSignal(), &ss, nullptr);
}

void Crash_StartSamplers()
{
    // These two debugging aids exist only in the Windows build.
    if (getenv("RECOMP_SLOW_SAMPLE") || getenv("RECOMP_IRQ_STALLS"))
        LOG_WARN("RECOMP_SLOW_SAMPLE and RECOMP_IRQ_STALLS only work on Windows; ignored here");
    // The calling thread is the guest thread.
    s_samplingTarget = pthread_self();
    s_samplingTargetSet = true;
}

bool Crash_GuestThreadKnown() { return s_samplingTargetSet; }

uintptr_t Crash_SampleGuestPC()
{
    s_addressStored.store(false, std::memory_order_relaxed);
    if (pthread_kill(s_samplingTarget, SampleSignal()) != 0) return 0;
    // Wait up to about 50 ms for the handler to answer.
    for (int i = 0; i < 1000; i++)
    {
        if (s_addressStored.load(std::memory_order_acquire)) return s_sampledPc.load(std::memory_order_relaxed);
        usleep(50);
    }
    return 0;
}

// The GX thread may overflow its stack too: it gets its own signal stack.
void Crash_SetGxThread() { UseAltStack(); }

void Crash_SetWatch(uint32_t)
{
    LOG_WARN("--watch only works on Windows; ignored here");
}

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

void Crash_StartProfiler(int, int)
{
    LOG_WARN("--profile only works on Windows; ignored here");
}

// (Windows only: samples a guest thread that runs slowly)
void Crash_SampleSlowGuest() {}

bool g_profileGX = false;   // --profile-gx

// (Windows only: a window thread there can be frozen by the other process's window sharing
// its input queue; SDL's windows here have no such link)
void Crash_WatchWindowThread(void*, const char*) {}
