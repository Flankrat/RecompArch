// SPDX-License-Identifier: GPL-3.0-or-later
// Crash handling for Windows (the interface is kernel/crash.h). A vectored exception handler
// turns hardware faults into crash reports, and abort() calls and C++ exceptions that no one
// caught end up in a report too. The file also samples where the guest thread currently is,
// for the watchdog and for diagnostics, runs the memory-write watch that --watch turns on,
// and notices when a window's thread stops responding.
#include "../../kernel/crash.h"
#include "../../crash_report.h"
#include "../../family/family_core.h"
#include "app_info.h"
#include "../../kernel/threads.h"
#include "../../kernel/memory.h"
#include "../../log.h"
#include "../../cpu/cpu.h"
#include "../platform.h"
#include "crash_watch.h"
#include "stack_reserve.h"
#include <filesystem>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <exception>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#include <windows.h>
#include <dbghelp.h>    // SymInitialize / SymFromAddr: function names for host addresses
#include <tlhelp32.h>   // CreateToolhelp32Snapshot: listing this process's threads
#include <timeapi.h>    // timeBeginPeriod: 1 ms sleeps for the stall sampler
#pragma comment(lib, "dbghelp.lib")

namespace fs = std::filesystem;

extern DWORD g_crashThreadId;                     // host_info.cpp: whose stack the minidump shows
extern std::string g_gpuDescription;               // crash_report.cpp: the graphics card
extern std::atomic<uint64_t> g_lastIrqCheckTb;    // kernel/threads.cpp: time of the last interrupt poll
void Gamepad_StopRumble();

// The guest (game) thread: a real handle duplicated by Crash_StartSamplers, null until then
static std::atomic<HANDLE> s_gameThreadHandle{ nullptr };

// What the faulting thread hands to the report thread: the exception and the stack it saw
struct FaultHandoff
{
    EXCEPTION_POINTERS* ep = nullptr;
    void* frames[62] = {};
    USHORT count = 0;
};
static FaultHandoff s_pendingHandoff;
static std::atomic<DWORD> s_reportThreadId{ 0 };   // the thread writing the report (0: none yet)

static LONG WriteCrashReport(EXCEPTION_POINTERS* ep);
static void TellDetails();

// The report thread's entry: writes the report for the exception stored in s_pendingHandoff
static DWORD WINAPI ReportThreadMain(LPVOID)
{
    s_reportThreadId = GetCurrentThreadId();
    WriteCrashReport(s_pendingHandoff.ep);
    return 0;
}

// --watch: one guest address whose page is kept read-only so every write to it faults and
// can be logged; each kind of watch line has its own cap of 40
static std::atomic<bool> s_watchOn{ false };
static uint32_t s_watchedGuestAddress = 0;
static std::atomic<int> s_watchWriteLines{ 0 };   // "write to the watched word" lines so far
static std::atomic<int> s_watchValueLines{ 0 };   // "odd value in the watched word" lines so far
// the last writer to the watched page (any write to it, logged or not): a hit by the same
// function and caller again is not logged twice in a row
static uint32_t s_watchLastFn = 0, s_watchLastLr = 0;

// A write that may have changed the watched word: checked once the write instruction has run
// (on the single-step trap that follows it)
struct WatchPending
{
    bool set = false;
    uint32_t word = 0;   // the watched word's address (4-aligned)
    uint32_t fn = 0;     // guest function that wrote
    uint32_t lr = 0;     // its link register
};
static thread_local WatchPending t_watchPending;

// Sets the protection of the watched guest page in all three places it is mapped (cached,
// uncached and physical view of the same memory)
static void WatchProtect(DWORD prot)
{
    const uint32_t phys = s_watchedGuestAddress & ~0xE0000000u;   // drop the three top bits: the physical address
    for (uint32_t view : { 0x80000000u | phys, 0xC0000000u | phys, phys })
    {
        DWORD old = 0;
        VirtualProtect(g_base + (view & ~0xFFFu), 4096, prot, &old);
    }
}

// The file name (without folder) of the module holding a code address, and how far into
// that module the address is; "?" when no module contains it
static std::string ModuleOf(uintptr_t addr, uintptr_t& offset)
{
    offset = addr;
    HMODULE mod = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)addr, &mod))
        return "?";
    offset = addr - (uintptr_t)mod;
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(mod, path, MAX_PATH);
    if (n == 0) return "?";
    const char* slash = strrchr(path, '\\');
    return slash ? slash + 1 : path;
}

// dbghelp's symbol handler for this process, started on first use
static void EnsureSymbols()
{
    static std::once_flag once;
    std::call_once(once, [] { SymInitialize(GetCurrentProcess(), nullptr, TRUE); });
}

// The function name dbghelp knows for an address and the offset into it; false when none
static bool SymbolAt(uintptr_t addr, std::string& name, uint64_t& displacement)
{
    alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
    SYMBOL_INFO* sym = (SYMBOL_INFO*)buf;
    memset(buf, 0, sizeof(buf));
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 256;
    DWORD64 disp = 0;
    if (!SymFromAddr(GetCurrentProcess(), addr, &disp, sym)) return false;
    name = sym->Name;
    displacement = disp;
    return true;
}

// Walks a stopped thread's stack from its full context using the unwind tables of the
// loaded modules; stops at a function that has no unwind entry. Returns the frame count.
static int UnwindFrames(CONTEXT ctx, uintptr_t* out, int max)
{
    int n = 0;
    while (n < max && ctx.Rip)
    {
        out[n++] = (uintptr_t)ctx.Rip;
        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(ctx.Rip, &imageBase, nullptr);
        if (!entry) break;
        void* handlerData = nullptr;
        DWORD64 establisher = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, ctx.Rip, entry, &ctx, &handlerData, &establisher, nullptr);
    }
    return n;
}

// Suspends a thread, reads its full register state and walks its stack, then resumes it.
// Returns the frame count (0 when the thread could not be stopped or read).
static int SampleThreadStack(HANDLE thread, uintptr_t* out, int max)
{
    if (SuspendThread(thread) == (DWORD)-1) return 0;
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_FULL;
    int n = GetThreadContext(thread, &ctx) ? UnwindFrames(ctx, out, max) : 0;
    ResumeThread(thread);
    return n;
}
int Crash_GuestCallers(uint32_t* out, int max)
{
    void* frames[48];
    int n = RtlCaptureStackBackTrace(1, 48, frames, nullptr), k = 0;   // 1: not this function
    // only frames in the recompiled code (runtime code after it isn't a guest function)
    uintptr_t first = Crash_FirstHostFunction(), last = Crash_LastHostFunction();
    for (int i = 0; i < n && k < max; i++)
        if ((uintptr_t)frames[i] >= first && (uintptr_t)frames[i] < last)
            if (uint32_t g = Crash_GuestFunctionForHost((uintptr_t)frames[i]); g && (k == 0 || out[k - 1] != g)) out[k++] = g;
    return k;
}

void Crash_SetWatch(uint32_t guestAddress)
{
    // remember the address and make its page read-only: each write to it now faults
    s_watchedGuestAddress = guestAddress;
    s_watchOn = true;
    WatchProtect(PAGE_READONLY);
    LOG_INFO("write watch on {:08X}: its page {:08X} is now read-only, writes to it are logged", guestAddress, guestAddress & ~0xFFFu);
}

// The exception codes that mean the program itself crashed; everything else (C++ exceptions,
// debugger events, ...) is left to the handlers further down the chain
static bool IsCrashCode(DWORD code)
{
    switch (code)
    {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_STACK_OVERFLOW:
    case EXCEPTION_PRIV_INSTRUCTION: return true;
    default: return false;
    }
}

// True when address a is 0 to 3 bytes at or after address b (a write starting inside the word)
static bool InWordAt(uint32_t a, uint32_t b) { return a - b < 4; }

static LONG OnCrash(EXCEPTION_POINTERS* ep);

// The first handler Windows calls for any exception in this process
static LONG CALLBACK OnException(EXCEPTION_POINTERS* ep)
{
    const EXCEPTION_RECORD* rec = ep->ExceptionRecord;
    DWORD code = rec->ExceptionCode;

    // --watch: page faults on the watched page and the single steps that follow them
    if (s_watchOn)
    {
        if (code == EXCEPTION_SINGLE_STEP)
        {
            // the write instruction has run: look at the watched word if it may have changed
            if (t_watchPending.set)
            {
                WatchPending p = t_watchPending;
                t_watchPending.set = false;
                uint32_t v = Read32(p.word);
                // a non-zero value that isn't a pointer into RAM is what the watch looks for
                if (v != 0 && (v & 0xE0000000) != 0x80000000 && s_watchValueLines.fetch_add(1) < 40)
                    LOG_INFO("watch: {:08X} now holds {:08X}, written by fn_{:08X} (lr {:08X})", p.word, v, p.fn, p.lr);
            }
            // protect the page again and let the program go on
            WatchProtect(PAGE_READONLY);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (code == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2 && rec->ExceptionInformation[0] == 1)
        {
            uintptr_t fault = (uintptr_t)rec->ExceptionInformation[1];
            // only writes into guest memory, to the watched page (in any of its views)
            if (g_base && fault >= (uintptr_t)g_base && fault - (uintptr_t)g_base < 0x100000000ull)
            {
                uint32_t ga = (uint32_t)(fault - (uintptr_t)g_base);
                if ((ga & 0x1FFFF000) == (s_watchedGuestAddress & 0x1FFFF000))
                {
                    uint32_t fn = Crash_GuestFunctionForHost((uintptr_t)ep->ContextRecord->Rip);
                    uint32_t lr = (g_curThread != nullptr) ? g_curThread->ctx.lr : 0u;
                    uint32_t gp = ga & 0x1FFFFFFF, wp = s_watchedGuestAddress & 0x1FFFFFFF;
                    // a hit: the write starts at the watched word or 1-3 bytes into it (in the
                    // address form it was given or as a physical address); other writes to the
                    // page are let through without a line
                    bool hit = InWordAt(ga, s_watchedGuestAddress) || InWordAt(gp, wp);
                    bool newWriter = fn != s_watchLastFn || lr != s_watchLastLr;
                    s_watchLastFn = fn;   // (remembered for every write to the page)
                    s_watchLastLr = lr;
                    // one line per hit from a new writer, up to this kind's cap
                    if (hit && newWriter && s_watchWriteLines.load() < 40)
                    {
                        s_watchWriteLines++;
                        uint32_t r3 = g_curThread ? g_curThread->ctx.r[3] : 0;
                        uint32_t r4 = g_curThread ? g_curThread->ctx.r[4] : 0;
                        uint32_t r5 = g_curThread ? g_curThread->ctx.r[5] : 0;
                        LOG_INFO("watch: write to {:08X} from fn_{:08X} (lr {:08X}, r3 {:08X}, r4 {:08X}, r5 {:08X})", ga, fn, lr,
                                 r3, r4, r5);
                    }
                    // a write of up to 8 bytes starting at most 7 bytes before the watched
                    // word can reach it: check the word after the write has happened
                    if ((int64_t)gp >= (int64_t)wp - 7 && (int64_t)gp <= (int64_t)wp + 3)
                        t_watchPending = { true, s_watchedGuestAddress & ~3u, fn, lr };
                    // let this one write through: open the page, run one instruction, trap
                    WatchProtect(PAGE_READWRITE);
                    ep->ContextRecord->EFlags |= 0x100;   // the trap flag: single-step
                    return EXCEPTION_CONTINUE_EXECUTION;
                }
            }
        }
    }

    if (!IsCrashCode(code)) return EXCEPTION_CONTINUE_SEARCH;
    return OnCrash(ep);
}

// The fault is one of the program's: its report, and the end
static LONG OnCrash(EXCEPTION_POINTERS* ep)
{
    // only one crash report per process
    static std::atomic<bool> s_crashing{ false };
    if (s_crashing.exchange(true))
    {
        // what adds the details crashed: the report does without them
        if (CrashWatch_IsDetailsThread())
        {
            CrashWatch_DetailsDone();
            for (;;) Sleep(INFINITE);
        }
        // the report thread itself crashed: let Windows deal with it
        if (GetCurrentThreadId() == s_reportThreadId.load()) return EXCEPTION_CONTINUE_SEARCH;
        // another thread: wait here; the first report ends the process
        for (;;) Sleep(INFINITE);
    }

    g_crashThreadId = GetCurrentThreadId();
    s_pendingHandoff.ep = ep;
    // the process that watches this one writes the report, and ends this one (crash_watch.h)
    CrashWatch_Crashed(ep, "", TellDetails);
    // (there is none, or it didn't answer: from inside, as well as it goes)
    // the stack as this thread sees it now (cheap, and fine even on an exhausted stack: every
    // thread keeps some of it back for this, stack_reserve.h)
    s_pendingHandoff.count = RtlCaptureStackBackTrace(0, 62, s_pendingHandoff.frames, nullptr);
    // the report itself runs on a fresh thread with plenty of stack (this one may have none
    // left after a stack overflow)
    DWORD tid = 0;
    HANDLE t = CreateThread(nullptr, 4u << 20, ReportThreadMain, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, &tid);
    if (t)
    {
        WaitForSingleObject(t, 60000);
        CloseHandle(t);
    }
    Gamepad_StopRumble();
    TerminateProcess(GetCurrentProcess(), 2);
    return EXCEPTION_CONTINUE_SEARCH;
}

// Logs everything known about the crash; the result is it in a line, for the report
static std::string LogCrash(EXCEPTION_POINTERS* ep, void* const* frames, int count)
{
    // a console family playing in a library of its own (family/family.h on_crash): its log
    // lines up to the crash reach the log before the report is written from it
    Family_OnCrash();

    const EXCEPTION_RECORD* rec = ep->ExceptionRecord;
    DWORD code = rec->ExceptionCode;
    uintptr_t rip = (uintptr_t)ep->ContextRecord->Rip;
    uintptr_t fault = code == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2 ? (uintptr_t)rec->ExceptionInformation[1] : 0;
    LOG_ERROR("=== crash: exception {:08X} at {:x}, fault address {:x} ===", code, rip, fault);
    // a fault inside the guest's 4 GiB window: which guest address that is
    if (g_base && fault >= (uintptr_t)g_base && fault - (uintptr_t)g_base < 0x100000000ull)
        LOG_ERROR("  the fault address is guest address {:08X}", (uint32_t)(fault - (uintptr_t)g_base));

    // whether it happened in the game's recompiled code, and which game function that is
    uintptr_t first = Crash_FirstHostFunction(), last = Crash_LastHostFunction();
    bool inGame = first && rip >= first && rip <= last + 0x100000;
    std::string where = inGame ? Crash_GuestLabelForHost(rip) : "the program's own code";
    LOG_ERROR("  crashed in {}", where);

    // the crashed thread's host stack, with names where dbghelp has them
    EnsureSymbols();
    for (int i = 0; i < count; i++)
    {
        uintptr_t a = (uintptr_t)frames[i];
        std::string name = "?";
        uint64_t disp = 0;
        SymbolAt(a, name, disp);
        uintptr_t off = 0;
        std::string mod = ModuleOf(a, off);
        std::string guest = first && a >= first && a <= last + 0x100000 ? " = " + Crash_GuestLabelForHost(a) : "";
        LOG_ERROR("  #{:<2} {}+0x{:x} ({}+0x{:x}){}", i, name, disp, mod, off, guest);
    }

    // the guest CPU's registers
    if (g_curThread) Crash_DumpContext(g_curThread->ctx);

    // RECOMP_CRASH_DUMPMEM: also save the game's main and extra RAM for a closer look
    if (getenv("RECOMP_CRASH_DUMPMEM") && g_base)
    {
        fs::path dir = Platform_UserDir() / "crash_dump";
        std::error_code ec;
        fs::create_directories(dir, ec);
        std::ofstream(dir / "mem1.bin", std::ios::binary).write((const char*)(g_base + 0x80000000u), MEM1_SIZE);
        std::ofstream(dir / "mem2.bin", std::ios::binary).write((const char*)(g_base + 0x90000000u), MEM2_SIZE);
        LOG_ERROR("  guest RAM saved to {}", dir.string());
    }

    fflush(stdout);
    return std::format("exception {:08X} in {} (fault address {:x})", code, where, fault);
}

// Without a watcher: logs the crash, writes the crash report and tells the player (runs on the report thread)
static LONG WriteCrashReport(EXCEPTION_POINTERS* ep)
{
    static std::atomic<bool> s_busy{ false };
    if (s_busy.exchange(true)) return 0;
    const std::string what = LogCrash(ep, s_pendingHandoff.frames, s_pendingHandoff.count);
    CrashReport_SetHostFrames((uintptr_t)ep->ContextRecord->Rip, s_pendingHandoff.frames, s_pendingHandoff.count);
    fs::path report = CrashReport_Write("crash", what, ep);
    CrashReport_SessionEnd();

    extern bool g_noMessageBox;
    if (!g_noMessageBox)
    {
        std::string msg = report.empty() ? std::string(AppInfo::kName) + " has crashed. Details are in " + AppInfo::kName + ".log."
                                         : std::string(AppInfo::kName) + " has crashed. A crash report was written to " + report.string() +
                                               "; it contains no game data and is safe to share.";
        MessageBoxA(nullptr, msg.c_str(), AppInfo::kName, MB_ICONERROR);
    }
    return 0;
}

// The program ending on its own, not by a hardware exception: abort() (a library giving up,
// or the C++ runtime's default std::terminate) and an unhandled C++ exception. Neither
// reaches the vectored handler, so without these the program just vanished with no report.
static char s_stoppedWhy[512];

static void LogStopped(void* const* frames, int n)
{
    LOG_ERROR("*** ending abnormally: {} ***", s_stoppedWhy);
    // no symbols here: just which module each return address is in, and where in it
    for (int i = 0; i < n; i++)
    {
        uintptr_t off = 0;
        std::string mod = ModuleOf((uintptr_t)frames[i], off);
        LOG_ERROR("  #{:<2} {}+0x{:x}", i, mod, off);
    }
    fflush(stdout);
}

// What this program can add to the report its watcher has written: the crash's lines in the log, the
// game's functions on the stack and the console's state (on a thread of its own, crash_watch.h)
static void TellDetails()
{
    void* frames[62];
    const int n = CrashWatch_Frames(frames, 62);
    std::string text;
    if (s_pendingHandoff.ep) text = "what " + LogCrash(s_pendingHandoff.ep, frames, n) + "\n";
    else LogStopped(frames, n);
    text += "gpu " + (g_gpuDescription.empty() ? std::string("(not started yet)") : g_gpuDescription) + "\n";
    const uintptr_t first = Crash_FirstHostFunction(), last = Crash_LastHostFunction();
    for (int i = 0; i < n; i++)
        if (const uintptr_t a = (uintptr_t)frames[i]; first && a >= first && a <= last + 0x100000)
            text += std::format("frame {:x} {}\n", a, Crash_GuestLabelForHost(a));
    text += "guest\n" + CrashReport_GuestState();
    LOG_INFO("crash report saved to {}", fs::path(CrashWatch_ReportDir()).filename().string());
    CrashWatch_Details(text);
    Gamepad_StopRumble();
}

static void StoppedReport(const char* what)
{
    if (CrashWatch_IsDetailsThread())
    {
        CrashWatch_DetailsDone();
        for (;;) Sleep(INFINITE);
    }
    static std::atomic<bool> once{ false };
    if (once.exchange(true)) _exit(3);
    snprintf(s_stoppedWhy, sizeof(s_stoppedWhy), "%s", what);
    CrashWatch_Crashed(nullptr, s_stoppedWhy, TellDetails);
    // (no watcher: from inside)
    void* frames[62];
    USHORT n = RtlCaptureStackBackTrace(0, 62, frames, nullptr);
    LogStopped(frames, n);
    if (n > 1) CrashReport_SetHostFrames((uintptr_t)frames[1], frames + 2, n - 2);   // (from the caller of this)
    std::filesystem::path report = CrashReport_Write("crash", std::string("the program stopped: ") + what);
    CrashReport_SessionEnd();
    extern bool g_noMessageBox;   // log.cpp: --nobox and hub children show no dialogs
    std::string msg = report.empty() ? std::format("The game crashed and had to close. The details are in {}.log.", AppInfo::kName)
                                     : "The game crashed and had to close. A crash report was saved to " + report.string() +
                                           ". It holds no game data, so you can share it with the developers.";
    if (!g_noMessageBox) MessageBoxA(nullptr, msg.c_str(), AppInfo::kName, MB_ICONERROR);
    _exit(3);
}

static void OnAbort(int) { StoppedReport("abort() was called"); }

static void OnTerminate()
{
    char what[sizeof(s_stoppedWhy)] = "std::terminate";   // (no std::string: the memory may have run out)
    if (std::exception_ptr e = std::current_exception())
    {
        try
        {
            std::rethrow_exception(e);
        }
        catch (const std::exception& x)
        {
            snprintf(what, sizeof(what), "an unhandled C++ exception: %s", x.what());
        }
        catch (...)
        {
            snprintf(what, sizeof(what), "an unhandled C++ exception");
        }
    }
    StoppedReport(what);
}

// Test aid, never set for players: RECOMP_TEST_CRASH=<kind>:<seconds> makes the game's own thread (a
// GameCube/Wii game's, else the busiest thread the console family's library started) crash that long
// after the start: fault (a bad write), overflow (calls itself for ever) or frame (a 128 KiB stack
// frame nothing probed, then a bad write). The thread is stopped and sent there, wherever it was:
// these faults depend on whose stack it is, so a thread of our own would show nothing.
static __declspec(noinline) int TestOverflow(volatile char* above)
{
    volatile char here[200];
    here[0] = above[0];
    return TestOverflow(here) + here[1];
}
static __declspec(noinline) void TestFault() { *(volatile int*)(uintptr_t)8 = 0; }
static void TestCrashOverflow()
{
    volatile char c = 1;
    TestOverflow(&c);
}
static void TestCrashFrame()
{
    __asm__ volatile("movq %%rsp, %%rbx\n\tsubq $0x20000, %%rsp\n\tmovq %%rax, (%%rsp)\n\tmovq %%rbx, %%rsp" ::: "rbx", "memory");
    TestFault();
}

// The thread of this process that used the most processor time in a second, without the program's
// own (their start address is in the .exe); null: none
static HANDLE BusiestFamilyThread()
{
    using QueryFn = LONG(WINAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    const auto query = (QueryFn)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread");
    std::unordered_map<DWORD, uint64_t> before;
    HANDLE best = nullptr;
    for (int pass = 0; query && pass < 2; pass++)
    {
        uint64_t most = 0;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 te{ sizeof(te) };
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
        {
            if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
            HANDLE t = OpenThread(THREAD_ALL_ACCESS, FALSE, te.th32ThreadID);
            if (!t) continue;
            void* start = nullptr;
            query(t, 9 /* ThreadQuerySetWin32StartAddress */, &start, sizeof(start), nullptr);
            HMODULE mod = nullptr;
            GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)start, &mod);
            FILETIME made, ended, kernel, user;
            GetThreadTimes(t, &made, &ended, &kernel, &user);
            const uint64_t used = ((uint64_t)user.dwHighDateTime << 32) | user.dwLowDateTime;
            const uint64_t inSecond = used - (pass ? before[te.th32ThreadID] : used);
            if (!pass) before[te.th32ThreadID] = used;
            else if (mod != GetModuleHandleW(nullptr) && inSecond > most)
            {
                if (best) CloseHandle(best);
                best = t, most = inSecond;
                continue;
            }
            CloseHandle(t);
        }
        CloseHandle(snap);
        if (!pass) Sleep(1000);
    }
    return best;
}

static void TestCrashThread(std::string kind, int seconds)
{
    Sleep((DWORD)seconds * 1000);
    HANDLE t = s_gameThreadHandle.load();
    if (!t) t = BusiestFamilyThread();
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_CONTROL;
    if (!t || SuspendThread(t) == (DWORD)-1 || !GetThreadContext(t, &ctx))
    {
        LOG_WARN("RECOMP_TEST_CRASH: no game thread to crash");
        return;
    }
    // (past what the stopped function may keep below its stack pointer, aligned as after a call)
    ctx.Rsp = ((ctx.Rsp - 512) & ~(DWORD64)15) - 8;
    ctx.Rip = (DWORD64)(kind == "overflow" ? &TestCrashOverflow : kind == "frame" ? &TestCrashFrame : &TestFault);
    const DWORD id = GetThreadId(t);
    const BOOL sent = SetThreadContext(t, &ctx);
    ResumeThread(t);
    LOG_INFO("RECOMP_TEST_CRASH: thread {} sent to crash now ({}, {})", id, kind, sent ? "ok" : "failed");
}

static void CatchEnds();

// What nobody handled (Crash_InitProgram)
static LPTOP_LEVEL_EXCEPTION_FILTER s_nextFilter = nullptr;
static LONG WINAPI OnUnhandled(EXCEPTION_POINTERS* ep)
{
    if (IsCrashCode(ep->ExceptionRecord->ExceptionCode)) return OnCrash(ep);
    return s_nextFilter ? s_nextFilter(ep) : EXCEPTION_CONTINUE_SEARCH;   // (the C++ runtime's: it calls std::terminate)
}

void Crash_InitProgram(bool playsGame)
{
    // no system dialogs for missing drives or faults: this program reports them itself
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    CrashWatch_Start();
    // only what nobody else handled: in the hub a driver or a system library may catch faults of its own
    // (a game's Crash_Init looks at every fault first, as its console needs)
    s_nextFilter = SetUnhandledExceptionFilter(OnUnhandled);
    CatchEnds();
    // test aid, never set for players: RECOMP_TEST_CRASH=hub:<seconds>, the hub crashes that long after its start
    if (const char* test = getenv("RECOMP_TEST_CRASH"); test && !playsGame && strncmp(test, "hub:", 4) == 0)
        std::thread([seconds = atoi(test + 4)] { Sleep((DWORD)seconds * 1000); TestFault(); }).detach();
}

// The program ending by abort() or an exception nobody caught
static void CatchEnds()
{
    // let abort() raise SIGABRT (handled below) instead of printing and going to Windows
    // Error Reporting
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    signal(SIGABRT, OnAbort);
    std::set_terminate(OnTerminate);
}

void Crash_Init()
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    Crash_BuildMap();
    AddVectoredExceptionHandler(1, OnException);   // 1: ahead of every other handler
    CatchEnds();
    if (const char* test = getenv("RECOMP_TEST_CRASH"); test && strncmp(test, "hub:", 4) != 0)
        if (const char* colon = strchr(test, ':'))
            std::thread(TestCrashThread, std::string(test, colon), atoi(colon + 1)).detach();
}

// ---------------------------------------------------------------- sampling the guest thread

bool Crash_GuestThreadKnown() { return s_gameThreadHandle.load() != nullptr; }

uintptr_t Crash_SampleGuestPC()
{
    // stop the guest thread for a moment and read its instruction pointer
    HANDLE t = s_gameThreadHandle.load();
    if (!t || SuspendThread(t) == (DWORD)-1) return 0;
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_CONTROL;
    BOOL ok = GetThreadContext(t, &ctx);
    ResumeThread(t);
    return ok ? (uintptr_t)ctx.Rip : 0;
}

// A host code address as a name: dbghelp's function name, else "?" and the address in hex
static std::string SymName(uintptr_t rip)
{
    std::string name;
    uint64_t disp = 0;
    if (SymbolAt(rip, name, disp)) return name;
    return std::format("?{:x}", rip);
}

// The sampled stack as one line, innermost first: "a < b < c"
static std::string ChainOf(const uintptr_t* frames, int n)
{
    std::string chain;
    for (int i = 0; i < n; i++) chain += (i ? " < " : "") + SymName(frames[i]);
    return chain;
}

// Logs the most frequent chains of a count table, most frequent first
static void LogTopChains(const std::unordered_map<std::string, int>& counts, size_t top)
{
    std::vector<std::pair<std::string, int>> sorted(counts.begin(), counts.end());
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    if (sorted.size() > top) sorted.resize(top);
    for (const auto& [chain, n] : sorted) LOG_INFO("  {:>6}  {}", n, chain);
}

// RECOMP_IRQ_STALLS: every millisecond, if the guest has gone more than 3 ms without polling
// for interrupts, records where it is; the most common places go to the log now and then
static void PollGapProbe()
{
    EnsureSymbols();
    timeBeginPeriod(1);   // so Sleep(1) really sleeps about 1 ms
    std::unordered_map<std::string, int> counts;
    uint64_t total = 0;
    for (uint64_t iter = 1;; iter++)
    {
        Sleep(1);
        uint64_t lastPoll = g_lastIrqCheckTb.load(std::memory_order_relaxed);
        uint64_t now = Timebase_Now();
        HANDLE t = s_gameThreadHandle.load();
        if (t && lastPoll && now > lastPoll && now - lastPoll > TB_FREQ * 3 / 1000)
        {
            uintptr_t frames[6];
            int n = SampleThreadStack(t, frames, 6);
            if (n > 0)
            {
                counts[ChainOf(frames, n)]++;
                total++;
            }
        }
        if (iter % 20000 == 0 && total)
        {
            LOG_INFO("interrupt polling stalls (over 3 ms): {} samples, most frequent places:", total);
            LogTopChains(counts, 12);
        }
    }
}

// RECOMP_SLOW_SAMPLE: where the guest thread was each time the scheduler sampled it
static std::mutex s_lagTableLock;
static std::unordered_map<std::string, int> s_slowChains;

void Crash_SampleSlowGuest()
{
    HANDLE t = s_gameThreadHandle.load();
    if (!t) return;
    EnsureSymbols();
    uintptr_t frames[10];
    int n = SampleThreadStack(t, frames, 10);
    if (n == 0) return;
    std::string chain = ChainOf(frames, n);   // (named after the thread runs again)
    std::lock_guard g(s_lagTableLock);
    s_slowChains[chain]++;
}

// Logs the slow-guest samples gathered since the last call and starts a new table
static void FlushLagTable()
{
    std::lock_guard g(s_lagTableLock);
    if (s_slowChains.empty()) return;
    LOG_INFO("guest thread samples since the last table (most frequent first):");
    LogTopChains(s_slowChains, 10);
    s_slowChains.clear();
}

void Crash_StartSamplers()
{
    // the samplers are diagnostics, each switched on by its environment variable
    if (getenv("RECOMP_SLOW_SAMPLE"))
        std::thread([] {
            for (;;)
            {
                Sleep(30000);
                FlushLagTable();
            }
        }).detach();
    if (getenv("RECOMP_IRQ_STALLS")) std::thread(PollGapProbe).detach();
    // the calling thread is the guest thread: keep a real handle to it (GetCurrentThread is
    // only a stand-in that means "me" to whoever uses it)
    HANDLE self = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self, 0, FALSE, DUPLICATE_SAME_ACCESS);
    s_gameThreadHandle = self;
}

// --profile-gx: main.cpp still sets the flag and the GX thread still registers itself, but
// the sampling profiler that used them has been removed
static HANDLE s_gxThread = nullptr;
bool g_profileGX = false;

void Crash_SetGxThread()
{
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &s_gxThread, 0, FALSE, DUPLICATE_SAME_ACCESS);
}

void Crash_StartProfiler(int, int)
{
    LOG_WARN("--profile: the sampling profiler has been removed from this build; no samples will be taken");
}

// ---------------------------------------------------------------- window-thread hang watch

// Logs where a thread that stopped answering its window messages is stuck, and appends the
// first named frames to `top` (for the hang report's one-line summary)
static void LogStuckStack(HANDLE thread, const char* who, std::string& top)
{
    uintptr_t frames[32];
    if (SuspendThread(thread) == (DWORD)-1) return;   // can't stop it: nothing to show
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_FULL;
    int n = GetThreadContext(thread, &ctx) ? UnwindFrames(ctx, frames, 32) : 0;
    ResumeThread(thread);
    EnsureSymbols();
    LOG_WARN("the {} thread has not handled its window messages for 5 s; its stack:", who);
    for (int i = 0; i < n; i++)
    {
        std::string name;
        uint64_t disp = 0;
        bool named = SymbolAt(frames[i], name, disp);
        uintptr_t off = 0;
        std::string mod = ModuleOf(frames[i], off);
        LOG_WARN("  #{:<2} {}+0x{:x} ({}+0x{:x})", i, named ? name : "?", disp, mod, off);
        if (named && top.size() < 160) top += (top.empty() ? "" : " < ") + name;
    }
}

// Every thread of this process that has windows, and which of its windows Windows calls hung:
// a window of another thread that shares the hub's input queue (an owner or parent in
// another thread joins their input) and stops taking its messages makes the hub's window
// "Not responding" too
static void LogWindowThreads()
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te{ sizeof(te) };
    DWORD pid = GetCurrentProcessId();
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
    {
        if (te.th32OwnerProcessID != pid) continue;
        struct Ctx
        {
            DWORD tid;
            int n = 0;
        } ctx{ te.th32ThreadID };
        EnumThreadWindows(
            te.th32ThreadID,
            [](HWND w, LPARAM lp) -> BOOL {
                Ctx& c = *(Ctx*)lp;
                char cls[64] = "?";
                GetClassNameA(w, cls, sizeof(cls));
                if (c.n++ < 8)
                    LOG_WARN("  thread {}: window {:x} \"{}\"{}{}", c.tid, (uintptr_t)w, cls, IsWindowVisible(w) ? " visible" : "",
                             IsHungAppWindow(w) ? " HUNG" : "");
                return TRUE;
            },
            (LPARAM)&ctx);
    }
    CloseHandle(snap);
}

void Crash_WatchWindowThread(void* window, const char* who)
{
    HANDLE self = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self, 0, FALSE, DUPLICATE_SAME_ACCESS);
    HWND hwnd = (HWND)window;
    std::thread([hwnd, self, who] {
        Thread_SetPriority(ThreadPriority::BelowNormal);
        bool reported = false, hung = false;
        int samples = 0;   // stacks logged in this hang
        while (IsWindow(hwnd))
        {
            Sleep(1000);
            bool now = IsHungAppWindow(hwnd) != FALSE;
            if (now)
            {
                // g_uiPumpMs is when the hub last handled its messages (UiWindow_Pump). If that
                // is seconds ago, the hub really is stuck; if it is under a second, Windows has
                // called the window hung although the hub is still doing its work.
                extern std::atomic<uint64_t> g_uiPumpMs;
                if (!strcmp(who, "hub") && (!hung || samples < 3))
                    LOG_WARN("the hub last looked at its window messages {} ms ago", GetTickCount64() - g_uiPumpMs.load());
            }
            // a later sample of a hang that goes on: whether the thread is stuck in one place
            if (now && hung && samples > 0 && samples < 3)
            {
                std::string unused;
                LogStuckStack(self, who, unused);
                samples++;
            }
            if (now && !hung)
            {
                std::string top;
                LogStuckStack(self, who, top);
                LOG_WARN("windows of this process's threads (this thread: {}):", GetThreadId(self));
                LogWindowThreads();
                samples = 1;
                if (!reported)
                {
                    reported = true;
                    CrashReport_Write("hang", std::format("the {} stopped responding (5 s without taking its window messages): {}", who,
                                                          top.empty() ? "(no symbols)" : top));
                }
            }
            if (!now && hung) LOG_INFO("the {} thread answers window messages again", who);
            hung = now;
        }
        CloseHandle(self);
    }).detach();
}
