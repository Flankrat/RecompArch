// SPDX-License-Identifier: GPL-3.0-or-later
// A console family from a library (family_library.h).
#include "family/family_library.h"
#include "family/family_core.h"
#include "platform/library_check.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "platform/quiet_load.h"
#else
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

FamilyLibrary FamilyLibrary_Load(const fs::path& file, const fs::path& coreDir, bool global)
{
    const auto failed = [](FamilyLibraryProblem p, std::string why) { return FamilyLibrary{ nullptr, p, std::move(why), {}, nullptr }; };
    std::error_code ec;
    if (!fs::is_regular_file(file, ec)) return failed(FamilyLibraryProblem::Missing, file.string() + " is not there");
    // (Linux' loader takes a library cut short without a word: library_check.h)
    if (const std::string problem = LibraryFile_Problem(file); !problem.empty())
        return failed(FamilyLibraryProblem::Unusable, file.string() + " is damaged (" + problem + ")");
#ifdef _WIN32
    (void)global;
    // Where Windows looks for the DLLs it needs: its own folder first (LOAD_WITH_ALTERED_SEARCH_PATH),
    // and its core's folder next to this exe (cores\x360\: ReXGlue's DLLs and SDL3; external.h
    // External_CoreDir), wherever the library itself is (a developer's build puts it in
    // cores\x360\<program>\, a player's hub in games\<Name>\game_code\). SetDllDirectory keeps
    // that folder for the rest of the process, because ReXGlue loads more of its own DLLs by
    // their full path later (its driver modules), and those find their own dependencies only
    // through it. (This process plays only this game, so nothing else is affected.)
    SetDllDirectoryW(fs::absolute(coreDir, ec).wstring().c_str());
    // (no "Bad Image" box for a damaged file: quiet_load.h)
    const HMODULE m = Platform_LoadLibraryQuiet(fs::absolute(file, ec).wstring().c_str(), LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m)
        return failed(FamilyLibraryProblem::Unusable, file.string() + " could not be loaded (Windows error " + std::to_string(GetLastError()) + ")");
    const auto find = [m](const char* name) { return (void*)GetProcAddress(m, name); };
#else
    // (the library's own run path finds its core's libraries: batches 11 / 12)
    (void)coreDir;
#if defined(__linux__) && !defined(__ANDROID__)
    // global, on Linux: into the global scope, as if this program had been started with the library. One
    // operator new / delete must serve every C++ library of the process. This program has its C++
    // runtime built in (static, nothing exported); a family's library brings the shared one
    // (libstdc++.so.6), and ReXGlue's libraries bring operator new / delete forwarders to
    // ReXGlue's allocator. Loaded RTLD_LOCAL, the family was seen by libstdc++ (loaded through
    // it) but not by C++ libraries loaded later: Mesa's LLVM, loaded when SDL started the Vulkan
    // driver for the compositor's window, took memory from libstdc++'s malloc and gave it back
    // through libstdc++'s internal calls to ReXGlue's delete, which ended the process ("foreign
    // pointer", batch 11's first Linux run). Global, everything loaded from now on finds
    // ReXGlue's forwarders first, as in ReXGlue's own program. (Letting libstdc++'s own allocator
    // win instead, by loading libstdc++ globally first, ended that abort but not the trouble:
    // Free Riders then crashed at start in about half the runs, reading a guest object that
    // wasn't filled in yet: ReXGlue expects its own allocator.) Nothing of the C++ runtime was
    // loaded before this (the program's own is static), so nothing changes allocator midway.
    void* m = dlopen(fs::absolute(file, ec).c_str(), RTLD_NOW | (global ? RTLD_GLOBAL : RTLD_LOCAL));
#else
    (void)global;
    void* m = dlopen(fs::absolute(file, ec).c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
    if (!m)
    {
        const char* why = dlerror();
        return failed(FamilyLibraryProblem::Unusable, file.string() + " could not be loaded (" + (why ? why : "?") + ")");
    }
    const auto find = [m](const char* name) { return dlsym(m, name); };
#endif
    void* get = find(RA_FAMILY_GET_NAME);
    if (!get) return failed(FamilyLibraryProblem::Unusable, file.string() + " has no " RA_FAMILY_GET_NAME);
    const RaFamily* f = reinterpret_cast<RaFamilyGetFn>(get)(RA_FAMILY_ABI);
    if (!f)
        return failed(FamilyLibraryProblem::OtherVersion,
                      file.string() + " can't serve this program's family interface (version " + std::to_string(RA_FAMILY_ABI) + ")");
    if (std::string problem = Family_Check(f); !problem.empty())
        return failed(f->abi != RA_FAMILY_ABI ? FamilyLibraryProblem::OtherVersion : FamilyLibraryProblem::Unusable, file.string() + ": " + problem);
    FamilyLibrary out;
    out.family = f;
    if (void* build = find("ra_family_build")) out.build = reinterpret_cast<const char* (*)()>(build)();
    if (void* saves = find("ra_family_saves")) out.saves = reinterpret_cast<SaveGate* (*)()>(saves)();
    return out;
}

bool FamilyLibrary_Global(const std::string& core) { return core == "core_x360"; }

std::string FamilyLibrary_FileName(const char* library)
{
#ifdef _WIN32
    return std::string(library) + ".dll";
#elif defined(__APPLE__)
    return std::string("lib") + library + ".dylib";
#else
    return std::string("lib") + library + ".so";
#endif
}

FamilyLibrary FamilyLibrary_LoadConsole(const fs::path& folder, const char* library, const char* id, const char* consoleName,
                                        const std::string& game, std::string& sentence)
{
    const std::string name = FamilyLibrary_FileName(library);
    FamilyLibrary out = FamilyLibrary_Load(folder / name, folder, false);
    if (out.family && std::string(out.family->id) != id)
    {
        out.why = name + " plays another console (" + out.family->id + ")";
        out.family = nullptr;
        out.problem = FamilyLibraryProblem::Unusable;
    }
    sentence.clear();
    switch (out.problem)
    {
    case FamilyLibraryProblem::None: break;
    case FamilyLibraryProblem::Missing:
        sentence = game + " can't be played: " + name + ", the part of RecompArch that plays " + consoleName + " games, is missing. Install RecompArch again.";
        break;
    case FamilyLibraryProblem::OtherVersion:
        sentence = game + " can't be played: " + name + " is from another version of RecompArch. Install RecompArch again.";
        break;
    case FamilyLibraryProblem::Unusable:
        sentence = game + " can't be played: " + name + " can't be used: " + out.why;
        break;
    }
    return out;
}
