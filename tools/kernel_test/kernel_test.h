// SPDX-License-Identifier: GPL-2.0-or-later
// Shared by the suites of recomparch_kernel_test (tools/kernel_test/main.cpp): a check that
// prints both values when they differ, and the suites' entry points.
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>

// Counts one check in the harness (main.cpp, through test_harness.h); detail: what to print
// when it failed
void KernelTestCheck(bool ok, int line, const char* file, const std::string& detail);

// Text of a value for a failure message
inline std::string KtText(const std::string& s) { return "\"" + s + "\""; }
inline std::string KtText(const char* s) { return "\"" + std::string(s) + "\""; }
inline std::string KtText(bool b) { return b ? "true" : "false"; }
template <class T> std::string KtText(T v)
{
    char b[64];
    std::snprintf(b, sizeof b, "0x%llx", (unsigned long long)v);
    return b;
}

// CHECK_EQ(got, want): one check; on failure the expression and both values are printed
#define CHECK_EQ(got, want)                                                                         \
    do {                                                                                            \
        auto kt_g = (got);                                                                          \
        auto kt_w = (want);                                                                         \
        const bool kt_ok = kt_g == kt_w;                                                            \
        KernelTestCheck(kt_ok, __LINE__, __FILE__,                                                  \
                        kt_ok ? std::string() : std::string(#got) + ": got " + KtText(kt_g) + ", want " + KtText(kt_w)); \
    } while (0)

// The suites, each in its own file
void GuestFormatSuite();   // guest_format_test.cpp
void SchedulerSuite();     // scheduler_test.cpp
void HleOsSuite();         // hle_os_test.cpp
void WatchdogSuite();      // watchdog_test.cpp

// What a suite steers or counts in the made-up parts of the program
extern int g_ktIrqUpdates;   // Irq_Update calls (scheduler_test.cpp; each raises the check flag)
