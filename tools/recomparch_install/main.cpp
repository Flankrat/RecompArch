// SPDX-License-Identifier: GPL-2.0-only
// recomparch_install: the disc installer on the command line (install/install.h), for setting
// up a game without the launcher, for scripts and for the install test harness. It unpacks a
// disc image into a game folder, checks an installed game, or installs a disc that has no
// recipe yet. Usage:
//   recomparch_install <disc image> [destination, default game/<game ID of the image>]
//   recomparch_install --verify <installed data, e.g. game/RENE8P>    full file check
//   recomparch_install --new-game <disc image> [destination]           a game with no recipe yet
//                                                                       (then tools/new_game.py)
// Installs go to one folder per release, so several games can sit side by side.
#include "install/install.h"
#include "install/verify.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <thread>

#include <string>
#include <string_view>

namespace fs = std::filesystem;

// Starts work on a separate thread and calls report every half second while it runs. Returns
// after work has finished.
template <typename Work, typename Report>
void RunWithReport(Work work, Report report)
{
    std::atomic<bool> finished{ false };
    std::thread worker([&] {
        work();
        finished = true;
    });
    while (!finished)
    {
        // 50 short sleeps, so the end of the work is noticed quickly
        for (int i = 0; i < 50 && !finished; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (!finished) report();
    }
    worker.join();
}

// A path as UTF-8 for printing
std::string Utf8(const fs::path& p)
{
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// Windows passes the arguments as UTF-16 (wmain), so paths in any language arrive intact;
// elsewhere they are bytes (UTF-8)
#ifdef _WIN32
using ArgChar = wchar_t;
#define ARG(s) L##s
int wmain(int argc, wchar_t** argv)
#else
using ArgChar = char;
#define ARG(s) s
int main(int argc, char** argv)
#endif
{
    if (argc < 2)
    {
        fprintf(stderr,
                "how to call it:\n"
                "  recomparch_install <disc image> [target folder; game/<game ID> if left out]\n"
                "  recomparch_install --verify <folder of an installed game>\n"
                "  recomparch_install --new-game <disc image> [target folder]\n");
        return 2;
    }
    std::basic_string_view<ArgChar> first = argv[1];

    // --verify: hash every installed file against the release's manifest
    if (first == ARG("--verify"))
    {
        if (argc < 3)
        {
            fprintf(stderr, "--verify: name the folder of an installed game after it\n");
            return 2;
        }
        fs::path data = argv[2];
        VerifyProgress progress;
        std::string problem;
        DataStatus status = DataStatus::Ok;
        RunWithReport([&] { status = Install_FullCheck(data, progress, problem); },
                      [&] {
                          uint64_t total = progress.total;
                          if (!total) return;   // not known yet
                          fprintf(stderr, "\r%3d%%", (int)(progress.done * 100 / total));
                      });
        std::string result = status == DataStatus::Ok        ? "every game file checks out"
                             : status == DataStatus::Missing ? "that folder holds no installed game"
                                                             : "problem found: " + problem;
        fprintf(stderr, "\r%-40s\n", result.c_str());
        return status == DataStatus::Ok ? 0 : 1;
    }

    // --new-game: also a disc without a recipe (any-game install)
    bool anyGame = false;
    int at = 1;   // index of the image argument
    if (first == ARG("--new-game"))
    {
        if (argc < 3)
        {
            fprintf(stderr, "--new-game: name the disc image to install after it\n");
            return 2;
        }
        anyGame = true;
        at = 2;
    }
    fs::path image = argv[at];
    fs::path dest;
    if (argc > at + 1)
        dest = argv[at + 1];
    else
    {
        // the default: a folder named after the disc's game ID
        std::string id = Install_GameId(image);
        dest = fs::path("game") / fs::path(std::u8string(id.begin(), id.end()));
    }
    std::error_code ec;
    if (fs::exists(dest, ec))
    {
        fprintf(stderr, "%s is already there; delete it before installing into it again\n", Utf8(dest).c_str());
        return 1;
    }

    InstallProgress progress;
    std::string error;
    fs::path installedTo;
    InstallResult result = InstallResult::Canceled;
    RunWithReport([&] { result = Install_Run(image, dest, progress, error, anyGame, &installedTo); },
                  [&] {
                      uint64_t total = progress.total, done = progress.done;
                      if (!total) return;   // the file table isn't read yet
                      fprintf(stderr, "\r%3d%%  %llu of %llu MB", (int)(done * 100 / total), (unsigned long long)(done >> 20),
                             (unsigned long long)(total >> 20));
                  });
    if (result != InstallResult::Ok)
    {
        fprintf(stderr, "\nthe install did not succeed: %s\n", error.c_str());
        return 1;
    }
    // where it was installed: the destination as given, made absolute (the spaces cover what
    // is left of the progress line); like all of the tool's messages, on stderr
    fprintf(stderr, "\rgame installed in %s%20s\n", Utf8(fs::absolute(dest, ec)).c_str(), "");
    return 0;
}
