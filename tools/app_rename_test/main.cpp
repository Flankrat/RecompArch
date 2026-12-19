// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_app_rename_test: checks that a renamed program takes over what its old name left
// (runtime/app_rename.cpp; BlackKnightRecomp -> RecompArch_BlackKnight, Dec 2026), on made-up
// folders in a temporary folder of its own:
//   data folder  only the old one: moved (its files with it), one log line
//                both: the old one left alone, the new one used, no line
//                neither: nothing made, no line
//                several old names: the first that exists; an old name that is a file: skipped
//   files        <old>.log, <old>-hub.log and crash_reports/<old>.<pid>.running renamed; one
//                whose new name is taken left alone
//   names        the ";"-separated list (empty entries left out; the hub's empty list does nothing)
// Usage: recomparch_app_rename_test   (exit code 0 when every check passes)
#include "app_rename.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static int s_failed = 0, s_checks = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        s_checks++;                                                                   \
        if (!(cond)) { s_failed++; printf("FAILED line %d: %s\n", __LINE__, #cond); } \
    } while (0)

static void Write(const fs::path& p, const std::string& text)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

static std::string Read(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

static size_t Count(const fs::path& dir)
{
    std::error_code ec;
    size_t n = 0;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) n++;
    return n;
}

int main()
{
    const fs::path base = fs::temp_directory_path() /
                          ("recomparch_app_rename_test_" +
                           std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(base);
    const std::vector<std::string> old = { "BlackKnightRecomp" };
    const std::string neu = "RecompArch_BlackKnight";

    // names
    CHECK(AppRename_Names("").empty());
    CHECK(AppRename_Names(nullptr).empty());
    CHECK((AppRename_Names("BlackKnightRecomp") == std::vector<std::string>{ "BlackKnightRecomp" }));
    CHECK((AppRename_Names("A;;B;") == std::vector<std::string>{ "A", "B" }));

    // data folder: only the old one -> moved, with everything in it
    {
        fs::path p = base / "only_old";
        Write(p / "BlackKnightRecomp" / "config.ini", "[Video]\nfps = 60\n");
        Write(p / "BlackKnightRecomp" / "nand" / "title" / "save.bin", "SAVE");
        std::string line = AppRename_MoveFolder(p, old, neu);
        CHECK(!line.empty());
        CHECK(line.find("BlackKnightRecomp") != std::string::npos && line.find(neu) != std::string::npos);
        CHECK(!fs::exists(p / "BlackKnightRecomp"));
        CHECK(Read(p / neu / "config.ini") == "[Video]\nfps = 60\n");
        CHECK(Read(p / neu / "nand" / "title" / "save.bin") == "SAVE");
        // a second start: nothing more to do
        CHECK(AppRename_MoveFolder(p, old, neu).empty());
        CHECK(Read(p / neu / "nand" / "title" / "save.bin") == "SAVE");
    }
    // both -> the old one left alone, the new one used
    {
        fs::path p = base / "both";
        Write(p / "BlackKnightRecomp" / "config.ini", "old");
        Write(p / neu / "config.ini", "new");
        CHECK(AppRename_MoveFolder(p, old, neu).empty());
        CHECK(Read(p / "BlackKnightRecomp" / "config.ini") == "old");
        CHECK(Read(p / neu / "config.ini") == "new");
        CHECK(Count(p / "BlackKnightRecomp") == 1 && Count(p / neu) == 1);
    }
    // neither -> nothing made (the program makes its fresh folder itself)
    {
        fs::path p = base / "neither";
        fs::create_directories(p);
        CHECK(AppRename_MoveFolder(p, old, neu).empty());
        CHECK(Count(p) == 0);
    }
    // several old names: the first that exists; an old "folder" that is a file is skipped
    {
        fs::path p = base / "several";
        Write(p / "FirstName", "a file, not a folder");
        Write(p / "SecondName" / "x.txt", "2");
        Write(p / "ThirdName" / "x.txt", "3");
        CHECK(!AppRename_MoveFolder(p, { "FirstName", "SecondName", "ThirdName" }, neu).empty());
        CHECK(Read(p / neu / "x.txt") == "2");
        CHECK(fs::is_regular_file(p / "FirstName"));
        CHECK(Read(p / "ThirdName" / "x.txt") == "3");
    }
    // the hub: no old names, nothing happens
    {
        fs::path p = base / "hub";
        Write(p / "BlackKnightRecomp" / "x.txt", "x");
        CHECK(AppRename_MoveFolder(p, AppRename_Names(""), "RecompArch").empty());
        CHECK(AppRename_MoveFiles(p, AppRename_Names(""), "RecompArch").empty());
        CHECK(!fs::exists(p / "RecompArch"));
    }

    // files in the data folder
    {
        fs::path p = base / "files";
        Write(p / "BlackKnightRecomp.log", "game log");
        Write(p / "BlackKnightRecomp-hub.log", "launcher log");
        Write(p / "crash_reports" / "BlackKnightRecomp.1234.running", "marker");
        Write(p / "crash_reports" / "Other.99.running", "someone else's");
        std::string line = AppRename_MoveFiles(p, old, neu);
        CHECK(!line.empty());
        CHECK(Read(p / (neu + ".log")) == "game log");
        CHECK(Read(p / (neu + "-hub.log")) == "launcher log");
        CHECK(Read(p / "crash_reports" / (neu + ".1234.running")) == "marker");
        CHECK(!fs::exists(p / "BlackKnightRecomp.log") && !fs::exists(p / "BlackKnightRecomp-hub.log"));
        CHECK(!fs::exists(p / "crash_reports" / "BlackKnightRecomp.1234.running"));
        CHECK(Read(p / "crash_reports" / "Other.99.running") == "someone else's");
        CHECK(AppRename_MoveFiles(p, old, neu).empty());   // (second start)
    }
    {
        fs::path p = base / "files_both";
        Write(p / "BlackKnightRecomp.log", "old log");
        Write(p / (neu + ".log"), "new log");
        CHECK(AppRename_MoveFiles(p, old, neu).empty());
        CHECK(Read(p / "BlackKnightRecomp.log") == "old log");
        CHECK(Read(p / (neu + ".log")) == "new log");
    }
    {
        fs::path p = base / "files_none";
        fs::create_directories(p);
        CHECK(AppRename_MoveFiles(p, old, neu).empty());
        CHECK(Count(p) == 0);
    }

    // notes wait for the log
    AppRename_Note("");
    AppRename_Note("one");
    AppRename_Note("two");
    CHECK((AppRename_TakeNotes() == std::vector<std::string>{ "one", "two" }));
    CHECK(AppRename_TakeNotes().empty());

    std::error_code ec;
    fs::remove_all(base, ec);   // (its own temporary folder)
    printf("app rename: %d of %d checks passed\n", s_checks - s_failed, s_checks);
    return s_failed ? 1 : 0;
}
