// SPDX-License-Identifier: GPL-3.0-or-later
// Runs compiled code so that an address where the program has no memory ends the program, not RecompArch.
//
// The PC's processor faults there (VitaMemory). Whoever installed a handler for that before us, such as the crash reports, gets every fault that isn't
// ours. Ours is one inside the program's 4 GB while its own compiled code runs: then we go straight back to RunGuarded. Nothing is lost on the way,
// compiled code keeps nothing on the PC's stack (runtime/arm/arm_functions.h).
#include "vita_guard.h"

#include <atomic>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csetjmp>
#include <csignal>
#endif

namespace vita
{
namespace
{
// One program per process
const uint8_t* s_memory = nullptr;
volatile bool s_active = false, s_hit = false;
volatile uint32_t s_address = 0;
constexpr uint64_t kSpace = (1ull << 32) + 0x10000;

// Is this fault the program's? Then it is noted
bool Ours(const void* at)
{
    const uint64_t distance = (uint64_t)((const uint8_t*)at - s_memory);
    if (!s_active || distance >= kSpace) return false;
    s_active = false;
    s_address = (uint32_t)distance;
    s_hit = true;
    return true;
}

#ifdef _WIN32
CONTEXT s_back;
DWORD s_thread = 0;
LONG CALLBACK OnFault(EXCEPTION_POINTERS* e)
{
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || GetCurrentThreadId() != s_thread || !Ours((const void*)e->ExceptionRecord->ExceptionInformation[1])) return EXCEPTION_CONTINUE_SEARCH;
    *e->ContextRecord = s_back;
    return EXCEPTION_CONTINUE_EXECUTION;
}
void Install() { AddVectoredExceptionHandler(1, OnFault); }         // (1: before the crash reports, which would take it for RecompArch's own fault)
#else
sigjmp_buf s_back;
struct sigaction s_before[2];
void OnFault(int number, siginfo_t* info, void* context)
{
    if (Ours(info->si_addr)) siglongjmp(s_back, 1);
    const struct sigaction& next = s_before[number == SIGBUS];
    if (next.sa_flags & SA_SIGINFO) return next.sa_sigaction(number, info, context);
    if (next.sa_handler != SIG_DFL && next.sa_handler != SIG_IGN) return next.sa_handler(number);
    std::signal(number, SIG_DFL);           // (the instruction is tried again and faults again, now without us)
}
void Install()
{
    struct sigaction a{};
    a.sa_sigaction = OnFault;
    a.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&a.sa_mask);
    sigaction(SIGSEGV, &a, &s_before[0]);
    sigaction(SIGBUS, &a, &s_before[1]);
}
#endif
}   // namespace

#ifdef _WIN32
__declspec(noinline)
#else
__attribute__((noinline))
#endif
bool RunGuarded(VitaCpu& cpu, uint32_t stop, bool& arrived)
{
    static const bool installed = (Install(), true);
    (void)installed;
    s_memory = cpu.memory;
    s_hit = false;
#ifdef _WIN32
    s_thread = GetCurrentThreadId();
    RtlCaptureContext(&s_back);
    if (s_hit) return false;                // (we are back here from OnFault)
#else
    if (sigsetjmp(s_back, 1)) return false;
#endif
    s_active = true;
    arrived = Vita_Run(cpu, stop);
    s_active = false;
    return true;
}
uint32_t GuardedAddress() { return s_address; }
void GuardOver() { s_active = false; }
GuardPause::GuardPause() : m_was(s_active) { s_active = false; }
GuardPause::~GuardPause() { s_active = m_was; }
}   // namespace vita
