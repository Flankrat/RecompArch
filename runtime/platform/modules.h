// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The loaded file (program or library) a code address is in, for the stack trace of a crash
// report (crash_report.cpp stack.txt) and Sentry's debug_meta, which matches each image to the
// debug file uploaded for that build (tools/sentry_symbols.py) by its IDs:
// https://develop.sentry.dev/sdk/data-model/event-payloads/debugmeta/
#include <cstdint>
#include <string>

struct PlatformModule
{
    uintptr_t base = 0, size = 0;   // where it is loaded, how big
    std::string name;               // its file name, without the folder
    std::string type;               // "pe" (Windows), "elf" (Linux, Android) or "macho" (macOS)
    std::string codeId;             // pe: TimeDateStamp and SizeOfImage; elf: the GNU build ID; macho: its UUID
    std::string debugId;            // pe: the PDB's GUID and age; elf: from the build ID; macho: the UUID
    std::string debugFile;          // pe: the PDB's name; elf: ""
};

// platform/<os>/host_info.cpp; false if the address is in no loaded file
bool Platform_ModuleOf(uintptr_t addr, PlatformModule& out);
