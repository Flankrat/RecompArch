// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_crash_report_test: the texts of a crash report as the program writes them (runtime/crash_report.cpp),
// with made-up installed games, in a folder of its own. The game is named by its title, its console and its ID,
// without a path. The account's name is in no file of a report, also when it stands inside a game's title.
// Usage: recomparch_crash_report_test (no arguments). Exits non-zero if a check failed.
#include "crash_report.h"
#include "version.h"
#include "cpu/cpu.h"
#include "cpu/game_build.h"
#include "game_folder.h"
#include "kernel/crash.h"
#include "kernel/memory.h"
#include "kernel/threads.h"
#include "platform/modules.h"
#include "platform/platform.h"

#include "../test_harness/test_harness.h"

#include <cctype>
#include <chrono>
#include <cstdlib>

namespace fs = std::filesystem;

// ---------------------------------------------------------------- what crash_report.cpp uses of the program
extern const char g_version[] = "v0.0.0-test";
static fs::path s_userDir;
fs::path Platform_UserDir() { return s_userDir; }
uint32_t g_framesPresented = 0;
GuestThread* g_curThread = nullptr;
uint8_t* g_base = nullptr;
std::string Cpu_GuestFunctionLabel(uint32_t) { return {}; }
uintptr_t Crash_FirstHostFunction() { return 0; }
uintptr_t Crash_LastHostFunction() { return 0; }
std::string Crash_GuestLabelForHost(uintptr_t) { return {}; }
std::string Platform_HostSummary() { return "  system:    made up\n"; }
uint32_t Platform_ProcessId() { return 4711; }
bool Platform_ProcessAlive(uint32_t) { return false; }
bool Platform_WriteMiniDump(const fs::path&, void*) { return false; }
bool Platform_ModuleOf(uintptr_t, PlatformModule&) { return false; }
uint64_t Platform_TickMs() { return 0; }
fs::path GameBuild_Log(const GameInfo& game) { return s_userDir / "games" / game.folder / "game_code" / "build.log"; }
bool GameFolder_PerGame() { return true; }
fs::path GameFolder_Of(const GameInfo& game) { return s_userDir / "games" / game.folder; }
fs::path GameFolder_ConsoleSettings(const char*) { return {}; }

static void SetEnv(const char* name, const std::string& value)
{
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

static bool HasText(const std::string& text, std::string part)   // in any letter case
{
    const auto lower = [](std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; };
    return lower(text).find(lower(part)) != std::string::npos;
}

// Every text of the one report made since the last call; its folder is removed
static std::string TakeReport(const fs::path& dir, std::string& report)
{
    std::string all;
    report = ReadHostFile(dir / "report.txt");
    for (auto& e : fs::recursive_directory_iterator(dir))
        if (e.is_regular_file()) all += ReadHostFile(e.path()) + "\n";
    fs::remove_all(dir);
    return all;
}

int main()
{
    const fs::path root = FreshTestRoot("crash_report_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const std::string who = "Quimbert";
    const fs::path home = root / who;
    s_userDir = home / "RecompArch";
    for (const char* var : { "USERPROFILE", "HOME" }) SetEnv(var, home.string());
    for (const char* var : { "USERNAME", "USER", "LOGNAME" }) SetEnv(var, who);
    SetEnv("COMPUTERNAME", "QUIMPC01");

    // two cartridge games, called what their files are called: one with the account's name in it
    struct Rom { std::string id, title, folder, line, shown; };
    const Rom roms[] = { { "GB758D6336", "My Secret Hack", "MySecretHack", "My Secret Hack, Game Boy (GB758D6336 World)", "My Secret Hack" },
                         { "GB12345678", "Quimbert Secret Hack", "QuimbertSecretHack", "<user> Secret Hack, Game Boy (GB12345678 World)", "<user> Secret Hack" } };
    // (a third, whose title has no spaces, is below: there the log may keep the name inside the word)
    const std::string base = s_userDir.string();
    for (const Rom& rom : roms)
    {
        const std::string data = (s_userDir / "games" / rom.folder / "game" / rom.id).string();
        WriteHostFile(s_userDir / "RecompArch.log", "[I] hub: playing " + data + "\n[I] settings: " + base + "/games/" + rom.folder + "/config.ini\n"
                                                    "[I] window: " + rom.title + " - RecompArch\n[I] build all: " + rom.title + ": built\n");
        WriteHostFile(s_userDir / "config.ini", "[System]\ndata = " + data + "\n[Input]\ndsu_enabled = true\ndsu_servers = nas.lan:26760;192.168.7.31:26760\n"
                                                  "Camera_Device = Somebody's phone\r\ncamera_mirror = true\n");
        WriteHostFile(s_userDir / "games" / rom.folder / "config.ini", "[gb]\npath = " + base + "/games/" + rom.folder + "/x\n");

        // ---- its session ended badly: found at the next start
        WriteHostFile(s_userDir / "crash_reports" / "RecompArch.12.running",
                      "started=x\ngame=" + rom.title + "\ndata=" + data + "\nlog=" + (s_userDir / "RecompArch.log").string() + "\n");
        CrashReport_SessionStart(s_userDir);
        fs::path unclean;
        for (auto& e : fs::directory_iterator(s_userDir / "crash_reports"))
            if (e.is_directory()) unclean = e.path();
        CHECK(!unclean.empty());
        std::string report, all = TakeReport(unclean, report);
        CHECK(report.find("game=" + rom.shown + "\n") != std::string::npos && !HasText(all, who));

        // ---- a report while it plays, by its name alone and with all there is about it
        GameInfo info{};
        const std::string recipe = rom.id == "GB758D6336" ? "gb758d6336" : "gb12345678";
        info.title = rom.title.c_str(), info.id = recipe.c_str(), info.folder = rom.folder.c_str(), info.console = "gb", info.core = "core_gb";
        GameRelease release{};
        release.gameId = rom.id.c_str(), release.name = "World", release.gameInfo = &info;
        for (const bool whole : { false, true })
        {
            if (!whole && rom.id != roms[0].id) continue;   // (the program writes five reports at most: a crash loop's limit)
            if (whole) CrashReport_SetGame(release, data);
            else CrashReport_SetGameName(release);
            const fs::path dir = CrashReport_Write("report", "the player's report about " + rom.title);
            CHECK(!dir.empty());
            all = TakeReport(dir, report);
            CHECK(report.find("Game:          " + rom.line + "\n") != std::string::npos);
            CHECK(report.find("the player's report about " + rom.shown + "\n") != std::string::npos);
            CHECK(all.find("window: " + rom.shown + " - RecompArch") != std::string::npos && all.find("build all: " + rom.shown + ": built") != std::string::npos);
            // (the settings are there, but for his camera's name and the addresses in his network)
            CHECK(all.find("dsu_servers = <set>\nCamera_Device = <set>\ncamera_mirror = true\n") != std::string::npos);
            CHECK(all.find("192.168.7") == std::string::npos && all.find("nas.lan") == std::string::npos && all.find("phone") == std::string::npos);
            CHECK(all.find("SecretHack/config.ini") != std::string::npos);   // (its folder: only the account's name goes)
            if (whole) CHECK(all.find("[gb]\npath = ") != std::string::npos);   // (its own settings are there as well)
            if (HasText(all, who)) std::printf("the account's name is still there:\n%s\n", all.c_str()), CHECK(!"the account's name is in the report");
        }
        CrashReport_SessionEnd();
    }

    // ---- a title without spaces: the line that names the game
    GameInfo info{};
    info.title = "QuimbertSecretHack", info.id = "gb87654321", info.console = "gb", info.folder = "QuimbertSecretHack";
    GameRelease release{};
    release.gameId = "GB87654321", release.name = "World", release.gameInfo = &info;
    std::string report;
    CrashReport_SetGameName(release);
    TakeReport(CrashReport_Write("fatal", "x"), report);
    CHECK(report.find("Game:          <user>SecretHack, Game Boy (GB87654321 World)\n") != std::string::npos);

    // ---- a disc's game
    info.title = "Super Something", info.id = "xgtst", info.console = "gc", info.folder = "SuperSomething";
    release.gameId = "GTST01", release.name = "USA";
    CrashReport_SetGameName(release);
    // (the log of a long session, in which the game printed something in every picture: its start and its end, at line ends)
    std::string log = "[I] the first line\n";
    for (int i = 0; i < 400'000; i++) log += "[I] [game report] line " + std::to_string(i) + " of " + (home / "x").string() + "\n";
    WriteHostFile(s_userDir / "RecompArch.log", log + "[E] the last line\n");
    const std::string all = TakeReport(CrashReport_Write("fatal", "x"), report);
    CHECK(log.size() > 20'000'000 && all.size() > 2'000'000 && all.size() < 10'000'000);
    CHECK(all.find("[I] the first line\n") != std::string::npos && all.find("\n[E] the last line\n") != std::string::npos);
    CHECK(report.find("[E] the last line\n") != std::string::npos);
    const size_t cut = all.find("\n[...] ");
    CHECK(cut != std::string::npos && all.compare(cut - 2, 2, "/x") == 0 && all.find(" MB of this log are left out here\n[I] [game report] line ") != std::string::npos);
    CHECK(!HasText(all, who));
    CHECK(report.find("Game:          Super Something, GameCube (GTST01 USA, recipe xgtst)\n") != std::string::npos);

    std::error_code ec;
    fs::remove_all(root, ec);
    return TestSummary();
}
