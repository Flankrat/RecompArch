// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <string>

// Sets guest memory up as the boot ROM or system menu and the disc's apploader leave it
// (low-memory globals, main.dol, the FST and BI2) from the installed game in dataDir, and
// returns the program's entry point.

uint32_t Boot_Setup(const std::string& dataDir);