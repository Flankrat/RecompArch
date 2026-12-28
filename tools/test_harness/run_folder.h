// SPDX-License-Identifier: GPL-3.0-or-later
// A new folder for one run of a test program. Two copies of a test at once (two builds, two people, a run
// that hasn't ended yet) must not write into the same folder: with a fixed name one copy deletes the other's
// files, and the test fails now and then for no fault of the program's.
//
//   const fs::path dir = NewRunFolder("recomparch_x_test");    <temp folder>/recomparch_x_test_<16 hex digits>
//
// The folder is there, empty and this run's alone. It is removed when main() returns or exit() is called; a test
// that ends by std::_Exit calls RemoveRunFolders() before it. Without a folder there is no test: it says so and
// ends the program.
#pragma once

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace test_run_folder
{
inline int Pid()
{
#ifdef _WIN32
    return _getpid();
#else
    return (int)getpid();
#endif
}

// The folders this process made, removed at its end
struct Made
{
    int pid = Pid();
    std::vector<std::filesystem::path> folders;
    ~Made() { Remove(); }
    void Remove()
    {
        if (pid != Pid()) return;   // (a forked child that ends by exit(): they are its parent's)
        std::error_code ec;
        for (const auto& f : folders) std::filesystem::remove_all(f, ec);
        folders.clear();
    }
};
inline Made& All()
{
    static Made made;
    return made;
}
}   // namespace test_run_folder

inline void RemoveRunFolders() { test_run_folder::All().Remove(); }

// name: a path, so that it can hold letters no single Windows code page has (u8"...")
inline std::filesystem::path NewRunFolder(const std::filesystem::path& name)
{
    std::error_code ec;
    const std::filesystem::path temp = std::filesystem::temp_directory_path(ec);
    std::random_device random;
    for (int attempt = 0; !ec && attempt < 100; attempt++)
    {
        char tail[20];
        std::snprintf(tail, sizeof(tail), "_%08x%08x", random(), random());
        std::filesystem::path folder = temp / name;
        folder += tail;
        std::error_code taken;
        if (!std::filesystem::create_directory(folder, taken) || taken) continue;   // (false: something stands there)
        test_run_folder::All().folders.push_back(folder);
        return folder;
    }
    std::printf("FAILED: no folder of its own could be made in the temp folder (%s)\n", ec ? ec.message().c_str() : "100 names tried");
    std::exit(1);
}
