// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_crash_report_test: the texts of a crash report as the program writes them (runtime/crash_report.cpp),
// with made-up installed games, in a folder of its own. The player's name for a game file, here with the
// account's name in it, is in no file of a report: the console and the ID stand there (report_names.h). A disc's
// title stays. Usage: recomparch_crash_report_test (no arguments). Exits non-zero if a check failed.
#include "crash_report.h"
#include "report_names.h"
#include "version.h"
#include "cpu/cpu.h"
#include "cpu/game_build.h"
#include "game_folder.h"
#include "install/rom_games.h"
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
void Platform_CrashState(const std::string&) {}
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

// A game folder as the hub makes one
static fs::path InstallRom(const std::string& id, const std::string& title, const std::string& folder)
{
    const fs::path data = s_userDir / "games" / folder / "game" / id;
    RomInfo rom;
    rom.id = id, rom.title = title, rom.region = "World", rom.console = RomConsole_OfId(id);
    CHECK(rom.console != nullptr);
    WriteHostFile(data / "recomparch_release.txt", Rom_MarkerText(rom));
    return data;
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

    const std::string id = "GB758D6336", title = "Quimbert Secret Hack", folder = "QuimbertSecretHack";
    const fs::path data = InstallRom(id, title, folder);
    InstallRom("NES1234ABCD", "It", "It");   // (a short title: an ordinary word in a log)
    const std::string base = s_userDir.string();
    const std::string log = "[I] hub: playing " + data.string() + "\n[I] settings: " + base + "/games/" + folder + "/config.ini\n"
                            "[I] window: " + title + " - RecompArch\n"
                            "[I] build all: installing My Other Hack from E:\\Roms\\Of Quimbert\\My Other Hack (World).GB (1 of 2)\n"
                            "[W] build all: My Other Hack: damaged\n"
                            "[I] build all: installing QuimbertsX Third Hack from E:\\Roms\\QuimbertsX_Third_Hack_(World).gb (2 of 2)\n"
                            "[W] QuimbertsX_Third_Hack: left out\n"
                            "[I] build all: installing The QuimbertsX Fourth from E:\\Roms\\QuimbertsX Fourth, The (World).nes (2 of 2)\n"
                            "[I] RecompArch: data x, disc image " + base + "/isos/QuimbertsOwnHack.iso, 30 fps\n[W] library: E:\\QuimbertsDisc [x].WBFS crashed the program\n"
                            "[I] the disc game.rvz of the game; " + base + "/x/rom.bin\n[I] QuimbertsX.bin\n"
                            "[I] It works: " + base + "\\games\\It\\saves\n[I] RecompArch.exe\n";
    WriteHostFile(s_userDir / "RecompArch.log", log);
    WriteHostFile(s_userDir / "config.ini", "[System]\ndata = " + data.string() + "\n");
    WriteHostFile(s_userDir / "games" / folder / "config.ini", "[gb]\npath = " + base + "/games/" + folder + "/x\n");
    WriteHostFile(s_userDir / "games" / folder / "game_code" / "build.log", "built " + base + "\\games\\" + folder + "\\game_code\\x.so\n");

    // ---- a session of that game, ended badly before: found at the next start
    WriteHostFile(s_userDir / "crash_reports" / "RecompArch.12.running", "started=x\ngame=" + title + "\ndata=" + data.string() + "\nlog=" + (s_userDir / "RecompArch.log").string() + "\n");
    CrashReport_SessionStart(s_userDir);
    fs::path unclean;
    for (auto& e : fs::directory_iterator(s_userDir / "crash_reports"))
        if (e.is_directory()) unclean = e.path();
    CHECK(!unclean.empty());
    std::string report, all = TakeReport(unclean, report);
    CHECK(HasText(report, id) && !HasText(all, who) && !HasText(all, "Secret") && !HasText(all, "Other Hack"));

    // ---- a report while it plays, by its name alone and with all there is about it
    GameInfo info{};
    info.title = title.c_str(), info.id = "gb758d6336", info.folder = folder.c_str(), info.console = "gb", info.core = "core_gb";
    GameRelease release{};
    release.gameId = id.c_str(), release.name = "World", release.gameInfo = &info;
    for (const bool whole : { false, true })
    {
        if (whole) CrashReport_SetGame(release, data.string());
        else CrashReport_SetGameName(release);
        const fs::path dir = CrashReport_Write("report", "the player's report about " + title);
        CHECK(!dir.empty());
        all = TakeReport(dir, report);
        CHECK(report.find("Game:          Game Boy game (GB758D6336)\n") != std::string::npos);
        CHECK(report.find("the player's report about GB758D6336\n") != std::string::npos);
        CHECK(all.find("games/GB758D6336/config.ini") != std::string::npos);
        CHECK(all.find("window: GB758D6336 - RecompArch") != std::string::npos);
        CHECK(all.find("installing <file> from ") != std::string::npos && all.find("<file>.GB (1 of 2)") != std::string::npos);
        CHECK(all.find("build all: <file>: damaged") != std::string::npos);
        CHECK(all.find("installing <file> from E:\\Roms\\<file>.gb (2 of 2)") != std::string::npos && all.find("installing <file> from E:\\Roms\\<file>.nes") != std::string::npos);
        CHECK(all.find("/isos/<file>.iso, 30 fps") != std::string::npos && all.find("library: E:\\<file>.WBFS crashed") != std::string::npos);
        CHECK(all.find("of the game; ") != std::string::npos && all.find("/x/rom.bin\n") != std::string::npos);
        CHECK(all.find("It works: ") != std::string::npos && all.find("\\games\\NES1234ABCD\\saves") != std::string::npos);
        CHECK(all.find("[I] RecompArch.exe") != std::string::npos);
        for (const std::string& name : { who, std::string("Secret"), std::string("Other Hack"), std::string("Third"), std::string("Fourth"), std::string("OwnHack"), std::string("Disc [x]") })
            if (HasText(all, name)) std::printf("still there: %s\n%s\n", name.c_str(), all.c_str()), CHECK(!"a name is in the report");
        CHECK(whole == (all.find("built ") != std::string::npos));
    }

    // ---- a disc's game keeps its title; the player's name in one (a home-made disc) goes
    info.title = "Super Something", info.id = "xgtst", info.console = "gc", info.folder = "SuperSomething";
    release.gameId = "GTST01", release.name = "USA";
    CrashReport_SetGameName(release);
    all = TakeReport(CrashReport_Write("fatal", "x"), report);
    CHECK(report.find("Game:          Super Something (GTST01 USA, recipe xgtst)\n") != std::string::npos);
    info.title = "Quimbert World";
    CrashReport_SetGameName(release);
    all = TakeReport(CrashReport_Write("fatal", "x"), report);
    CHECK(report.find("Game:          <user> World (GTST01 USA, recipe xgtst)\n") != std::string::npos);

    // a crash while a disc image was read names it as what happened (ui/library.cpp)
    all = TakeReport(CrashReport_Write("fatal", "reading " + base + "/isos/QuimbertsOwnHack.rvz crashed the program"), report);
    CHECK(report.find("/isos/<file>.rvz crashed the program\n") != std::string::npos && !HasText(all, "OwnHack"));
    // a game called by a word every log has: the word stays, the folder goes
    const std::vector<ReportRom> game = { { "NES00000001", "Game", "Game" } };
    CHECK(ReportNames_Hide("the Game: x/games/Game/saves", game) == "the Game: x/games/NES00000001/saves");

    CrashReport_SessionEnd();
    std::error_code ec;
    fs::remove_all(root, ec);
    return TestSummary();
}
