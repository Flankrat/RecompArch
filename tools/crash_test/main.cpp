// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_crash_test (Windows only): a program that crashes leaves its report, whatever it held at that
// moment (runtime/platform/win32/crash_watch.h). The real crash handler, watcher and report writer; only
// the console's parts are stand-ins. It starts itself once per case, as the hub starts a game: with a pipe
// for its output. The case crashes; then the report's folder, the pipe and the exit code are looked at.
//   open         a fault on the main thread
//   thread       a fault on another thread
//   memory       no memory left at all (a limit on the process): even throwing std::bad_alloc fails then
//   uncaught     nobody catches a std::bad_alloc, but there is memory left: std::terminate
//   overflow     calls nested until the stack is used up
//   loader       another thread holds the loader's lock
//   loader-own   the crashing thread holds it itself
//   heap         another thread holds the heap's lock: any allocation in the program hangs
//   details      what adds the program's own part to the report crashes too
//   closing      a fault after the session's orderly end (CrashReport_SessionEnd)
//   failfast     ended by __fastfail: the handler is never asked
//   unwatched    a fault, and the watcher is gone: the report is written from inside
//   clean, code1 no crash: no report
// Usage: recomparch_crash_test [case]   (exit code 0 when every check passes)
#include "crash_report.h"
#include "cpu/cpu.h"
#include "cpu/game_build.h"
#include "family/family_core.h"
#include "game_folder.h"
#include "install/local_games.h"
#include "install/rom_games.h"
#include "install/verify.h"
#include "kernel/crash.h"
#include "kernel/memory.h"
#include "kernel/threads.h"
#include "platform/platform.h"
#include "platform/win32/crash_watch.h"
#include "version.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>
#include <tlhelp32.h>

namespace fs = std::filesystem;

// ---------------------------------------------------------------- stand-ins
extern const char g_version[] = "v0.0.0-test";
bool g_noMessageBox = true;
uint32_t g_framesPresented = 4711;
std::atomic<uint64_t> g_lastIrqCheckTb{ 0 }, g_uiPumpMs{ 0 };
static std::string s_case;
static fs::path s_logFile;
void Log_Write(int level, const std::string& text)
{
    if (s_logFile.empty()) return;
    std::ofstream(s_logFile, std::ios::app | std::ios::binary) << "[" << level << "] " << text << "\n";
}
[[noreturn]] void Fatal(const std::string&) { std::_Exit(5); }
void NativeReport_Write() {}
void Gamepad_StopRumble() {}
void Crash_BuildMap() {}
void Crash_DumpContext(const PPCContext&) {}
uint32_t Crash_GuestFunctionForHost(uintptr_t) { return 0; }
// (every address counts as the game's: a name only the program itself knows)
uintptr_t Crash_FirstHostFunction() { return 1; }
uintptr_t Crash_LastHostFunction() { return (uintptr_t)-1 - 0x100000; }
std::string Crash_GuestLabelForHost(uintptr_t)
{
    if (s_case == "details") *(volatile int*)(uintptr_t)16 = 1;
    return "fn_80012340 made_up";
}
GuestThread* g_curThread = nullptr;
uint8_t* g_base = nullptr;
std::string Cpu_GuestFunctionLabel(uint32_t) { return {}; }
uint64_t Timebase_Now() { return 0; }
void Family_OnCrash() {}
fs::path GameBuild_Log(const GameInfo&) { return {}; }
fs::path LocalGames_RecipeDir(const GameInfo&) { return {}; }
std::string Install_Fingerprint(const fs::path&) { return {}; }
bool GameFolder_PerGame() { return false; }
fs::path GameFolder_Of(const GameInfo&) { return {}; }
fs::path GameFolder_ConsoleSettings(const char*) { return {}; }
const RomConsole* RomConsole_At(size_t) { return nullptr; }
const RomConsole* RomConsole_OfId(const std::string&) { return nullptr; }
// (one cartridge game is installed: its title and folder are the player's file name)
static const std::string kFileName = "Quimbert Secret Hack", kFolder = "QuimbertSecretHack";
bool Rom_ReadInstall(const fs::path&, RomInfo& rom) { return rom.id = "GB758D6336", rom.title = kFileName, true; }
std::string Rom_TitleOf(const fs::path& file) { return file.stem().string(); }

static int s_checks = 0, s_failed = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        s_checks++;                                                                   \
        if (!(cond)) { s_failed++; printf("FAILED line %d: %s\n", __LINE__, #cond); } \
    } while (0)

// ---------------------------------------------------------------- the crashing program
static __declspec(noinline) void Fault()
{
    // on the stack, which the minidump copies
    char name[64];
    wchar_t path[64];
    strcpy_s(name, kFileName.c_str());
    swprintf_s(path, L"D:\\games\\%hs\\saves", kFolder.c_str());
    char* volatile keep = name;
    wchar_t* volatile keepPath = path;
    *(volatile int*)(uintptr_t)8 = keep[0] + keepPath[0];
}
static __declspec(noinline) int Deeper(volatile char* above)
{
    volatile char here[200];
    here[0] = above[0];
    return Deeper(here) + here[1];
}
static void HoldLoaderLock()
{
    using Lock = LONG(NTAPI*)(ULONG, ULONG*, ULONG_PTR*);
    ULONG_PTR cookie = 0;
    const auto lock = (Lock)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "LdrLockLoaderLock");
    lock(0, nullptr, &cookie);
}
static void Elsewhere(void (*hold)())   // on another thread, which then stays as it is
{
    static HANDLE held = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    static void (*what)() = hold;
    CreateThread(nullptr, 0, [](void*) -> DWORD { what(); SetEvent(held); Sleep(INFINITE); return 0; }, nullptr, 0, nullptr);
    WaitForSingleObject(held, INFINITE);
}

static int Crash(const fs::path& dir)
{
    s_logFile = dir / "RecompArch.log";
    CrashReport_SessionStart(dir);
    CrashReport_SetLogPath(s_logFile);
    Log_Write(1, "the made-up game starts");
    Crash_InitProgram(true);
    static GameInfo info{};
    info.title = "Made-up Game", info.id = "xgtst";
    static GameRelease release{};
    release.gameId = "GTST01", release.name = "USA", release.gameInfo = &info;
    CrashReport_SetGameName(release);   // (after the watcher's start: it learns of it)
    if (s_case != "closing" && s_case != "memory" && s_case != "uncaught") Crash_Init();   // (those: the hub's way, nothing but unhandled faults)
    Log_Write(1, "ready");
    if (s_case == "open" || s_case == "details") Fault();
    if (s_case == "thread")
    {
        std::thread(Fault).detach();
        Sleep(INFINITE);
    }
    if (s_case == "overflow")
    {
        volatile char c = 1;
        return Deeper(&c);
    }
    if (s_case == "memory")
    {
        const HANDLE job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        limit.ProcessMemoryLimit = 256u << 20;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof(limit));
        AssignProcessToJobObject(job, GetCurrentProcess());
        for (size_t size = 16u << 20; size > 16; size /= 2)
            while (void* p = ::operator new(size, std::nothrow)) std::memset(p, 1, size);
        for (;;) *new char[64] = 1;
    }
    if (s_case == "uncaught") return (new char[(size_t)1 << 62])[0];
    if (s_case == "loader") Elsewhere(HoldLoaderLock), Fault();
    if (s_case == "loader-own") HoldLoaderLock(), Fault();
    if (s_case == "heap") Elsewhere([] { HeapLock(GetProcessHeap()); }), Fault();
    if (s_case == "closing") CrashReport_SessionEnd(), Fault();
    if (s_case == "failfast") __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    if (s_case == "unwatched")
    {
        const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        PROCESSENTRY32W e{ sizeof(e) };
        for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e))
            if (e.th32ParentProcessID == GetCurrentProcessId())
                if (const HANDLE p = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, e.th32ProcessID)) TerminateProcess(p, 0), WaitForSingleObject(p, 5000);
        Fault();
    }
    Platform_ExitProcess(s_case == "code1" ? 1 : 0);
    return 9;
}

// ---------------------------------------------------------------- the checks
static std::string ReadAll(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

static void Look(const fs::path& root, const char* name, int wanted)
{
    s_case = name;
    const fs::path dir = root / name;
    fs::create_directories(dir / "games" / kFolder / "game" / "GB758D6336");
    std::string error;
    const uint64_t began = GetTickCount64();
    PlatformChild* c = Platform_StartChildPiped(Platform_ExePath(), { name, dir.string() }, dir, error);
    CHECK(c != nullptr);
    int code = -1;
    // (Platform_ChildDone waits for the pipe's end: it hangs here if the watcher had been given an end of it)
    while (c && !Platform_ChildDone(c, code))
    {
        Sleep(20);
        if (GetTickCount64() - began > 90000) Platform_ChildStop(c);
    }
    const double seconds = (GetTickCount64() - began) / 1000.0;
    std::vector<fs::path> reports, others;
    for (auto& e : fs::directory_iterator(dir / "crash_reports")) (e.is_directory() ? reports : others).push_back(e.path());
    std::printf("== %s: %.1f s, code %x, %zu report(s)\n", name, seconds, (unsigned)code, reports.size());
    CHECK(code == wanted || (s_case == "memory" && code == 3));
    CHECK(others.empty());   // (no marker left: the next start says nothing of this session)
    const bool crash = wanted != 0 && wanted != 1;
    CHECK(reports.size() == (crash ? 1u : 0u));
    if (reports.empty()) return;
    const std::string report = ReadAll(reports[0] / "report.txt"), stack = ReadAll(reports[0] / "stack.txt"), dump = ReadAll(reports[0] / "minidump.dmp");
    const bool ended = s_case == "failfast", stopped = s_case == "uncaught", memory = s_case == "memory";
    // (the program could add nothing: a lock its new thread or its memory needs is held for ever, or it crashed again)
    const bool silent = s_case == "heap" || s_case == "loader" || s_case == "loader-own" || s_case == "details";
    std::printf("%s", report.substr(0, report.find("Computer:")).c_str());
    CHECK(report.find(ended ? "ended with code C0000409" : stopped ? "the program stopped: an unhandled C++ exception: " : memory ? "What happened: " : s_case == "overflow" ? "exception C00000FD in " : "exception C0000005 in ") != std::string::npos);
    CHECK(report.find("the made-up game starts") != std::string::npos);
    CHECK(report.find("Game:          Made-up Game (GTST01 USA, recipe xgtst)") != std::string::npos);
    CHECK(report.find("4711 frames shown") != std::string::npos || ended);
    CHECK(fs::exists(reports[0] / "RecompArch.log") && !fs::exists(reports[0] / "report.part"));
    CHECK(stack.empty() == ended);
    CHECK(ended || stack.find("recomparch_crash_test.exe+") != std::string::npos);
    CHECK(memory || dump.empty() == (ended || stopped));
    CHECK(dump.empty() || dump.compare(0, 4, "MDMP") == 0);
    // its place on the stack is there, blanked
    std::string wide;
    for (const char c : kFolder) wide += c, wide += '\0';
    CHECK(dump.find(kFileName) == std::string::npos && dump.find(wide) == std::string::npos);
    if (s_case == "open") CHECK(dump.find(std::string(kFileName.size(), '~')) != std::string::npos);
    CHECK((report.find("minidump.dmp") != std::string::npos) == !dump.empty());
    if (silent) CHECK(report.find("did not answer any more") != std::string::npos);
    // (without memory the program may be able to add its part or not: both are right)
    if (!silent && !ended && !memory) CHECK(stack.find("= fn_80012340 made_up") != std::string::npos);
    // its own log has the crash as well, when the program could still write
    if (!silent && !ended && !memory) CHECK(ReadAll(reports[0] / "RecompArch.log").find(stopped ? "ending abnormally" : "=== crash") != std::string::npos);
}

int main(int argc, char** argv)
{
    if (int code = 0; CrashWatch_Main(argc, argv, code)) return code;
    if (argc == 3)
    {
        s_case = argv[1];
        return Crash(argv[2]);
    }
    const fs::path root = fs::temp_directory_path() / ("recomparch_crash_test_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(GetTickCount64()));
    for (const auto& [name, code] : { std::pair{ "open", 2 }, { "thread", 2 }, { "memory", 2 }, { "uncaught", 3 }, { "overflow", 2 }, { "loader", 2 }, { "loader-own", 2 }, { "heap", 2 },
                                      { "details", 2 }, { "closing", 2 }, { "failfast", (int)0xC0000409 }, { "unwatched", 2 }, { "clean", 0 }, { "code1", 1 } })
        if (argc < 2 || std::strcmp(argv[1], name) == 0) Look(root, name, code);
    std::error_code ec;
    fs::remove_all(root, ec);
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
