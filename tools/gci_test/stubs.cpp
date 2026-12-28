// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_gci_test: stand-ins for the few runtime functions that save_import.cpp and
// save_export.cpp call, so the test links them without the rest of the runtime. The log goes
// nowhere, and the Dolphin folder points at a name that doesn't exist (the test passes its own
// folders to the functions it checks); the user folder is what main.cpp sets, for the waiting saves.
#include <filesystem>
#include <string>

void Log_Write(int, const std::string&) {}
std::filesystem::path Platform_DolphinUserDir() { return "recomparch-gci-test-no-such-folder"; }
std::filesystem::path g_testUserDir = "recomparch-gci-test-no-such-folder";
std::filesystem::path Platform_UserDir() { return g_testUserDir; }
