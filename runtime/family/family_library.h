// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Loading a console family from a library (family.h, RA_FAMILY_GET_NAME), without the rest of the runtime:
// recomparch_library_console_test uses it as it is, the program through family_host.h.
#include "family/family.h"
#include "platform/save_gate.h"

#include <filesystem>
#include <string>

enum class FamilyLibraryProblem { None, Missing, OtherVersion, Unusable };
struct FamilyLibrary
{
    const RaFamily* family = nullptr;
    FamilyLibraryProblem problem = FamilyLibraryProblem::None;
    std::string why;     // "<file> is not there", ...
    std::string build;   // the version of the program it was built with; "" when it doesn't say (family/library_build.cpp)
    SaveGate* saves = nullptr;   // whether it is writing a save (platform/save_gate.h); null when it doesn't say
};
// global (Linux): into the global scope, which ReXGlue's libraries need (family_library.cpp says why). A console's own library
// (install/library_consoles.h) is kept to itself, so that nothing it brings along can take the place of another library's.
FamilyLibrary FamilyLibrary_Load(const std::filesystem::path& file, const std::filesystem::path& coreDir, bool global);
// Which of the games' own libraries that is, by the recipe's core: the Xbox 360's (core_x360, built on ReXGlue). The original
// Xbox's is plain C with nothing but the C library behind it, and its names include Win32 ones: kept to itself.
bool FamilyLibrary_Global(const std::string& core);

// The file of a console's library: "recomparch_saturn" is recomparch_saturn.dll, on Linux librecomparch_saturn.so
std::string FamilyLibrary_FileName(const char* library);
// Loads the library of a console (`id`: what its family has to be) and says for the player what is wrong, if anything:
// "<game> can't be played: ..."
FamilyLibrary FamilyLibrary_LoadConsole(const std::filesystem::path& folder, const char* library, const char* id, const char* consoleName,
                                        const std::string& game, std::string& sentence);
