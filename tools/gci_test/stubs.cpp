// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_gci_test: stand-ins for the few runtime functions that save_import.cpp and
// save_export.cpp call, so the test links them without the rest of the runtime. The log goes
// nowhere; the Dolphin folder and the user folder (for the waiting saves) are what main.cpp sets, and names
// that don't exist until then.
#include <filesystem>
#include <string>

void Log_Write(int, const std::string&) {}
std::filesystem::path g_testDolphinDir = "recomparch-gci-test-no-such-folder";
std::filesystem::path Platform_DolphinUserDir() { return g_testDolphinDir; }
std::filesystem::path g_testUserDir = "recomparch-gci-test-no-such-folder";
std::filesystem::path Platform_UserDir() { return g_testUserDir; }
