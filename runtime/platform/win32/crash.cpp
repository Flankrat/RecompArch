// SPDX-License-Identifier: GPL-2.0-only
// Crash reports and sampling profilers on Windows: vectored exception handler, dbghelp
// symbols and RtlVirtualUnwind stack walks.
#include "../../kernel/crash.h"
#include "../../crash_report.h"
#include "app_info.h"
#include "../../kernel/threads.h"
#include "../../kernel/memory.h"
#include "../../log.h"
#include "../../cpu/cpu.h"
#include "../platform.h"
#include <filesystem>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <exception>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>
#include <tlhelp32.h>
#include <dbghelp.h>
#include <timeapi.h>
#pragma comment(lib, "dbghelp.lib")

static HANDLE s_guestThread = nullptr;

static LONG CrashReport(EXCEPTION_POINTERS* ep);
struct CrashJob { EXCEPTION_POINTERS* ep; void* frames[62]; USHORT n; };
static CrashJob s_job;
static volatile DWORD s_reportThreadId = 0;   // the thread writing the report (CrashHandler)
static DWORD WINAPI CrashThread(void*) { CrashReport(s_job.ep); return 0; }

// ---------------------------------------------------------------- debug write watch
static uint32_t s_watchAddr = 0;
static int s_watchHits = 0;
static void ProtectWatch(DWORD prot)
{
    uint32_t phys = s_watchAddr & 0x1FFFFFFF;
    uint32_t views[3] = { 0x80000000 | phys, 0xC0000000 | phys, phys };
    for (uint32_t v : views)
    {
        DWORD old;
        VirtualProtect(g_base + (v & ~0xFFFu), 0x1000, prot, &old);
    }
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

void Crash_SetWatch(uint32_t addr)
{
    s_watchAddr = addr;
    ProtectWatch(PAGE_READONLY);
    LOG_INFO("watching writes to guest page of {:08x}", addr);
}

static LONG CALLBACK CrashHandler(EXCEPTION_POINTERS* ep)
{
    DWORD c = ep->ExceptionRecord->ExceptionCode;
    // the write the watch let through (set below, on this thread): what it wrote
    static thread_local struct { bool on; uint32_t ga, fn, lr; } t_pending = {};
    if (c == EXCEPTION_SINGLE_STEP && s_watchAddr)
    {
        if (t_pending.on)
        {
            t_pending.on = false;
            // a value that isn't 0 or a pointer into RAM (8xxxxxxx / 9xxxxxxx) is the kind of
            // write that corrupts a pointer: always logged (up to 40), however many ordinary
            // writes came before it (Batman Begins: a float over OSGetCurrentThread's word)
            uint32_t v = Read32(t_pending.ga & ~3u);
            static int s_oddHits = 0;
            if (v && (v & 0xE0000000) != 0x80000000 && s_oddHits++ < 40)
                LOG_INFO("WATCH: {:08x} = {:08x} (not a RAM pointer) written by ~fn_{:08X} lr={:08x}",
                         t_pending.ga & ~3u, v, t_pending.fn, t_pending.lr);
        }
        ProtectWatch(PAGE_READONLY);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (c == EXCEPTION_ACCESS_VIOLATION && s_watchAddr && ep->ExceptionRecord->ExceptionInformation[0] == 1)
    {
        uintptr_t fa = (uintptr_t)ep->ExceptionRecord->ExceptionInformation[1];
        uint32_t ga = (uint32_t)(fa - (uintptr_t)g_base);
        if ((ga & 0x1FFFF000) == (s_watchAddr & 0x1FFFF000))
        {
            uint32_t fn = Crash_GuestFunctionForHost((uintptr_t)ep->ContextRecord->Rip);
            static uint32_t lastFn = 0, lastLr = 0;
            uint32_t lr = g_curThread ? g_curThread->ctx.lr : 0;
            bool exact = ga - (s_watchAddr & 0x1FFFFFFFu) < 4 || ga - s_watchAddr < 4;   // only the watched word is logged
            // a write that may cover the watched word (up to 8 bytes before it: stfd, a copy)
            uint32_t gp = ga & 0x1FFFFFFF, wp = s_watchAddr & 0x1FFFFFFF;
            bool covers = gp <= wp + 3 && gp + 8 > wp;
            if (exact && (fn != lastFn || lr != lastLr) && s_watchHits++ < 40)
                LOG_INFO("WATCH: write to {:08x} by ~fn_{:08X} lr={:08x} r3={:08x} r4={:08x} r5={:08x}", ga, fn, lr,
                         g_curThread ? g_curThread->ctx.r[3] : 0, g_curThread ? g_curThread->ctx.r[4] : 0, g_curThread ? g_curThread->ctx.r[5] : 0);
            lastFn = fn;
            lastLr = lr;
            if (covers) t_pending = { true, s_watchAddr, fn, lr };   // the word is read after the step
            ProtectWatch(PAGE_READWRITE);
            ep->ContextRecord->EFlags |= 0x100;   // single-step, then re-arm
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (c != EXCEPTION_ACCESS_VIOLATION && c != EXCEPTION_ILLEGAL_INSTRUCTION && c != EXCEPTION_INT_DIVIDE_BY_ZERO &&
        c != EXCEPTION_STACK_OVERFLOW && c != EXCEPTION_PRIV_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    // One report per process: a second thread crashing meanwhile (two at once, or one in
    // the report itself) waits here for the end the first one brings, rather than writing
    // its own fault into the same shared record (s_job) half way through
    static std::atomic_flag s_taken = ATOMIC_FLAG_INIT;
    if (s_taken.test_and_set())
    {
        if (GetCurrentThreadId() == s_reportThreadId) return EXCEPTION_CONTINUE_SEARCH;   // (the report itself crashed)
        Sleep(INFINITE);
    }
    // Capture the faulting stack here (cheap), report from a fresh thread (safe even on stack overflow)
    { extern DWORD g_crashThreadId; g_crashThreadId = GetCurrentThreadId(); }   // for the minidump
    s_job.ep = ep;
    s_job.n = RtlCaptureStackBackTrace(0, 62, s_job.frames, nullptr);
    HANDLE h = CreateThread(nullptr, 4 << 20, CrashThread, nullptr, 0, (LPDWORD)&s_reportThreadId);   // (if it crashes, the 60 s wait ends it)
    WaitForSingleObject(h, 60000);
    { void Gamepad_StopRumble(); Gamepad_StopRumble(); }
    TerminateProcess(GetCurrentProcess(), 2);
    return EXCEPTION_CONTINUE_SEARCH;
}

static LONG CrashReport(EXCEPTION_POINTERS* ep)
{
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
        code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_PRIV_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    static std::atomic<bool> inHandler{ false };
    if (inHandler.exchange(true)) return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t rip = (uintptr_t)ep->ContextRecord->Rip;
    uintptr_t addr = code == EXCEPTION_ACCESS_VIOLATION ? (uintptr_t)ep->ExceptionRecord->ExceptionInformation[1] : 0;
    LOG_ERROR("=== host exception {:08x} at rip={:x} (fault addr {:x}) ===", (uint32_t)code, rip, addr);
    if (g_base && addr >= (uintptr_t)g_base && addr < (uintptr_t)g_base + 0x100000000ull)
        LOG_ERROR("  guest address {:08x}", (uint32_t)(addr - (uintptr_t)g_base));
    // the recompiled function it happened in (named from the recipe's symbols when known)
    uintptr_t first = Crash_FirstHostFunction(), last = Crash_LastHostFunction();
    bool inGame = rip >= first && rip <= last + 0x100000;
    std::string where = inGame ? "in guest function ~" + Crash_GuestLabelForHost(rip) : "in the program's own code";
    LOG_ERROR("  {} (host offset +{:x})", where, inGame ? rip - first : 0);
    // Walk the host stack for more guest frames
    void** frames = s_job.frames;
    USHORT n = s_job.n;
    static bool symInit = false;
    if (!symInit) { SymInitialize(GetCurrentProcess(), nullptr, TRUE); symInit = true; }
    for (USHORT i = 0; i < n; i++)
    {
        alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
        SYMBOL_INFO* si = (SYMBOL_INFO*)buf;
        si->SizeOfStruct = sizeof(SYMBOL_INFO);
        si->MaxNameLen = 255;
        DWORD64 disp = 0;
        const char* nm = SymFromAddr(GetCurrentProcess(), (DWORD64)frames[i], &disp, si) ? si->Name : "?";
        // the module, for frames in system or driver DLLs without symbols (Wine, DXVK)
        char mod[MAX_PATH] = "?";
        HMODULE hm = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)frames[i], &hm))
            GetModuleFileNameA(hm, mod, sizeof(mod));
        const char* base = strrchr(mod, '\\') ? strrchr(mod, '\\') + 1 : mod;
        // the game's code library has no symbols: its frames get the guest function instead
        std::string guest;
        if ((uintptr_t)frames[i] >= first && (uintptr_t)frames[i] <= last + 0x100000)
            guest = "  = " + Crash_GuestLabelForHost((uintptr_t)frames[i]);
        LOG_ERROR("  host frame {:2}: {} {}+{:x} ({}+{:x}){}", i, frames[i], nm, disp, base,
                  hm ? (uintptr_t)frames[i] - (uintptr_t)hm : 0, guest);
    }
    if (g_curThread)
        Crash_DumpContext(g_curThread->ctx);
    // RECOMP_CRASH_DUMPMEM=1: the game's memory too (crash_dump/ next to the exe; game data, for
    // debugging on one's own copy: what the crashing code was reading)
    if (getenv("RECOMP_CRASH_DUMPMEM") && g_base)
    {
        std::filesystem::path dir = Platform_UserDir() / "crash_dump";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (FILE* f = _wfopen((dir / "mem1.bin").c_str(), L"wb")) { fwrite(g_base + 0x80000000, 1, MEM1_SIZE, f); fclose(f); }
        if (FILE* f = _wfopen((dir / "mem2.bin").c_str(), L"wb")) { fwrite(g_base + 0x90000000, 1, MEM2_SIZE, f); fclose(f); }
        LOG_ERROR("  saved the game's memory to {}", dir.string());
    }
    fflush(stdout);
    // the crash report with a minidump (crash_report.h), and the call chain (stack.txt)
    CrashReport_SetHostFrames(rip, frames, n);
    std::filesystem::path report = CrashReport_Write(
        "crash", std::format("host exception {:08x} {} (fault address {:x})", (uint32_t)code, where, addr), ep);
    CrashReport_SessionEnd();
    extern bool g_noMessageBox;
    std::string msg = report.empty() ? std::string("The game crashed. See ") + AppInfo::kName + ".log for details."
                                     : "The game crashed. A crash report was saved in " + report.string() +
                                           " (nothing in it is game data, so it can be shared).";
    if (!g_noMessageBox) MessageBoxA(nullptr, msg.c_str(), AppInfo::kName, MB_ICONERROR);
    return 0;
}

// The program ending on its own, not by a hardware exception: abort() (a library giving up,
// or the C++ runtime's default std::terminate) and an unhandled C++ exception. Neither
// reaches the vectored handler, so without these the program just vanished with no report.
static void StoppedReport(const std::string& what)
{
    static std::atomic<bool> once{ false };
    if (once.exchange(true)) _exit(3);
    LOG_ERROR("=== the program stopped: {} ===", what);
    void* frames[62];
    USHORT n = RtlCaptureStackBackTrace(0, 62, frames, nullptr);
    for (USHORT i = 0; i < n; i++)
    {
        char mod[MAX_PATH] = "?";
        HMODULE hm = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)frames[i], &hm))
            GetModuleFileNameA(hm, mod, sizeof(mod));
        const char* base = strrchr(mod, '\\') ? strrchr(mod, '\\') + 1 : mod;
        LOG_ERROR("  host frame {:2}: {} ({}+{:x})", i, frames[i], base, hm ? (uintptr_t)frames[i] - (uintptr_t)hm : 0);
    }
    fflush(stdout);
    if (n > 1) CrashReport_SetHostFrames((uintptr_t)frames[1], frames + 2, n - 2);   // (from the caller of this)
    std::filesystem::path report = CrashReport_Write("crash", "the program stopped: " + what);
    CrashReport_SessionEnd();
    extern bool g_noMessageBox;
    std::string msg = report.empty() ? std::string("The program stopped unexpectedly. See ") + AppInfo::kName + ".log for details."
                                     : "The program stopped unexpectedly. A crash report was saved in " + report.string() +
                                           " (nothing in it is game data, so it can be shared).";
    if (!g_noMessageBox) MessageBoxA(nullptr, msg.c_str(), AppInfo::kName, MB_ICONERROR);
    _exit(3);
}

static void OnAbort(int) { StoppedReport("abort() was called"); }

static void OnTerminate()
{
    std::string what = "std::terminate";
    if (std::exception_ptr e = std::current_exception())
    {
        try
        {
            std::rethrow_exception(e);
        }
        catch (const std::exception& x)
        {
            what = std::string("an unhandled C++ exception: ") + x.what();
        }
        catch (...)
        {
            what = "an unhandled C++ exception";
        }
    }
    StoppedReport(what);
}

void Crash_Init()
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    Crash_BuildMap();
    AddVectoredExceptionHandler(1, CrashHandler);
    // abort(): by default the release C runtime hands it straight to Windows Error Reporting
    // (a fail-fast nothing in the process sees); without _CALL_REPORTFAULT it raises SIGABRT
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    signal(SIGABRT, OnAbort);
    std::set_terminate(OnTerminate);
}

// ---------------------------------------------------------------- guest thread sampling
bool Crash_GuestThreadKnown() { return s_guestThread != nullptr; }

uintptr_t Crash_SampleGuestPC()
{
    SuspendThread(s_guestThread);
    CONTEXT c{};
    c.ContextFlags = CONTEXT_CONTROL;
    GetThreadContext(s_guestThread, &c);
    ResumeThread(s_guestThread);
    return (uintptr_t)c.Rip;
}

// for more than 3 ms (finds code paths that starve interrupt delivery).
static std::string Crash_SymbolName(uintptr_t rip)
{
    alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
    SYMBOL_INFO* si = (SYMBOL_INFO*)buf;
    si->SizeOfStruct = sizeof(SYMBOL_INFO);
    si->MaxNameLen = 255;
    DWORD64 disp = 0;
    return SymFromAddr(GetCurrentProcess(), rip, &disp, si) ? std::string(si->Name) : std::format("?{:x}", rip);
}

static void IrqStallSampler()
{
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    extern std::atomic<uint64_t> g_lastIrqCheckTb;
    std::map<std::string, int> where;
    int total = 0;
    timeBeginPeriod(1);
    for (int iter = 0;; iter++)
    {
        Sleep(1);
        uint64_t last = g_lastIrqCheckTb.load(std::memory_order_relaxed);
        if (last && Timebase_Now() - last > TB_FREQ * 3 / 1000)
        {
            SuspendThread(s_guestThread);
            CONTEXT c{};
            c.ContextFlags = CONTEXT_FULL;
            GetThreadContext(s_guestThread, &c);
            std::string chain;
            for (int i = 0; i < 6 && c.Rip; i++)
            {
                std::string n = Crash_SymbolName((uintptr_t)c.Rip);
                chain += n + " < ";
                DWORD64 imageBase;
                PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(c.Rip, &imageBase, nullptr);
                if (!rf) break;
                void* hd;
                DWORD64 ef;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, c.Rip, rf, &c, &hd, &ef, nullptr);
            }
            ResumeThread(s_guestThread);
            where[chain]++;
            total++;
        }
        if (iter % 20000 == 19999 && total)
        {
            std::vector<std::pair<int, std::string>> v;
            for (auto& [k, n] : where) v.push_back({ n, k });
            std::sort(v.rbegin(), v.rend());
            LOG_INFO("=== interrupt stalls (>3 ms without polling): {} samples ===", total);
            for (size_t i = 0; i < v.size() && i < 12; i++) LOG_INFO("  {:4}  {}", v[i].first, v[i].second);
        }
    }
}

// RECOMP_SLOW_SAMPLE=1: the scheduler's timer thread calls this when the game thread has
// not reacted to a due event for >3 ms (it is awake anyway, so timing is unchanged).
// Records where the game thread is; logged every 30 s.
static std::mutex s_slowMutex;
static std::map<std::string, int> s_slowWhere;
void Crash_SampleSlowGuest()
{
    if (!s_guestThread) return;
    static bool symInit = false;
    if (!symInit) { symInit = true; SymInitialize(GetCurrentProcess(), nullptr, TRUE); }
    SuspendThread(s_guestThread);
    CONTEXT c{};
    c.ContextFlags = CONTEXT_FULL;
    GetThreadContext(s_guestThread, &c);
    uintptr_t frames[10];
    int nf = 0;
    for (int i = 0; i < 10 && c.Rip; i++)
    {
        frames[nf++] = (uintptr_t)c.Rip;
        DWORD64 imageBase;
        PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(c.Rip, &imageBase, nullptr);
        if (!rf) break;
        void* hd;
        DWORD64 ef;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, c.Rip, rf, &c, &hd, &ef, nullptr);
    }
    ResumeThread(s_guestThread);
    std::string chain;
    for (int i = 0; i < nf; i++) chain += Crash_SymbolName(frames[i]) + " < ";
    std::lock_guard lk(s_slowMutex);
    s_slowWhere[chain]++;
}

static void LogSlowGuest()
{
    std::lock_guard lk(s_slowMutex);
    if (s_slowWhere.empty()) return;
    std::vector<std::pair<int, std::string>> v;
    for (auto& [k, n] : s_slowWhere) v.push_back({ n, k });
    std::sort(v.rbegin(), v.rend());
    LOG_INFO("=== game thread slow to take interrupts (>3 ms): where ===");
    for (size_t i = 0; i < v.size() && i < 10; i++) LOG_INFO("  {:4}  {}", v[i].first, v[i].second);
    s_slowWhere.clear();
}

void Crash_StartSamplers()
{
    if (getenv("RECOMP_SLOW_SAMPLE"))
        std::thread([] { for (;;) { Sleep(30000); LogSlowGuest(); } }).detach();
    if (getenv("RECOMP_IRQ_STALLS")) std::thread(IrqStallSampler).detach();
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &s_guestThread, 0, FALSE, DUPLICATE_SAME_ACCESS);
}

// ---------------------------------------------------------------- sampling profiler
static HANDLE g_gxThreadHandle = nullptr;
bool g_profileGX = false;   // --profile-gx: sample the GX thread instead of the CPU thread

void Crash_SetGxThread()
{
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_gxThreadHandle, 0, FALSE, DUPLICATE_SAME_ACCESS);
}

// A sample's name when the program's symbols have none: a recompiled game function's guest
// address and name (fn_<address>: the game's library has no symbols of its own), else the page
static std::string GameCodeName(uintptr_t rip)
{
    // ("fn_<address> <SDK name>" when the game's symbols name it; a module's: "<module>: <name>")
    if (std::string label = Crash_GuestLabelForHost(rip); label != "(program code)") return label;
    return std::format("?{:x}", rip >> 12 << 12);
}

static void ProfilerThread(int startSec, int durationSec)
{
    Sleep(startSec * 1000);
    HANDLE target = (g_profileGX && g_gxThreadHandle) ? g_gxThreadHandle : s_guestThread;
    std::map<uintptr_t, int> hits, stacks;
    std::map<uint32_t, int> interpHits;   // guest PC (64-byte buckets) seen by the interpreter
    std::vector<std::vector<uintptr_t>> stackSamples;
    int total = 0;
    timeBeginPeriod(1);
    DWORD end = GetTickCount() + durationSec * 1000;
    while (GetTickCount() < end)
    {
        SuspendThread(target);
        CONTEXT c{};
        c.ContextFlags = CONTEXT_FULL;
        GetThreadContext(target, &c);
        hits[(uintptr_t)c.Rip]++;
        { extern volatile uint32_t g_interpPC; interpHits[g_interpPC & ~0x3Fu]++; }
        // walk up to 24 frames for inclusive attribution
        uintptr_t frames[24];
        int nf = 0;
        for (int i = 0; i < 24 && c.Rip; i++)
        {
            frames[nf++] = (uintptr_t)c.Rip;
            DWORD64 imageBase;
            PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(c.Rip, &imageBase, nullptr);
            if (!rf) break;
            void* hd;
            DWORD64 ef;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, c.Rip, rf, &c, &hd, &ef, nullptr);
        }
        ResumeThread(target);
        for (int i = 0; i < nf; i++) stacks[frames[i]]++;
        stackSamples.push_back(std::vector<uintptr_t>(frames, frames + nf));
        total++;
        Sleep(1);
    }
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    std::map<std::string, int> byFunc;
    for (auto& [rip, n] : hits)
    {
        alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
        SYMBOL_INFO* si = (SYMBOL_INFO*)buf;
        si->SizeOfStruct = sizeof(SYMBOL_INFO);
        si->MaxNameLen = 255;
        DWORD64 disp = 0;
        std::string name = SymFromAddr(GetCurrentProcess(), rip, &disp, si) ? si->Name : GameCodeName(rip);
        byFunc[name] += n;
    }
    std::vector<std::pair<int, std::string>> v;
    for (auto& [k, n] : byFunc) v.push_back({ n, k });
    std::sort(v.rbegin(), v.rend());
    LOG_INFO("=== profile: {} samples ===", total);
    for (size_t i = 0; i < v.size() && i < 40; i++)
        LOG_INFO("  {:5.1f}%  {}", 100.0 * v[i].first / total, v[i].second);
    // inclusive: count each function once per sample
    std::map<uintptr_t, std::string> names;
    auto nameOf = [&](uintptr_t rip) -> const std::string& {
        auto it = names.find(rip);
        if (it != names.end()) return it->second;
        alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
        SYMBOL_INFO* si = (SYMBOL_INFO*)buf;
        si->SizeOfStruct = sizeof(SYMBOL_INFO);
        si->MaxNameLen = 255;
        DWORD64 disp = 0;
        return names[rip] = SymFromAddr(GetCurrentProcess(), rip, &disp, si) ? si->Name : GameCodeName(rip);
    };
    std::map<std::string, int> incl;
    for (auto& st : stackSamples)
    {
        std::set<std::string> seen;
        for (uintptr_t r : st) seen.insert(nameOf(r));
        for (auto& n : seen) incl[n]++;
    }
    std::vector<std::pair<int, std::string>> vi;
    for (auto& [k, n] : incl) if (k.rfind("fn_", 0) != 0) vi.push_back({ n, k });
    std::sort(vi.rbegin(), vi.rend());
    LOG_INFO("=== inclusive (host functions) ===");
    for (size_t i = 0; i < vi.size() && i < 50; i++)
        LOG_INFO("  {:5.1f}%  {}", 100.0 * vi[i].first / total, vi[i].second);
    // the game's own functions (recompiled code in the game's library: named by their guest
    // address, which the library's symbols don't give), inclusive too: where a game spends its
    // time, or waits (a loop polling something shows as its function and its callers)
    std::vector<std::pair<int, std::string>> vg;
    for (auto& [k, n] : incl) if (k.rfind("fn_", 0) == 0) vg.push_back({ n, k });
    std::sort(vg.rbegin(), vg.rend());
    LOG_INFO("=== inclusive (game functions) ===");
    for (size_t i = 0; i < vg.size() && i < 40; i++)
        LOG_INFO("  {:5.1f}%  {}", 100.0 * vg[i].first / total, vg[i].second);
    // callers of the wait
    std::map<std::string, int> waitCallers;
    for (auto& st : stackSamples)
    {
        if (st.empty() || nameOf(st[0]).find("Wait") == std::string::npos) continue;
        std::string chain;
        for (size_t i = 1, k = 0; i < st.size() && k < 5; i++)
        {
            const std::string& n = nameOf(st[i]);
            if (n.find("Wait") != std::string::npos) continue;
            chain += n + " < ";
            k++;
        }
        waitCallers[chain]++;
    }
    std::vector<std::pair<int, std::string>> vw;
    for (auto& [k, n] : waitCallers) vw.push_back({ n, k });
    std::sort(vw.rbegin(), vw.rend());
    {
        std::vector<std::pair<int, uint32_t>> vh;
        for (auto& [k, n] : interpHits) if (k) vh.push_back({ n, k });
        std::sort(vh.rbegin(), vh.rend());
        LOG_INFO("=== interpreter guest PCs (last seen, 64-byte buckets) ===");
        for (size_t i = 0; i < vh.size() && i < 15; i++) LOG_INFO("  {:5.1f}%  {:08x}", 100.0 * vh[i].first / total, vh[i].second);
    }
    LOG_INFO("=== wait call chains ===");
    for (size_t i = 0; i < vw.size() && i < 12; i++)
        LOG_INFO("  {:5.1f}%  {}", 100.0 * vw[i].first / total, vw[i].second);
}

void Crash_StartProfiler(int startSec, int durationSec)
{
    std::thread(ProfilerThread, startSec, durationSec).detach();
}

// ---------------------------------------------------------------- window thread hangs
// Windows says "Not responding" when a window's thread hasn't taken its messages for 5
// seconds (IsHungAppWindow). This finds out where: the stuck thread's stack, walked with its
// unwind data while it is suspended.
static void LogStuckStack(HANDLE thread, const char* who, std::string& top)
{
    CONTEXT c{};
    c.ContextFlags = CONTEXT_FULL;
    if (SuspendThread(thread) == (DWORD)-1) return;
    bool ok = GetThreadContext(thread, &c) != FALSE;
    uintptr_t frames[32];
    int n = 0;
    for (int i = 0; ok && i < 32 && c.Rip; i++)
    {
        frames[n++] = (uintptr_t)c.Rip;
        DWORD64 imageBase;
        PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(c.Rip, &imageBase, nullptr);
        if (!rf) break;
        void* hd;
        DWORD64 ef;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, c.Rip, rf, &c, &hd, &ef, nullptr);
    }
    ResumeThread(thread);
    static std::once_flag symOnce;
    std::call_once(symOnce, [] { SymInitialize(GetCurrentProcess(), nullptr, TRUE); });
    LOG_WARN("=== the {} thread is not answering window messages (5 s): its stack ===", who);
    for (int i = 0; i < n; i++)
    {
        alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
        SYMBOL_INFO* si = (SYMBOL_INFO*)buf;
        si->SizeOfStruct = sizeof(SYMBOL_INFO);
        si->MaxNameLen = 255;
        DWORD64 disp = 0;
        const char* nm = SymFromAddr(GetCurrentProcess(), (DWORD64)frames[i], &disp, si) ? si->Name : "?";
        char mod[MAX_PATH] = "?";
        HMODULE hm = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)frames[i], &hm))
            GetModuleFileNameA(hm, mod, sizeof(mod));
        const char* base = strrchr(mod, '\\') ? strrchr(mod, '\\') + 1 : mod;
        LOG_WARN("  frame {:2}: {}+{:x} ({}+{:x})", i, nm, disp, base, hm ? frames[i] - (uintptr_t)hm : 0);
        // the first frames in our own code name the report (system frames say less)
        if (top.size() < 160 && strcmp(nm, "?") != 0) top += std::string(top.empty() ? "" : " < ") + nm;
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
                // (the hub's: when it last looked at its messages, UiWindow_Pump; a few
                // seconds ago means stuck, a fraction of a second means Windows calls it hung
                // although it keeps looking)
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
