// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_child_test: the priority of the programs the hub starts (platform.h ChildPriority),
// through the real platform code. It starts itself as the child, which writes down what the system
// says its priority is and starts itself once more, as a build script starts its compilers:
//   Low       a build: the child and what it starts are below normal (Windows: the priority class;
//             Linux: nice, and the session's nice where the kernel has autogroup)
//   Normal    a piece of code a playing game waits for: as this program
//   piped     a game the hub plays: as this program
// and this program's own priority stays as it was. It runs in a new folder of its own.
// It may itself run at a lower priority (a test queue): the checks compare with its own.
// Usage: recomparch_child_test   (exit code 0 when every check passes)
#include "platform/platform.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

// stand-ins for the parts of the program platform.cpp calls and no check here reaches
void Log_Write(int, const std::string& text) { printf("log: %s\n", text.c_str()); }
[[noreturn]] void Fatal(const std::string& text)
{
    printf("fatal: %s\n", text.c_str());
    std::exit(5);
}
void NativeReport_Write() {}
void CrashReport_SessionEnd() {}
void Gamepad_StopRumble() {}
#ifndef _WIN32
void Window_RunEventLoop() {}
#endif

static int s_failed = 0, s_checks = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        s_checks++;                                                                   \
        if (!(cond)) { s_failed++; printf("FAILED line %d: %s\n", __LINE__, #cond); } \
    } while (0)

// This process' priority as the system tells it: "normal" for the usual one, else what it is
static std::string Priority()
{
#ifdef _WIN32
    const DWORD c = GetPriorityClass(GetCurrentProcess());
    return c == NORMAL_PRIORITY_CLASS ? "normal" : c == BELOW_NORMAL_PRIORITY_CLASS ? "below normal" : "class " + std::to_string(c);
#else
    std::string s = "nice " + std::to_string(getpriority(PRIO_PROCESS, 0));
    // "/autogroup-<n> nice <value>" where the kernel has it
    std::string line;
    if (std::ifstream f("/proc/self/autogroup"); std::getline(f, line))
        if (size_t at = line.rfind(" nice "); at != std::string::npos) s += ", session" + line.substr(at);
    return s;
#endif
}

// whether b is a lower priority than a, in every way the system has
static bool Lower(const std::string& a, const std::string& b)
{
#ifdef _WIN32
    return a == "normal" && b == "below normal";
#else
    int an = 0, as = 0, bn = 0, bs = 0;
    const int ways = sscanf(a.c_str(), "nice %d, session nice %d", &an, &as);
    return sscanf(b.c_str(), "nice %d, session nice %d", &bn, &bs) == ways && (bn > an || an == 19) && (ways < 2 || bs > as);
#endif
}

static std::string ReadLine(const fs::path& p)
{
    std::ifstream f(p);
    std::string s;
    std::getline(f, s);
    return s;
}

static bool Wait(PlatformChild* c, int& code)
{
    while (!Platform_ChildDone(c, code)) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return code == 0;
}

int main(int argc, char** argv)
{
    const fs::path self = fs::absolute(argv[0]);
    // the child: writes its priority to <folder>/<name>, and its own child's to <name>2
    if (argc == 4 && !std::strcmp(argv[1], "--child"))
    {
        const fs::path dir = argv[2];
        const std::string name = argv[3];
        std::ofstream(dir / name) << Priority() << "\n";
        if (name.back() == '2') return 0;
        // (as a build script starts a compiler: nothing asked for, in the same session. cmd takes the outer quotes away)
        std::string command = "\"" + self.string() + "\" --child \"" + dir.string() + "\" " + name + "2";
#ifdef _WIN32
        command = "\"" + command + "\"";
#endif
        return std::system(command.c_str()) == 0 ? 0 : 3;
    }
    // the piped child: says it, and stays until it gets a line
    if (argc == 2 && !std::strcmp(argv[1], "--piped"))
    {
        printf("%s\n", Priority().c_str());
        fflush(stdout);
        return getchar() == EOF ? 4 : 0;
    }

    const fs::path dir = fs::temp_directory_path() /
                         ("recomparch_child_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
#ifdef _WIN32
    SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);   // (as the hub; whatever started the test may not be)
#endif
    const std::string mine = Priority();
    printf("this program: %s\n", mine.c_str());
    auto run = [&](const char* name, ChildPriority p) {
        std::string error;
        PlatformChild* c = Platform_StartChild(self, { "--child", dir.string(), name }, dir, dir / "log.txt", error, p);
        CHECK(c != nullptr);
        int code = 1;
        CHECK(c && Wait(c, code));
        printf("%s: %s; what it started: %s\n", name, ReadLine(dir / name).c_str(), ReadLine(dir / (std::string(name) + "2")).c_str());
    };
    run("low", ChildPriority::Low);
    // (Windows: a test queue may hold everything it runs below normal, this program too: a job object's limit, which
    // SetPriorityClass above can't lift. Then low and normal look the same, and only the rest can be checked.)
    bool held = false;
#ifdef _WIN32
    held = mine != "normal";
#endif
    if (held) printf("NOT CHECKED: this program is held at \"%s\", so whether a build is lower can't be seen here\n", mine.c_str());
    else
    {
        CHECK(Lower(mine, ReadLine(dir / "low")));
        CHECK(Lower(mine, ReadLine(dir / "low2")));
    }
    CHECK(Priority() == mine);
    run("normal", ChildPriority::Normal);
    CHECK(ReadLine(dir / "normal") == mine);
    CHECK(ReadLine(dir / "normal2") == mine);
    std::string error, piped;
    PlatformChild* game = Platform_StartChildPiped(self, { "--piped" }, dir, error);
    CHECK(game != nullptr);
    int code = 1;
    while (game && piped.empty())
    {
        for (const std::string& l : Platform_ChildLines(game)) piped = l;
        if (piped.empty() && Platform_ChildDone(game, code)) game = nullptr;   // (it ended without a word)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(game != nullptr);
    if (game)
    {
        while (!piped.empty() && piped.back() == '\r') piped.pop_back();
        printf("piped: %s\n", piped.c_str());
        CHECK(piped == mine);
        CHECK(Platform_ChildSend(game, "end"));
        CHECK(Wait(game, code));
    }
    CHECK(Priority() == mine);
    std::error_code ec;
    fs::remove_all(dir, ec);
    printf("child priority: %d of %d checks passed\n", s_checks - s_failed, s_checks);
    return s_failed ? 1 : 0;
}
