// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_library_console_test: a console family from a library beside the program (runtime/family/family_library.h), with
// libraries made for it (library.cpp): which are taken, and the sentence the player gets about the others.
#include "family/family_core.h"
#include "family/family_library.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#ifndef _WIN32
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

static int s_checks = 0, s_failed = 0;
static void Check(bool ok, const std::string& what)
{
    s_checks++;
    if (!ok) s_failed++, std::printf("FAILED: %s\n", what.c_str());
}

static std::string Sentence(const fs::path& folder, const char* library, const char* id = "good")
{
    std::string s;
    const FamilyLibrary l = FamilyLibrary_LoadConsole(folder, library, id, "Good Console", "Own Game", s);
    Check((l.family == nullptr) == !s.empty(), std::string(library) + ": a sentence exactly when there is no family");
    return s;
}

int main()
{
    const fs::path libs = TEST_LIBRARIES;
    std::string s;
    const FamilyLibrary good = FamilyLibrary_LoadConsole(libs, "recomparch_test_good", "good", "Good Console", "Own Game", s);
    Check(good.family && good.problem == FamilyLibraryProblem::None && s.empty() && good.build == "1.2.3 test", "a good library, and which version built it: " + s);
    // (its own gate, not the program's: a save it writes keeps the program from ending, and no save begins once it is closed)
    Check(good.saves && good.saves != &g_saveGate && ++*good.saves == 1 && !SaveGate_Close(*good.saves) && --*good.saves == kSaveGateClosing && SaveGate_Close(*good.saves) && g_saveGate == 0,
          "whether the library is writing a save");
    // a file this console refuses: its own sentence comes through as the refusal the hub shows, not as a fault
    RaHost host{};
    host.struct_size = sizeof(host);
    host.abi = RA_FAMILY_ABI;
    RaGameInfo game{};
    game.struct_size = sizeof(game);
    game.disc_image = "own.rom";
    std::string error, refusal;
    Check(good.family && !Family_Launch(good.family, &host, &game, nullptr, nullptr, error, &refusal) && refusal == "own.rom is no good game",
          "a file the library's console refuses: " + refusal);
#ifndef _WIN32
    // (kept to itself: a library loaded later doesn't find this one's functions)
    Check(!dlsym(RTLD_DEFAULT, "ra_family_get"), "a console's library stays out of the global scope");
#endif
    // The games' own libraries: only the Xbox 360's goes into the global scope
    Check(FamilyLibrary_Global("core_x360") && !FamilyLibrary_Global("core_xbox") && !FamilyLibrary_Global(""), "which core's library is global");
#if defined(__linux__) && !defined(__ANDROID__)
    const fs::path one = libs / FamilyLibrary_FileName("recomparch_test_good");
    Check(FamilyLibrary_Load(one, libs, FamilyLibrary_Global("core_xbox")).family && !dlsym(RTLD_DEFAULT, "ra_family_get"),
          "an original Xbox game's library stays out of the global scope");
    Check(FamilyLibrary_Load(one, libs, FamilyLibrary_Global("core_x360")).family && dlsym(RTLD_DEFAULT, "ra_family_get"),
          "an Xbox 360 game's library is in it");
#endif
    const auto file = [](const char* name) { return FamilyLibrary_FileName(name); };
    Check(Sentence(libs, "recomparch_nothing") == "Own Game can't be played: " + file("recomparch_nothing") +
              ", the part of RecompArch that plays Good Console games, is missing. Install RecompArch again.", "a missing library");
    for (const char* name : { "recomparch_test_old", "recomparch_test_table" })
    {
        const std::string said = Sentence(libs, name);
        Check(said == "Own Game can't be played: " + file(name) + " is from another version of RecompArch. Install RecompArch again.", std::string(name) + ": " + said);
    }
    s = Sentence(libs, "recomparch_test_empty");
    Check(s.find("can't be used: ") != std::string::npos && s.find("has no ra_family_get") != std::string::npos, "a library of something else: " + s);
    s = Sentence(libs, "recomparch_test_broken");
    Check(s.find("lacks one of") != std::string::npos, "a table without start: " + s);
    s = Sentence(libs, "recomparch_test_good", "other");
    Check(s.find("plays another console (good)") != std::string::npos, "another console's library under this name: " + s);

    // a damaged file, in a folder with an accent and a space in its name
    const fs::path folder = fs::temp_directory_path() / (u8"library console \u00e9 " + fs::path(std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())).u8string());
    Check(fs::create_directory(folder), "a new folder of its own");
    std::ofstream(folder / file("recomparch_cut"), std::ios::binary) << "MZ no library";
    s = Sentence(folder, "recomparch_cut");
    Check(s.find(file("recomparch_cut") + " can't be used: ") != std::string::npos && s.find(" is damaged (") != std::string::npos, "a damaged file: " + s);
    // the good library cut in half: Linux' loader alone may take one (platform/library_check.h)
    fs::copy_file(libs / file("recomparch_test_good"), folder / file("recomparch_half"));
    fs::resize_file(folder / file("recomparch_half"), fs::file_size(libs / file("recomparch_test_good")) / 2);
    s = Sentence(folder, "recomparch_half");
    Check(s.find(file("recomparch_half") + " can't be used: ") != std::string::npos && s.find("part of the file is missing") != std::string::npos, "half a library: " + s);
    std::error_code ec;
    fs::remove_all(folder, ec);
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
