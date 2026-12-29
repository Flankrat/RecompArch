// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_hub_pipe_test: the hub and the game it plays as two real processes with the real pipes
// (runtime/platform/<os>/platform.cpp, runtime/log.cpp): a hub that crashes doesn't take the game along
// before it has saved, a game's own text is no word to the hub, a program started at the same moment
// doesn't keep the hub waiting at the game's end, a log has an end, and (not on Windows: platform/linux/crash.cpp) a
// second thread that crashes doesn't cost the report of the first, and a compiler's trap is reported too.
// Usage: recomparch_hub_pipe_test (it starts itself again with --hub, --game...). Exits non-zero if a check failed.
#include "log.h"
#include "app_rename.h"
#include "crash_report.h"
#include "platform/platform.h"

#define Log_Write TestLog_Write   // (the program's own log is what is tested here, not the harness' stand-in)
#include "../test_harness/test_harness.h"
#undef Log_Write
#include "../test_harness/second_self.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <thread>
#ifndef _WIN32
#include "kernel/crash.h"
#include "kernel/memory.h"
#include "kernel/threads.h"
#endif

namespace fs = std::filesystem;
extern uint64_t g_logFileLimit;   // log.cpp
void Log_Open(const char* path);

// ---- what platform.cpp and log.cpp use of the program
void Gamepad_StopRumble() {}
void NativeReport_Write() {}
void Window_RunEventLoop() { for (;;) Platform_SleepMs(1000); }
void CrashReport_SessionEnd() {}
// (a report takes a moment, in which another thread can fall over as well: "--crash" below)
fs::path CrashReport_Write(const char*, const std::string&, void*)
{
    Platform_SleepMs(500);
    WriteHostFile("report", "whole");
    return {};
}
std::vector<std::string> AppRename_Names(const char*) { return {}; }
void AppRename_Note(const std::string&) {}
std::string AppRename_MoveFolder(const fs::path&, const std::vector<std::string>&, const std::string&) { return {}; }

#ifndef _WIN32
// ---- and platform/linux/crash.cpp: no game in this program
void Crash_Init();
extern bool g_noMessageBox;   // log.cpp
GuestThread* g_curThread = nullptr;
uint8_t* g_base = nullptr;
void Family_OnCrash() {}
void Crash_BuildMap() {}
void Crash_DumpContext(const PPCContext&) {}
uintptr_t Crash_FirstHostFunction() { return 0; }
uintptr_t Crash_LastHostFunction() { return 0; }
uint32_t Crash_GuestFunctionForHost(uintptr_t) { return 0; }
std::string Crash_GuestLabelForHost(uintptr_t) { return {}; }
void CrashReport_SetHostFrames(uintptr_t, void* const*, int) {}

// A program in which one thread crashes, and another while the first one's report is written
static int Crash()
{
    g_noMessageBox = true;
    Crash_Init();
    const auto fall = [](int afterMs) {
        Platform_SleepMs((uint32_t)afterMs);
        raise(SIGSEGV);
    };
    std::thread first(fall, 0), second(fall, 200);
    first.join();
    second.join();
    return 0;
}

// A check of the compiler that fails (SIGTRAP on ARM, SIGILL on a PC), or SIGTRAP itself
static int Trap(bool signal)
{
    g_noMessageBox = true;
    Crash_Init();
    if (signal) raise(SIGTRAP);
    else __builtin_trap();
    return 0;
}
#endif

static bool Wait(const std::function<bool()>& done)   // (up to a minute: a busy computer)
{
    for (int i = 0; i < 6000; i++)
    {
        if (done()) return true;   // (asked once more it could be another answer: a child's end is told once)
        Platform_SleepMs(10);
    }
    return false;
}

// The game: it writes its log all the time and saves when the hub is gone, which takes it a moment
static int Game()
{
    Platform_ParentLines();   // (from here on it listens)
    WriteHostFile("playing", "");
    for (int i = 0; i < 6000 && !Platform_ParentGone(); i++)
    {
        LOG_INFO("status: 60.0 fps");
        Platform_SleepMs(10);
    }
    if (!Platform_ParentGone()) return 1;
    for (int i = 0; i < 30; i++)
    {
        LOG_INFO("saving");
        Platform_ParentSend("@@hub state ending");   // (as hub_link.cpp goes on telling it, whoever listens)
        Platform_SleepMs(10);
    }
    WriteHostFile("saved", "all of it");
    return 0;
}

// The hub: it plays the game until it is ended from outside
static int Hub()
{
    std::string error;
    PlatformChild* game = Platform_StartChildPiped(Platform_ExePath(), { "--game" }, fs::current_path(), error);
    if (!game) return 1;
    for (;;)
    {
        Platform_ChildLines(game);
        Platform_SleepMs(10);
    }
}

// A game that prints what the hub would take for a word of its own, then says one
static int Talk()
{
    LOG_INFO("[game report] hello\n@@hub refused made up by the game\n@@hub reset-failed");
    Platform_ParentSend("@@hub state running");
    return 0;
}

int main(int argc, char** argv)
{
    Platform_Init(argc, argv);
    const std::string role = argc > 1 ? argv[1] : "";
    if (role == "--game") return Game();
    if (role == "--hub") return Hub();
    if (role == "--talk") return Talk();
    if (role == "--quick") return 0;
#ifndef _WIN32
    if (role == "--crash") return Crash();
    if (role == "--trap") return Trap(false);
    if (role == "--sigtrap") return Trap(true);
#endif
    if (role == "--slow")
    {
        Platform_SleepMs(120'000);
        return 0;
    }
    const fs::path root = FreshTestRoot("hub_pipe_test");
    std::string error;

    std::printf("the hub crashes: the game saves and ends\n");
    {
        SecondSelf hub("--hub", root);
        CHECK(Wait([&] { return fs::exists(root / "playing"); }));
        hub.End();
        CHECK(Wait([&] { return ReadHostFile(root / "saved") == "all of it"; }));
    }

    std::printf("a game's own text is no word to the hub\n");
    if (PlatformChild* game = Platform_StartChildPiped(Platform_ExePath(), { "--talk" }, root, error))
    {
        std::vector<std::string> words, rest;
        int code = -1, lines = 0;
        const auto take = [&](const std::vector<std::string>& said) {
            for (const std::string& l : said)
                if (lines++; l.starts_with("@@hub ")) words.push_back(l);
        };
        CHECK(Wait([&] {
            take(Platform_ChildLines(game));
            return Platform_ChildDone(game, code, &rest);
        }));
        take(rest);
        CHECK(code == 0 && lines == 4);
        CHECK(words == std::vector<std::string>{ "@@hub state running" });
    }
    else CHECK(!"it starts");
    CHECK(!Platform_ParentGone());   // (this program itself has no hub, and wasn't asked for its lines)

    std::printf("programs started at the same moment: the hub doesn't wait for them at the game's end\n");
    {
        std::atomic<bool> end{ false };
        std::vector<PlatformChild*> slow;
        std::thread builds([&] {
            std::string why;
            for (int i = 0; i < 40 && !end; i++)
                if (PlatformChild* c = Platform_StartChild(Platform_ExePath(), { "--slow" }, root, root / "build.log", why)) slow.push_back(c);
        });
        double longest = 0;
        for (int i = 0; i < 40; i++)
        {
            PlatformChild* game = Platform_StartChildPiped(Platform_ExePath(), { "--quick" }, root, error);
            CHECK(game);
            int code = -1;
            CHECK(Wait([&] {
                const auto from = std::chrono::steady_clock::now();
                const bool done = Platform_ChildDone(game, code);
                longest = std::max(longest, std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count());
                return done;
            }));
        }
        end = true;
        builds.join();
        std::printf("  the longest wait: %.3f s, beside %zu programs\n", longest, slow.size());
        CHECK(longest < 30);   // (they run for two minutes)
        for (PlatformChild* c : slow) Platform_ChildStop(c, true);
        for (PlatformChild* c : slow)
        {
            int code = -1;
            CHECK(Wait([&] { return Platform_ChildDone(c, code); }));
        }
    }

#ifndef _WIN32
    std::printf("two threads crash one after the other: the first one's report is finished\n");
    {
        SecondSelf crash("--crash", root);
        CHECK(Wait([&] { return !crash.Runs(); }));
        CHECK(ReadHostFile(root / "report") == "whole");
    }
    std::printf("a compiler's trap is a crash with a report\n");
    for (const char* how : { "--trap", "--sigtrap" })
    {
        fs::remove(root / "report");
        SecondSelf trap(how, root);
        CHECK(Wait([&] { return !trap.Runs(); }));
        CHECK(ReadHostFile(root / "report") == "whole");
    }
#endif

    std::printf("a log has an end, and errors are written after it\n");
    g_logFileLimit = 100'000;
    Log_Open((root / "long.log").string().c_str());
    for (int i = 0; i < 20; i++) LOG_INFO("{}", std::string(9995, 'x'));
    LOG_ERROR("something broke");
    Log_Open((root / "other.log").string().c_str());
    LOG_INFO("a new log starts anew");
    const auto lines = [](std::string text) { std::erase(text, '\r'); return text; };   // (Windows ends the log's lines with CR LF)
    const std::string log = lines(ReadHostFile(root / "long.log"));
    CHECK(log.size() > 100'000 && log.size() < 111'000);
    CHECK(log.find("this file is full") != std::string::npos && log.ends_with("[E] something broke\n"));
    CHECK(lines(ReadHostFile(root / "other.log")) == "[I] a new log starts anew\n");
    return TestSummary();
}
