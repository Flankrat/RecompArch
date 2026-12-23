// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Opening a game's library (a GameCube/Wii game's code, cpu/game_dll.cpp; an Xbox or Xbox 360
// game's console family, family/family_host.cpp) so that a damaged one gives the player our own
// sentence and "Build it again", never a system message box and never a crash:
//   Windows  LoadLibrary shows a "Bad Image" box of its own for a file that isn't a whole DLL (and
//            a "... was not found" box when a DLL it needs is missing) unless the thread or the
//            process has asked for errors to be returned instead. Only the crash handler asked for
//            that, for a playing game's process and after an Xbox game's library was loaded; the
//            hub, which loads a chosen game's code to look at it, never did.
//   Linux    dlopen maps a library that was cut short without a word, and the program ends with
//            SIGBUS when the missing part is touched. So the file's own list of its parts is
//            compared with its size first.
//   Android  the system's loader checks that itself; the same check only makes the message alike.
// The runtime's other libraries (Vulkan, vkd3d, the camera's) aren't opened through here. This
// file and its .cpp need nothing else of the runtime, so a test links them (tools/gamedll_test).
#include <filesystem>
#include <string>

enum class LibraryProblem
{
    None,
    Damaged,     // not a whole library file
    NeedsFile,   // a library it needs isn't there or doesn't fit: building it again may not help
    Other,       // anything else the system answered
};

struct LibraryOpened
{
    void* handle = nullptr;   // HMODULE on Windows; null: see problem and detail
    LibraryProblem problem = LibraryProblem::None;
    std::string detail;       // what is wrong in a few words ("Windows error 193")
};

enum class LibraryUse
{
    GameCode,   // by its path; its names stay its own
    Family,     // Windows: what it needs is looked for in its own folder first. Linux (not
                // Android): its names go into the global scope (why: FamilyHost_LoadLibrary)
};

// What is wrong with a library file, seen from its headers without loading it: "" when nothing
// is, and when the file can't be read (opening it says why then). It finds a file that is empty,
// cut short, or something else than a library. It can't find changed bytes inside a whole file.
std::string GameLibrary_FileProblem(const std::filesystem::path& file);

// Opens it, without a system message box. The thread's error mode is as before afterwards.
LibraryOpened GameLibrary_Open(const std::filesystem::path& file, LibraryUse use);

// The sentence for the player: what is wrong, and that "Build it again" helps
std::string GameLibrary_Sentence(const std::filesystem::path& file, LibraryProblem problem, const std::string& detail);

#ifdef _WIN32
// For the test only: what GameLibrary_Open calls in place of LoadLibraryExW (null: the real one).
// With it the test sees the error mode a load runs under without risking a box on the screen.
using LibraryLoadFn = void* (*)(const wchar_t* file, unsigned long flags);
extern LibraryLoadFn g_testLibraryLoad;
#endif
