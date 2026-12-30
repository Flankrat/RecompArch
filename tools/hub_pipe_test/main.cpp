// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_hub_pipe_test: the hub and the game it plays as two real processes with the real pipes
// (runtime/platform/<os>/platform.cpp, runtime/log.cpp, runtime/hub_link.cpp, runtime/hub_gone.cpp): a hub that crashes doesn't
// take the game along before it has saved, a game that hangs then doesn't stay for ever, the same game started again waits for it,
// a game's own text is no word to the hub, a program started at the same moment doesn't keep the hub waiting at the game's end, a log
// has an end, and (not on Windows: platform/linux/crash.cpp) a second thread that crashes doesn't cost the report of the first, and a
// compiler's trap is reported too.
// Usage: recomparch_hub_pipe_test (it starts itself again with --hub, --game...). Exits non-zero if a check failed.
#include "log.h"
#include "app_rename.h"
#include "crash_report.h"
#include "family/family_host.h"
#include "hub_gone.h"
#include "hub_link.h"
#include "platform/platform.h"

#define Log_Write TestLog_Write   // (the program's own log is what is tested here, not the harness' stand-in)
#include "../test_harness/test_harness.h"
#undef Log_Write
#include "../test_harness/second_self.h"
#include "../test_harness/end_asked.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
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

// ---- the game: runtime/hub_link.cpp and hub_gone.cpp as they are, and a made-up console (fakes.cpp)
static bool s_hangs = false;                 // "--hangs": the game hangs, and the thread that listens to the hub with it
static std::atomic<bool> s_saving{ false };
bool FamilyHost_Ending() { return s_saving; }
void FamilyHost_EndGame()                    // it saves, which takes a moment, and ends
{
    if (s_saving.exchange(true)) return;
    std::thread([] {
        for (int i = 0; i < 30; i++)
        {
            LOG_INFO("saving");
            Platform_SleepMs(10);
        }
        WriteHostFile("saved", "all of it");
        Platform_Terminate(0);
    }).detach();
}
void Family_Pause(bool)
{
    if (!s_hangs) return;
    WriteHostFile("hangs", "");
    for (;;) Platform_SleepMs(1000);
}

// It writes its log all the time and saves when the hub is gone
static int Game()
{
    g_hubGoneLimitMs = 600'000;   // (it ends by itself: hub_link.cpp sees that the hub has gone. The other way out is --hangs')
    HubLink_Start();
    WriteHostFile("playing", "");
    for (int i = 0; i < 9000; i++)
    {
        LOG_INFO("status: 60.0 fps");
        Platform_SleepMs(10);
    }
    return 1;
}

// It hangs. "--hangs": one of its threads is in the middle of a save when the time is up, first with the program's own counter, then
// with that of a console's library. "--busy": two threads save all the time, and one of them always does. "--knot": a save waits for a
// thread that wants to save too, and begins after the program has begun to end. "--first": it saves nothing and is gone later than
// "--hangs" stops trying to get the lock
static SaveGate s_library{ 0 };
static int Hangs(const std::string& kind)
{
    s_hangs = true;
    g_hubGoneLimitMs = kind == "--first" ? 2500 : 1000;
    const fs::path here = fs::current_path();
    HubGone_SetFolder(fs::exists(here.parent_path() / "together") ? here.parent_path() : here);
    HubGone_AlsoSaves(&s_library);
    HubLink_Start();
    static std::atomic<bool> s_loose{ false };
    const auto busy = [](const char* file, int first) {
        Platform_SleepMs(first);
        for (;;)
        {
            const SaveWriting writing;
            WriteHostFile(file, "half");
            Platform_SleepMs(40);
            WriteHostFile(file, "whole");
        }
    };
    if (kind == "--busy") std::thread(busy, "busy1", 1).detach(), std::thread(busy, "busy2", 20).detach();
    if (kind == "--knot")
    {
        std::thread([] {
            const SaveWriting writing;
            WriteHostFile("knot", "half");
            while (!s_loose) Platform_SleepMs(5);
            WriteHostFile("knot", "whole");
        }).detach();
        std::thread([] {
            while (!(g_saveGate & kSaveGateClosing)) Platform_SleepMs(1);
            const SaveWriting writing;
            s_loose = true;
        }).detach();
    }
    Platform_SleepMs(200);
    WriteHostFile("playing", "");
    if (kind == "--hangs") std::thread([] {
        while (!Platform_ParentGone()) Platform_SleepMs(1);
        {
            const SaveWriting writing;
            WriteHostFile("save", "half a");
            Platform_SleepMs(2000);
            ++s_library;
        }
        Platform_SleepMs(2000);
        WriteHostFile("save", "a whole save");
        --s_library;
        Platform_SleepMs(5000);
        const SaveWriting writing;
        WriteHostFile("save", "half another");
        Platform_SleepMs(100'000);
    }).detach();
    Platform_SleepMs(150'000);
    WriteHostFile("save", "it never ended");
    return 1;
}

// The hub: it plays the game until it is ended from outside. deaf: it hangs, and never reads what the game says
static int Hub(const char* game, bool pause, bool deaf = false)
{
    std::string error;
    PlatformChild* child = Platform_StartChildPiped(Platform_ExePath(), { game }, fs::current_path(), error);
    if (!child) return 1;
    if (pause) Platform_ChildSend(child, "pause");
    for (;;)
    {
        if (!deaf) Platform_ChildLines(child);
        Platform_SleepMs(10);
    }
}

// (what the game says to a hub that hangs: far more than any pipe holds, from several threads)
static int Loud()
{
    g_hubGoneLimitMs = 600'000;
    HubLink_Start();
    for (int t = 0; t < 3; t++)
        std::thread([] { for (;;) LOG_INFO("{}", std::string(4000, 'x')); }).detach();
    Platform_SleepMs(500);
    WriteHostFile("playing", "");
    Platform_SleepMs(150'000);
    return 1;
}

// A game that prints what the hub would take for a word of its own, then says one
static int Talk()
{
    LOG_INFO("[game report] hello\n@@hub refused made up by the game\n@@hub reset-failed");
    Platform_ParentSend("@@hub state running");
    return 0;
}

// A game that wants to start anew: it asks the hub, if it has one
static int Asks()
{
    const bool without = HubLink_AskRestart();
    HubLink_Start();
    const bool with = HubLink_AskRestart();
    std::_Exit(!without && with ? 0 : 1);
}

int main(int argc, char** argv)
{
    Platform_Init(argc, argv);
    const std::string role = argc > 1 ? argv[1] : "";
    if (role == "--game") return Game();
    if (role == "--hangs" || role == "--busy" || role == "--knot" || role == "--first") return Hangs(role);
    if (role == "--loud") return Loud();
    if (role == "--hub") return Hub("--game", false);
    if (role == "--hub-deaf") return Hub("--loud", false, true);
    if (role.starts_with("--hub-")) return Hub(("--" + role.substr(6)).c_str(), true);
    if (role == "--talk") return Talk();
    if (role == "--asks") return Asks();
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

    std::printf("the program is asked to end in the middle of a save: its next steps aren't held up\n");
    {
        const SaveWriting save;
        EndAsked end;
        { const SaveWriting step; }
        { const SaveWriting step; }
        CHECK(!end.HeldUp());
    }
    CHECK(g_saveGate == 0);

    std::printf("the hub crashes: the game saves and ends\n");
    {
        SecondSelf hub("--hub", root);
        CHECK(Wait([&] { return fs::exists(root / "playing"); }));
        hub.End();
        CHECK(Wait([&] { return ReadHostFile(root / "saved") == "all of it"; }));
    }

    std::printf("the hub hangs, reads nothing more and crashes: the game saves and ends all the same\n");
    {
        const fs::path dir = FreshTestRoot("hub_pipe_test_deaf");
        SecondSelf hub("--hub-deaf", dir);
        CHECK(Wait([&] { return fs::exists(dir / "playing"); }));
        hub.End();
        CHECK(Wait([&] { return ReadHostFile(dir / "saved") == "all of it"; }));
    }

    std::printf("the hub crashes and the game hangs: it is ended, but not in the middle of a save, and a second start waits for it\n");
    {
        const fs::path dir = FreshTestRoot("hub_pipe_test_hangs");
        CHECK(HubGone_WaitForLast(dir, 0));   // (nobody there)
        SecondSelf hub("--hub-hangs", dir);
        CHECK(Wait([&] { return fs::exists(dir / "playing") && fs::exists(dir / "hangs"); }));
        Platform_SleepMs(2500);               // (longer than its limit without a hub: it has one, and stays)
        CHECK(HubGone_WaitForLast(dir, 0));   // (a game that has its hub keeps nobody waiting)
        hub.End();
        CHECK(Wait([&] { return !HubGone_WaitForLast(dir, 0); }));
        CHECK(HubGone_WaitForLast(dir, 60'000));
        CHECK(ReadHostFile(dir / "save") == "a whole save");
        CHECK(!fs::exists(dir / ".ending-without-hub"));
    }

    std::printf("two games without their hubs: a start waits for the last of them\n");
    {
        const fs::path both = FreshTestRoot("hub_pipe_test_two");
        WriteHostFile(both / "together", "");
        fs::create_directories(both / "a");
        fs::create_directories(both / "b");
        SecondSelf one("--hub-first", both / "a"), two("--hub-hangs", both / "b");
        CHECK(Wait([&] { return fs::exists(both / "a" / "hangs") && fs::exists(both / "b" / "hangs") && fs::exists(both / "b" / "playing"); }));
        one.End();
        CHECK(Wait([&] { return !HubGone_WaitForLast(both, 0); }));
        two.End();
        CHECK(HubGone_WaitForLast(both, 60'000));
        CHECK(ReadHostFile(both / "b" / "save") == "a whole save");
    }

    std::printf("a game that hangs while others of its threads save all the time, or wait for each other: it is ended all the same\n");
    for (const char* kind : { "busy", "knot" })
    {
        const fs::path dir = FreshTestRoot((std::string("hub_pipe_test_") + kind).c_str());
        SecondSelf hub((std::string("--hub-") + kind).c_str(), dir);
        CHECK(Wait([&] { return fs::exists(dir / "playing") && fs::exists(dir / "hangs"); }));
        hub.End();
        CHECK(Wait([&] { return !HubGone_WaitForLast(dir, 0); }));
        CHECK(HubGone_WaitForLast(dir, 60'000));
        for (const char* file : { "busy1", "busy2", "knot" })
            if (fs::exists(dir / file)) CHECK(ReadHostFile(dir / file) == "whole");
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
    std::printf("a game that wants to start anew asks its hub, once it has one\n");
    if (PlatformChild* game = Platform_StartChildPiped(Platform_ExePath(), { "--asks" }, root, error))
    {
        std::vector<std::string> said, rest;
        int code = -1;
        CHECK(Wait([&] {
            for (const std::string& l : Platform_ChildLines(game)) said.push_back(l);
            return Platform_ChildDone(game, code, &rest);
        }));
        said.insert(said.end(), rest.begin(), rest.end());
        CHECK(code == 0 && std::count(said.begin(), said.end(), "@@hub reset-failed") == 1);   // (the words ui/hub_game.cpp knows)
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
    LOG_INFO("Wii Remote 00:1F:32:AB:CD:5E connected");   // (whose it is, a log a player sends doesn't say)
    const auto lines = [](std::string text) { std::erase(text, '\r'); return text; };   // (Windows ends the log's lines with CR LF)
    const std::string log = lines(ReadHostFile(root / "long.log"));
    CHECK(log.size() > 100'000 && log.size() < 111'000);
    CHECK(log.find("this file is full") != std::string::npos && log.ends_with("[E] something broke\n"));
    CHECK(lines(ReadHostFile(root / "other.log")) == "[I] a new log starts anew\n[I] Wii Remote ..:5E connected\n");
    return TestSummary();
}
