// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_stack_test (Windows): a thread or a game fiber that runs out of stack still gets its crash
// handler (runtime/platform/win32/stack_reserve.h, fiber.cpp). Each case is a process of its own that
// is meant to crash, or to survive; what counts is how it ended:
//   overflow       calls nested without end, on a thread / on a fiber: the handler runs, with nearly
//                  all of the reserve left, and starts a thread as the program's report does
//   dump           the same on a fiber, and the program's own minidump written then
//                  (win32/host_info.cpp): small, though all 64 MiB of the stack are in use, with the
//                  part of the stack where it stopped
//   frame          a big stack frame nothing probed: it just works, up to the reserve's size
//   small          a thread with a 64 KiB stack still starts and works
//   control        a new fiber made directly, without the reserve: the same frame ends the process with
//                  no handler run, which is the fault this is about
// Usage: recomparch_stack_test (no arguments). Prints each failed check; exits non-zero if any failed.
#include "platform/fiber.h"
#include "platform/win32/stack_reserve.h"

#include "../test_harness/test_harness.h"

#include <cstring>
#include <windows.h>
#include <dbghelp.h>

static const DWORD kHandled = 77, kSurvived = 78, kNoRoom = 79;

// (what host_info.cpp needs of the program)
std::string g_gpuDescription;
extern DWORD g_crashThreadId;
bool Platform_WriteMiniDump(const std::filesystem::path& path, void* exceptionInfo);

static const char* s_case = "";
// the dump a case writes: in this run's own folder, which the program names to the cases it starts (Ended)
static constexpr const wchar_t* kFolder = L"RECOMP_STACK_TEST_DIR";
static std::filesystem::path DumpFile() { const wchar_t* d = _wgetenv(kFolder); return std::filesystem::path(d ? d : L".") / "case.dmp"; }

static DWORD WINAPI ReportThread(void* ep)
{
    if (std::strstr(s_case, "dump")) Platform_WriteMiniDump(DumpFile(), ep);
    return 0;
}

static LONG CALLBACK Handler(EXCEPTION_POINTERS* ep)
{
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    ULONG_PTR low = 0, high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    const ULONG_PTR left = (ULONG_PTR)&low - low;   // the stack below this function
    // what runtime/platform/win32/crash.cpp does on the faulting thread
    g_crashThreadId = GetCurrentThreadId();
    void* frames[62];
    RtlCaptureStackBackTrace(0, 62, frames, nullptr);
    HANDLE t = CreateThread(nullptr, 4u << 20, ReportThread, ep, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    WaitForSingleObject(t, 60000);
    TerminateProcess(GetCurrentProcess(), left >= kThreadStackReserve * 3 / 4 ? kHandled : kNoRoom);
    return EXCEPTION_CONTINUE_SEARCH;
}

static __declspec(noinline) int Nest(volatile char* above)
{
    volatile char here[200];
    here[0] = above[0];
    return Nest(here) + here[1];
}

static __declspec(noinline) void UnprobedFrame(size_t bytes)
{
    __asm__ volatile("movq %%rsp, %%rbx\n\tsubq %0, %%rsp\n\tmovq %%rax, (%%rsp)\n\tmovq %%rbx, %%rsp" : : "r"(bytes) : "rbx", "memory");
}

static void RunCase(void*)
{
    if (std::strstr(s_case, "overflow"))
    {
        volatile char c = 1;
        Nest(&c);
    }
    else if (std::strstr(s_case, "frame-fiber")) UnprobedFrame(900 * 1024);
    else if (std::strstr(s_case, "frame-thread")) UnprobedFrame(200 * 1024);
    TerminateProcess(GetCurrentProcess(), kSurvived);
}
static DWORD WINAPI CaseThread(void*)
{
    RunCase(nullptr);
    return 0;
}

static int Child(const char* which)
{
    s_case = which;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    AddVectoredExceptionHandler(1, Handler);
    const size_t size = 64u << 20;
    if (std::strstr(which, "thread"))
        WaitForSingleObject(CreateThread(nullptr, std::strstr(which, "small") ? 64 * 1024 : size, CaseThread, nullptr,
                                         STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr), INFINITE);
    else
    {
        Fiber_FromThread();
        Fiber_Switch(std::strstr(which, "control") ? CreateFiberEx(64 * 1024, size, FIBER_FLAG_FLOAT_SWITCH, RunCase, nullptr)
                                                   : Fiber_Create(size, RunCase, nullptr));
    }
    return 1;
}

static DWORD Ended(const char* which)
{
    char exe[MAX_PATH];
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string line = std::string("\"") + exe + "\" --case " + which;
    STARTUPINFOA si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return 0;
    if (WaitForSingleObject(pi.hProcess, 60000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 5000);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    std::printf("%-20s ended with %lx\n", which, code);
    return code;
}

static void CheckDump()
{
    std::string d = ReadHostFile(DumpFile());
    std::printf("the dump of a 64 MiB overflow: %zu KB\n", d.size() >> 10);
    CHECK(d.size() > 500 * 1024 && d.size() < 4 * 1024 * 1024);
    void *exception = nullptr, *threads = nullptr;
    CHECK(MiniDumpReadDumpStream(d.data(), ExceptionStream, nullptr, &exception, nullptr));
    CHECK(MiniDumpReadDumpStream(d.data(), ThreadListStream, nullptr, &threads, nullptr));
    if (!exception || !threads) return;
    const auto* e = (const MINIDUMP_EXCEPTION_STREAM*)exception;
    CHECK(e->ExceptionRecord.ExceptionCode == (DWORD)EXCEPTION_STACK_OVERFLOW);
    CONTEXT ctx;
    std::memcpy(&ctx, d.data() + e->ThreadContext.Rva, sizeof(ctx));
    int found = 0;
    const auto* list = (const MINIDUMP_THREAD_LIST*)threads;
    for (ULONG i = 0; i < list->NumberOfThreads; i++)
    {
        const MINIDUMP_THREAD& t = list->Threads[i];
        const auto& m = t.Stack.Memory;
        CHECK((uint64_t)m.Rva + m.DataSize <= d.size());   // (every thread's stack is in the file)
        found += t.ThreadId == e->ThreadId && m.Rva && ctx.Rsp >= t.Stack.StartOfMemoryRange &&
                 ctx.Rsp + 256 * 1024 < t.Stack.StartOfMemoryRange + m.DataSize;
    }
    CHECK(found == 1);
}

int main(int argc, char** argv)
{
    if (argc == 3 && !std::strcmp(argv[1], "--case")) return Child(argv[2]);
    _wputenv_s(kFolder, NewRunFolder("recomparch_stack_test").c_str());
    CHECK(Ended("overflow-thread") == kHandled);
    CHECK(Ended("overflow-fiber") == kHandled);
    CHECK(Ended("overflow-dump-fiber") == kHandled);
    CheckDump();
    CHECK(Ended("frame-thread") == kSurvived);
    CHECK(Ended("frame-fiber") == kSurvived);
    CHECK(Ended("small-thread") == kSurvived);
    CHECK(Ended("control-frame-fiber") == EXCEPTION_ACCESS_VIOLATION);
    // a smaller wish never takes back what is kept
    CHECK(StackReserve_Set(kThreadStackReserve));
    CHECK(StackReserve_Set(4096));
    ULONG kept = 0;
    SetThreadStackGuarantee(&kept);
    CHECK(kept > 4096);
    return TestSummary();
}
