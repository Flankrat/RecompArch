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
//   Linux    dlopen maps a library that was cut short, or whose end was never written (zeros),
//            without a word, and the program ends with a signal when that part is touched. So the
//            file's own list of its parts is looked at first.
//   Android  the system's loader checks that itself; the same check only makes the message alike.
//   macOS    nothing is looked at yet (its library files are neither of the two formats below):
//            the system judges the file, and we say what it answered.
// The runtime's other libraries (Vulkan, vkd3d, the camera's) aren't opened through here. This
// file and its .cpp need nothing else of the runtime, so a test links them (tools/gamedll_test).
#include <filesystem>
#include <string>

enum class LibraryProblem
{
    None,
    Damaged,          // not a whole library file
    OtherProcessor,   // a library, made for another kind of processor (copied from another device)
    NeedsFile,        // a library it needs isn't there or doesn't fit: building it again may not help
    DamagedOrNeeds,   // the system calls something damaged, but this file's own headers are right: its
                      // contents, or a library it needs (Windows doesn't say which file it means)
    Other,            // anything else the system answered
};

struct LibraryFault
{
    LibraryProblem problem = LibraryProblem::None;
    std::string detail;       // what is wrong in a few words ("Windows error 193")
    explicit operator bool() const { return problem != LibraryProblem::None; }
};

struct LibraryOpened : LibraryFault
{
    void* handle = nullptr;   // HMODULE on Windows; null: see problem and detail
};

enum class LibraryUse
{
    GameCode,   // by its path; its names stay its own
    Family,     // Windows: what it needs is looked for in its own folder first. Linux (not
                // Android): its names go into the global scope (why: FamilyHost_LoadLibrary)
};

// What is wrong with a library file, seen from its headers without loading it: None when nothing
// is, and when the file can't be read (opening it says why then). It finds a file that is empty,
// cut short, something else than a library, or made for another processor, and on Linux and Android
// one whose end is zeros. It can't find changed bytes inside a whole file. It takes little memory,
// whatever the file claims about itself.
LibraryFault GameLibrary_FileProblem(const std::filesystem::path& file);

// Opens it, without a system message box. The thread's error mode is as before afterwards.
LibraryOpened GameLibrary_Open(const std::filesystem::path& file, LibraryUse use);

// The sentence for the player: what is wrong, and what helps ("Build it again"; on Android "Build
// all games", because a GameCube/Wii game's card has no button of its own for it there)
std::string GameLibrary_Sentence(const std::filesystem::path& file, LibraryProblem problem, const std::string& detail);

#ifdef _WIN32
// For the test only: what GameLibrary_Open calls in place of LoadLibraryExW (null: the real one).
// With it the test sees the error mode a load runs under without risking a box on the screen.
using LibraryLoadFn = void* (*)(const wchar_t* file, unsigned long flags);
extern LibraryLoadFn g_testLibraryLoad;
#endif
