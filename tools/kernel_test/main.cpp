// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_kernel_test: checks parts of the guest kernel (runtime/kernel) that run without
// the rest of the program, on made-up guest memory and a made-up clock:
//  * GuestFormat (hle_os.cpp, Dolphin's GetStringVA ported): printf formats with their
//    arguments in GPRs, FPRs and the stack, against the host printf and Dolphin's results;
//  * the scheduler (scheduler.cpp): events run earliest first and only once due, lazy events,
//    cancelling, and the timer thread's sleep and wake decision, without starting that thread;
//  * the OS overrides that decide something (OSFatal's message check, VIGetRetraceCount's
//    repeat count);
//  * the hang watchdog's verdict on a look with no new frame (crash.h).
// The thread, boot and watchdog-thread code needs most of the program around it and is
// checked elsewhere.
// Usage: run recomparch_kernel_test with no arguments. Every check that fails is printed, and the
// exit status is zero only when there were no failures.
#include "kernel_test.h"
#include "../test_harness/test_harness.h"

#include "cpu/ppc_context.h"
#include "game_addrs.h"
#include "kernel/memory.h"

#include <cstdlib>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

void KernelTestCheck(bool ok, int line, const char* file, const std::string& detail)
{
    test_harness_detail::Check(ok, line, file);
    if (!ok) std::printf("    %s\n", detail.c_str());
}

// ---- what the kernel files need from the rest of the program
// A fatal error ends the program there; here it is thrown, so a check can expect one
[[noreturn]] void Fatal(const std::string& s) { throw std::runtime_error(s); }
uint8_t* g_base = nullptr;
// every game address 0, and every game function's original a function that does nothing
static uint32_t s_gameAddrs[(size_t)GA::Count + 1];
const uint32_t* g_gameAddrs = s_gameAddrs;
static void NothingOriginal(PPCContext&, uint8_t*) {}
PPCFunc g_ktOriginals[(size_t)GA::Count + 1];   // (a suite can put its own in)
const PPCFunc* g_ppcOriginals = g_ktOriginals;
// the interrupt-check flag's storage (cpu/game_dll.cpp points it in the program)
static volatile uint32_t s_irqPending = 0;
extern "C" PPCGuestVars g_ppcGuest{&s_irqPending};

int main()
{
    // guest memory: a 4 GiB reservation, with MEM1 (through its cached mirror) usable
#ifndef _WIN32
    void* m = mmap(nullptr, 0x100000000ull, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED)
    {
        std::printf("cannot reserve guest memory\n");
        return 1;
    }
    g_base = (uint8_t*)m;
#else
    g_base = (uint8_t*)VirtualAlloc(nullptr, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS);
    if (!g_base || !VirtualAlloc(g_base + 0x80000000u, MEM1_SIZE, MEM_COMMIT, PAGE_READWRITE))
    {
        std::printf("cannot reserve guest memory\n");
        return 1;
    }
#endif
    for (PPCFunc& f : g_ktOriginals) f = NothingOriginal;

    // each suite on its own; a fatal error that escapes one counts as a failure
    struct Suite
    {
        const char* name;
        void (*run)();
    };
    for (const Suite& s : { Suite{ "GuestFormat", GuestFormatSuite }, Suite{ "scheduler", SchedulerSuite },
                            Suite{ "OS overrides", HleOsSuite }, Suite{ "watchdog verdict", WatchdogSuite } })
    {
        std::printf("-- %s\n", s.name);
        try
        {
            s.run();
        }
        catch (const std::exception& e)
        {
            KernelTestCheck(false, 0, s.name, std::string("fatal error: ") + e.what());
        }
    }
    return TestSummary();
}
