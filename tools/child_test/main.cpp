// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_child_test: the priority of the programs the hub starts (platform.h ChildPriority),
// through the real platform code. It starts itself as the child, which writes down what the system
// says its priority is and starts itself once more, as a build script starts its compilers:
//   Low       a build: the child and what it starts are below normal (Windows: the priority class;
//             Linux: nice, and the session's nice where the kernel has autogroup)
//   Normal    a piece of code a playing game waits for: as this program
//   piped     a game the hub plays: as this program
// and this program's own priority stays as it was. Then what becomes of such a child: its exit code
// arrives, nothing of it is left when it has ended, and when a hub with a build under way is killed
// outright, the build and what it started end too. And a game that starts itself again (Platform_Restart)
// has the arguments it had, with the controllers' numbers of that moment. It runs in a new folder of its own.
// It may itself run at a lower priority (a test queue): the checks compare with its own.
// On Windows also: a program that ends itself makes its threads below normal priority normal ones first, or a full computer keeps it for seconds;
// and while it runs none of its threads stays at idle priority, but one below normal does.
// Usage: recomparch_child_test   (exit code 0 when every check passes)
#include "input/pad_ports.h"
#include "platform/platform.h"

#include <cctype>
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
#include <signal.h>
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
#ifdef _WIN32
void CrashReport_SessionEnd();   // (starts a thread in the middle of the end, for TestSlowThreads)
#else
void CrashReport_SessionEnd() {}
#endif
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

static int OwnPid()
{
#ifdef _WIN32
    return (int)GetCurrentProcessId();
#else
    return getpid();
#endif
}

static bool Runs(int pid)
{
#ifdef _WIN32
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
    const bool runs = h && WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    if (h) CloseHandle(h);
    return runs;
#elif defined(__APPLE__)
    return pid > 0 && kill(pid, 0) == 0;   // (no /proc there)
#else
    // (one that has ended and that nobody has asked about yet still has its number, but no command line)
    return pid > 0 && !ReadLine("/proc/" + std::to_string(pid) + "/cmdline").empty();
#endif
}

// ended by the system on the spot, as a crash would: nothing of the program runs any more
static void Kill(int pid)
{
#ifdef _WIN32
    if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)pid))
    {
        TerminateProcess(h, 9);
        CloseHandle(h);
    }
#else
    kill(pid, SIGKILL);
#endif
}

template <class F> static bool Within(int seconds, F&& what)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!what() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return what();
}

static int Number(const fs::path& p) { return std::atoi(ReadLine(p).c_str()); }

#ifdef __linux__
// The processes of this group; own: only those that are (a copy of) this test program
static int InGroup(int group, bool own)
{
    std::error_code ec;
    const fs::path self = fs::read_symlink("/proc/self/exe", ec);
    int n = 0;
    for (const fs::directory_entry& e : fs::directory_iterator("/proc", ec))
    {
        const std::string name = e.path().filename().string();
        if (!std::isdigit((unsigned char)name[0]) || getpgid(std::atoi(name.c_str())) != group || !Runs(std::atoi(name.c_str()))) continue;
        n += !own || fs::read_symlink(e.path() / "exe", ec) == self;
    }
    return n;
}
#endif

// The parts of a hub that dies, each this program again: "hub" starts "build" as the hub starts one,
// that starts "tool" as a build script does, and each notes its number. A "tool" would run for a minute
static int Part(const fs::path& self, const fs::path& dir, const std::string& part)
{
    std::ofstream(dir / (part + ".tmp")) << OwnPid() << "\n";
    fs::rename(dir / (part + ".tmp"), dir / part);
    if (part == "build")
    {
        std::string command = "\"" + self.string() + "\" --part \"" + dir.string() + "\" tool";
#ifdef _WIN32
        command = "\"" + command + "\"";
#endif
        return std::system(command.c_str());
    }
    std::string error;
    if (part == "hub" && !Platform_StartChild(self, { "--part", dir.string(), "build" }, dir, dir / "log.txt", error, ChildPriority::Low)) return 1;
    std::this_thread::sleep_for(std::chrono::seconds(60));
    return 0;
}

#ifdef _WIN32
static bool s_lateThread = false;
static bool GetLine()
{
    char line[64];
    return fgets(line, sizeof line, stdin) != nullptr;
}
static void SlowThread(int priority)
{
    std::thread([priority] {
        SetThreadPriority(GetCurrentThread(), priority);
        printf("%lu\n", GetCurrentThreadId());
        fflush(stdout);
        Sleep(INFINITE);
    }).detach();
}
// (the program calls it in its end, before the threads are raised)
void CrashReport_SessionEnd()
{
    if (!s_lateThread) return;
    SlowThread(THREAD_PRIORITY_BELOW_NORMAL);
    GetLine();   // ("go on": the test has its handle)
}
// A program with waiting threads of low priority: an idle one, as NVIDIA's D3D11 driver has, and one below normal, as those that build our shaders
// (gx/renderer.cpp). Says their numbers and ends itself at a line. In the middle of its end comes a third one (CrashReport_SessionEnd above)
static int SlowThreads(bool outright)
{
    SlowThread(THREAD_PRIORITY_IDLE);
    SlowThread(THREAD_PRIORITY_BELOW_NORMAL);
    if (!GetLine()) return 4;
    s_lateThread = true;
    if (outright) Platform_Terminate(7);
    Platform_ExitProcess(7);
}

// Not how long the end takes (that depends on what else the computer does), but the priority the threads had in the end: a handle still tells it
static void TestSlowThreads(const fs::path& self, const fs::path& dir, const char* how)
{
    std::string error;
    PlatformChild* c = Platform_StartChildPiped(self, { how }, dir, error);
    CHECK(c != nullptr);
    int code = 0;
    std::vector<HANDLE> threads;
    std::string before, after;
    const auto open = [&](size_t count) {
        while (c && threads.size() < count)
        {
            for (const std::string& l : Platform_ChildLines(c))
                if (const HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, std::strtoul(l.c_str(), nullptr, 10)))
                    before += " " + std::to_string(GetThreadPriority(h)), threads.push_back(h);
            if (threads.size() < count && Platform_ChildDone(c, code)) c = nullptr;   // (it ended too early)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    };
    open(2);
    CHECK(before == " -15 -1" || before == " -1 -15");
    CHECK(c && Platform_ChildSend(c, "end"));
    open(3);                                                    // (the one made meanwhile)
    CHECK(before.ends_with(" -1") && threads.size() == 3);
    CHECK(c && Platform_ChildSend(c, "go on"));
    CHECK(c && !Wait(c, code) && code == 7);
    for (const HANDLE h : threads)
    {
        CHECK(WaitForSingleObject(h, 20000) == WAIT_OBJECT_0);
        after += " " + std::to_string(GetThreadPriority(h));
        CloseHandle(h);
    }
    CHECK(after == " 0 0 0");
    printf("%s: its waiting threads' priorities%s, in the end%s\n", how, before.c_str(), after.c_str());
}
#endif

#ifdef _WIN32
// A running program with a waiting thread of idle priority and one below normal: says their numbers, and stays until it gets a line
extern bool g_noThreadSnapshot;             // (platform/win32/platform.cpp)
static int WatchedThreads(int argc, char** argv)
{
    g_noThreadSnapshot = !std::strcmp(argv[1], "--watched-list");
    Platform_Init(argc, argv);              // (as the program does first of all: from here on it looks after them)
    for (const int priority : { THREAD_PRIORITY_IDLE, THREAD_PRIORITY_BELOW_NORMAL })
    {
        const HANDLE h = CreateThread(nullptr, 0, [](void*) -> DWORD { Sleep(INFINITE); return 0; }, nullptr, CREATE_SUSPENDED, nullptr);
        SetThreadPriority(h, priority);
        ResumeThread(h);
        printf("%lu\n", GetThreadId(h));
    }
    fflush(stdout);
    return getchar() == EOF ? 4 : 0;
}

// The priorities are read, not how long anything takes: a full computer isn't needed
// how: --watched, or --watched-list: with the list of all programs' threads, as where the snapshot can't be made (Wine)
static void TestWatch(const fs::path& self, const fs::path& dir, const char* how)
{
    std::string error;
    std::vector<std::string> said;
    PlatformChild* c = Platform_StartChildPiped(self, { how }, dir, error);
    int code = 0;
    while (c && said.size() < 2)
    {
        for (const std::string& l : Platform_ChildLines(c)) said.push_back(l);
        if (said.size() < 2 && Platform_ChildDone(c, code)) c = nullptr;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const auto open = [&](size_t i) { return c ? OpenThread(THREAD_QUERY_LIMITED_INFORMATION | THREAD_SET_INFORMATION, FALSE, std::strtoul(said[i].c_str(), nullptr, 10)) : nullptr; };
    const HANDLE idle = open(0), below = open(1);
    CHECK(idle && below);
    if (!idle || !below) return;
    const auto isRaised = [&] {
        for (int i = 0; i < 3000 && GetThreadPriority(idle) != THREAD_PRIORITY_NORMAL; i++) Sleep(10);
        return GetThreadPriority(idle) == THREAD_PRIORITY_NORMAL;
    };
    CHECK(isRaised());
    CHECK(SetThreadPriority(idle, THREAD_PRIORITY_IDLE));       // (as a driver might, that lowers it again)
    CHECK(isRaised());
    CHECK(GetThreadPriority(below) == THREAD_PRIORITY_BELOW_NORMAL);
    CloseHandle(idle);
    CloseHandle(below);
    CHECK(Platform_ChildSend(c, "end"));
    CHECK(Wait(c, code));
}
#endif

static void TestEnds(const fs::path& self, const fs::path& dir)
{
    // the exit code is the program's own, and nothing of it is left afterwards
    std::string error;
    PlatformChild* c = Platform_StartChild(self, { "--exit", "7" }, dir, dir / "log.txt", error);
    CHECK(c != nullptr);
    int code = 0;
    CHECK(c && !Wait(c, code) && code == 7);
#ifdef __linux__
    c = Platform_StartChild("/bin/sh", { "-c", "echo $$ > group; kill -9 $$" }, dir, dir / "log.txt", error);
    CHECK(c && !Wait(c, code) && code == 128 + 9);
    CHECK(Number(dir / "group") > 0 && Within(20, [&] { return InGroup(Number(dir / "group"), false) == 0; }));
#endif
    // a hub with a build under way is killed
    PlatformChild* hub = Platform_StartChildPiped(self, { "--part", dir.string(), "hub" }, dir, error);
    CHECK(hub != nullptr);
    CHECK(Within(20, [&] { return Runs(Number(dir / "hub")) && Runs(Number(dir / "build")) && Runs(Number(dir / "tool")); }));
#ifdef __linux__
    // (what watches over the build is no copy of the hub: that would keep the hub's memory shared, and a game
    // that compiles while it plays would copy every page it writes to)
    CHECK(InGroup(Number(dir / "build"), true) == 2);
#endif
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(Runs(Number(dir / "build")) && Runs(Number(dir / "tool")));   // (while the hub lives, they go on)
    Kill(Number(dir / "hub"));
    CHECK(Within(20, [&] { return !Runs(Number(dir / "build")) && !Runs(Number(dir / "tool")); }));
    printf("a killed hub: the build %s, what it started %s\n", Runs(Number(dir / "build")) ? "still runs" : "ended",
           Runs(Number(dir / "tool")) ? "still runs" : "ended");
    if (hub) Wait(hub, code);
}

// A game that starts itself again: "--restart <folder> <words> --pad-ports <numbers>". The first time a second controller
// has come; the second time it notes the arguments it got, one a line
static int Restarts(int argc, char** argv)
{
    const fs::path dir = argv[2];
    if (fs::exists(dir / "first"))
    {
        std::ofstream f(dir / "args.tmp", std::ios::binary);
        for (int i = 3; i < argc; i++) f << argv[i] << "\n";
        f.close();
        fs::rename(dir / "args.tmp", dir / "args");
        return 0;
    }
    std::ofstream(dir / "first") << "1\n";
    Platform_Init(argc, argv);
    PadPorts_TakeOver(argv[argc - 1]);
    g_padPorts.Arrive("Pad two\n\nusb/2", 0b10);
    Platform_Restart(false, false);
}
static void TestRestart(const fs::path& self, const fs::path& dir)
{
    const std::string words = "C:\\a folder\\with \"quotes\"\\", before = ",,,0aa/";
    std::string error;
    PlatformChild* c = Platform_StartChild(self, { "--restart", dir.string(), words, "--pad-ports", before }, dir, dir / "log.txt", error);
    CHECK(c != nullptr);
    // (first this: once the first program is seen to be over, Windows ends what it started, the second one too)
    CHECK(Within(20, [&] { return fs::exists(dir / "args"); }));
    int code = 0;
    CHECK(c && Wait(c, code));
    std::ifstream f(dir / "args", std::ios::binary);
    std::vector<std::string> got;
    for (std::string line; std::getline(f, line);) got.push_back(line);
    PadPorts now;
    now.Take(",,,0aa");
    now.Arrive("Pad two\n\nusb/2", 0b10);
    CHECK((got == std::vector<std::string>{ words, "--pad-ports", now.Text() + "/" }));
}

int main(int argc, char** argv)
{
    const fs::path self = fs::absolute(argv[0]);
    if (argc > 3 && !std::strcmp(argv[1], "--restart")) return Restarts(argc, argv);
    if (argc == 4 && !std::strcmp(argv[1], "--part")) return Part(self, argv[2], argv[3]);
    if (argc == 3 && !std::strcmp(argv[1], "--exit")) return std::atoi(argv[2]);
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
#ifdef _WIN32
    if (argc == 2 && (!std::strcmp(argv[1], "--slow-terminate") || !std::strcmp(argv[1], "--slow-exit"))) return SlowThreads(!std::strcmp(argv[1], "--slow-terminate"));
    if (argc == 2 && (!std::strcmp(argv[1], "--watched") || !std::strcmp(argv[1], "--watched-list"))) return WatchedThreads(argc, argv);
#endif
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
    TestRestart(self, dir);
    TestEnds(self, dir);
#ifdef _WIN32
    TestSlowThreads(self, dir, "--slow-terminate");
    TestSlowThreads(self, dir, "--slow-exit");
    TestWatch(self, dir, "--watched");
    TestWatch(self, dir, "--watched-list");
#endif
    std::error_code ec;
    fs::remove_all(dir, ec);
    printf("programs the hub starts: %d of %d checks passed\n", s_checks - s_failed, s_checks);
    return s_failed ? 1 : 0;
}
