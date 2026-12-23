// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_host_info_test: the "Computer:" lines of a crash report on Linux and Android
// (runtime/platform/linux/host_info.cpp, Platform_HostSummary).
//  * The text holds no NUL byte, so read as a C string it is all there: the kernel, the processor,
//    the memory and the graphics card. (libc++'s std::format, Android's, writes a char array such as
//    utsname's whole, NULs and all; those reports ended after the kernel version. Built with
//    -stdlib=libc++ this test fails on that.)
//  * The kernel version and machine are uname's own, each followed directly by the text after it.
//  * The graphics line names the renderer's graphics card, or says it hasn't started yet.
// Usage: recomparch_host_info_test (no arguments). Exits non-zero if a check failed.
#include "../test_harness/test_harness.h"

#include <cstring>
#include <string>
#include <sys/utsname.h>

std::string g_gpuDescription;   // the renderer's graphics card (what host_info.cpp reads)
std::string Platform_HostSummary();

int main()
{
    utsname u{};
    CHECK(uname(&u) == 0);

    // before the renderer started
    std::string s = Platform_HostSummary();
    std::printf("summary before the renderer:\n%s", s.c_str());
    CHECK(s.find('\0') == std::string::npos);                  // no NUL anywhere
    CHECK(std::strlen(s.c_str()) == s.size());                 // read as a C string: all of it
    CHECK(s.find(std::string("(kernel ") + u.release + " " + u.machine + ")\n") != std::string::npos);
    CHECK(s.find("  processor: ") != std::string::npos);
    CHECK(s.find("  memory:    ") != std::string::npos);
    CHECK(s.find("  graphics:  (not started yet)\n") != std::string::npos);

    // with a graphics card: its line is there and is the last one
    g_gpuDescription = "Test GPU 1234 (driver 5.6)";
    s = Platform_HostSummary();
    CHECK(s.find('\0') == std::string::npos);
    CHECK(std::strlen(s.c_str()) == s.size());
    const std::string gpuLine = "  graphics:  Test GPU 1234 (driver 5.6)\n";
    CHECK(s.size() >= gpuLine.size() && s.compare(s.size() - gpuLine.size(), gpuLine.size(), gpuLine) == 0);
    // the four lines in their order
    const size_t sys = s.find("  system:    "), cpu = s.find("  processor: "), mem = s.find("  memory:    "),
                 gpu = s.find("  graphics:  ");
    CHECK(sys == 0 && sys < cpu && cpu < mem && mem < gpu && gpu != std::string::npos);
    return TestSummary();
}
