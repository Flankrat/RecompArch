// SPDX-License-Identifier: GPL-3.0-or-later
// A program that uses memory that isn't there (an empty pointer, the end of its stack) ends, as on the console;
// the PC's program goes on.
//
// The console's 4 GiB are set aside among the PC's addresses, and parts nobody asked for can't be touched
// (lv2_memory.cpp). So translated code needs no check of its own: the PC's processor notices, and the PC's system
// calls the function below. In there hardly anything is allowed, so it only changes where the thread goes on
// when it returns: in EndHere(), an ordinary function on the same stack, which ends the program like a trap does.
// Anything else that goes wrong is left to whoever handled it before.
#include "lv2.h"

#include <cstdio>
#include <iterator>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#ifdef __APPLE__
#include <sys/ucontext.h> // (<ucontext.h> there wants _XOPEN_SOURCE for routines this file doesn't use)
#else
#include <ucontext.h>
#endif
#endif

namespace ps3::lv2
{
Thread* Threads_Current(); // lv2_threads.cpp; nullptr: no thread of the program has its turn

namespace
{
thread_local bool t_runs_programs = false; // the PC's thread RunProgram is on
uint32_t s_address = 0;

[[noreturn]] void EndHere()
{
    char text[160];
    std::snprintf(text, sizeof text, "The program used memory that isn't there: address %08X, in thread \"%.28s\".", s_address, Self().name.c_str());
    EndProgram(End::Fault, 0, text);
}
bool Ours(uint64_t address)
{
    const uint64_t first = uint64_t(uintptr_t(g_memory));
    if (!t_runs_programs || !Threads_Current() || address < first || address - first > 0xFFFFFFFF) return false;
    s_address = uint32_t(address - first);
    return true;
}
// Room for what the interrupted code keeps below its stack pointer, then aligned as at the start of a function
uint64_t StackFor(uint64_t stack) { return (stack - 512) & ~uint64_t(15); }

#ifdef _WIN32
LONG CALLBACK Notice(EXCEPTION_POINTERS* e)
{
    const EXCEPTION_RECORD& r = *e->ExceptionRecord;
    if (r.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r.NumberParameters < 2 || !Ours(r.ExceptionInformation[1])) return EXCEPTION_CONTINUE_SEARCH;
#if defined(_M_ARM64) || defined(__aarch64__)
    e->ContextRecord->Sp = StackFor(e->ContextRecord->Sp);
    e->ContextRecord->Pc = DWORD64(uintptr_t(&EndHere));
#else
    e->ContextRecord->Rsp = StackFor(e->ContextRecord->Rsp) - 8;
    e->ContextRecord->Rip = DWORD64(uintptr_t(&EndHere));
#endif
    return EXCEPTION_CONTINUE_EXECUTION;
}
#else
// macOS reports memory that is set aside but not usable as SIGBUS, Linux as SIGSEGV
#ifdef __APPLE__
constexpr int kSignals[] = {SIGSEGV, SIGBUS};
#else
constexpr int kSignals[] = {SIGSEGV};
#endif
struct sigaction s_before[2];
void Notice(int signal, siginfo_t* info, void* context)
{
    if (!Ours(uint64_t(uintptr_t(info->si_addr))))
    {
        for (size_t i = 0; i < std::size(kSignals); i++) // the instruction is tried again and gets there
            if (kSignals[i] == signal) sigaction(signal, &s_before[i], nullptr);
        return;
    }
#if defined(__APPLE__) && defined(__aarch64__)
    auto& s = static_cast<ucontext_t*>(context)->uc_mcontext->__ss; // (there uc_mcontext is a pointer)
    s.__sp = StackFor(s.__sp);
    s.__pc = uint64_t(uintptr_t(&EndHere));
#elif defined(__APPLE__) && defined(__x86_64__)
    auto& s = static_cast<ucontext_t*>(context)->uc_mcontext->__ss;
    s.__rsp = StackFor(s.__rsp) - 8;
    s.__rip = uint64_t(uintptr_t(&EndHere));
#elif defined(__aarch64__)
    mcontext_t& m = static_cast<ucontext_t*>(context)->uc_mcontext;
    m.sp = StackFor(m.sp);
    m.pc = uint64_t(uintptr_t(&EndHere));
#elif defined(__x86_64__)
    mcontext_t& m = static_cast<ucontext_t*>(context)->uc_mcontext;
    m.gregs[REG_RSP] = greg_t(StackFor(uint64_t(m.gregs[REG_RSP])) - 8);
    m.gregs[REG_RIP] = greg_t(uintptr_t(&EndHere));
#else
#error "where the stack pointer and the place in the code are on this processor"
#endif
}
#endif
} // namespace

bool Fault_Start()
{
    t_runs_programs = true;
#ifdef _WIN32
    return AddVectoredExceptionHandler(1, Notice) != nullptr;
#else
    struct sigaction a = {};
    a.sa_sigaction = Notice;
    a.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&a.sa_mask);
    bool all = true;
    for (size_t i = 0; i < std::size(kSignals); i++) all = sigaction(kSignals[i], &a, &s_before[i]) == 0 && all;
    return all;
#endif
}
} // namespace ps3::lv2
