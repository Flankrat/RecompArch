// SPDX-License-Identifier: GPL-3.0-or-later
// The launcher's "Build the game's code" (game_build.h).
#include "game_build.h"
#include "game_dll.h"
#include "rom_build.h"
#include "app_info.h"
#include "../game_folder.h"
#include "../install/releases.h"
#include "../install/rom_games.h"
#include "../install/xex_plain.h"
#include "../log.h"
#include "../platform/platform.h"
#ifdef __ANDROID__
#include "../platform/android/android.h"
#endif

#include <nlohmann/json.hpp>

#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <sstream>
#include <vector>

namespace fs = std::filesystem;

namespace
{
// the running build
PlatformChild* s_child = nullptr;
fs::path s_progress, s_status;
bool s_canceled = false;
GameBuildState s_state;
uint64_t s_nextRead = 0;

std::string Utf8(const fs::path& p)
{
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

// Where the scripts and the Python to run them are: the kit next to the program (what's
// published), else the source folder the program was built from (a development build).
bool FindKit(fs::path& root, fs::path& python, std::vector<std::string>& pyArgs)
{
    std::error_code ec;
    fs::path exeDir = Platform_ExeDir();
#ifdef __ANDROID__
    // the app: the scripts in its folder (unpacked from its assets), Python in its native
    // library folder (programs can only run from there; android.h Android_NativeDir)
    pyArgs.clear();
    root = exeDir;
    python = Android_NativeDir() / "libpython_exe.so";
    return fs::exists(python, ec) && fs::exists(exeDir / "tools" / "build_game_code.py", ec);
#endif
#ifdef _WIN32
    fs::path kitPython = exeDir / "python" / "python.exe";
#else
    fs::path kitPython = exeDir / "python" / "bin" / "python3";
#endif
    pyArgs.clear();
    if (fs::exists(kitPython, ec) && fs::exists(exeDir / "tools" / "build_game_code.py", ec))
    {
        root = exeDir;
        python = kitPython;
        return true;
    }
    root = fs::path(std::u8string((const char8_t*)AppInfo::kSourceDir)).make_preferred();
    if (!fs::exists(root / "tools" / "build_game_code.py", ec)) return false;
#ifdef _WIN32
    python = Platform_FindProgram("py");   // the Python launcher: py -3
    if (!python.empty()) pyArgs.push_back("-3");
    else python = Platform_FindProgram("python");
#else
    python = Platform_FindProgram("python3");
#endif
    return !python.empty();
}

// The hub: where a game's build keeps its own files (out/, generated/, objs/), inside the
// game's folder (tools/build_game_code.py --work)
fs::path WorkDir(const GameInfo& game) { return GameFolder_Of(game) / "build"; }

// The folders a build keeps for a quick rebuild, in the build kit's layout next to the
// program: the compiled objects, generated/<game>/ and out/<release id>/ of each of its
// releases. None for a development build (those are the source folder's, not ours to remove).
std::vector<fs::path> CacheDirs(const GameInfo& game)
{
    fs::path root, python;
    std::vector<std::string> pyArgs;
    std::error_code ec;
    if (!FindKit(root, python, pyArgs) || !fs::equivalent(root, Platform_ExeDir(), ec)) return {};
    fs::path objs = GameDll_Path(game);
    objs += ".objs";   // tools/build_game_dll.py's default
    std::vector<fs::path> dirs = { objs, root / "generated" / game.id };
    for (size_t i = 0, n = Release_Count(); i < n; i++)
        if (Release_At(i)->gameInfo == &game) dirs.push_back(root / "out" / Release_At(i)->gameId);
    // the hub keeps them in the game's own folder (WorkDir); the places above are where builds
    // before that left them, cleared too
    if (GameFolder_PerGame()) dirs.push_back(WorkDir(game));
    return dirs;
}

std::string ReadAll(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return f ? std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()) : std::string();
}

// "<step> <steps> <done> <total> <text>" (tools/build_game_code.py)
void ReadProgress()
{
    std::string line = ReadAll(s_progress);
    if (line.empty()) return;   // not written yet, or being replaced
    std::istringstream in(line);
    int step = 0, steps = 0;
    uint32_t done = 0, total = 0;
    if (!(in >> step >> steps >> done >> total)) return;
    std::string text;
    std::getline(in >> std::ws, text);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    s_state.step = step;
    s_state.steps = steps;
    s_state.done = done;
    s_state.total = total;
    s_state.text = text;
}
}   // namespace

fs::path GameBuild_Log(const GameInfo& game)
{
    return GameDll_Path(game).parent_path() / (std::string(game.id) + "-build.log");
}

bool GameBuild_Available(std::string& why)
{
    fs::path root, python;
    std::vector<std::string> pyArgs;
    if (FindKit(root, python, pyArgs)) return true;
    why = "the tools that build it aren't next to this program (python/ and tools/ are missing)";
    return false;
}

bool GameBuild_Start(const GameInfo& game, std::string& error, const std::vector<fs::path>& mods, GameBuildMode mode)
{
    if (s_child)
    {
        error = "it is already being built";
        return false;
    }
    fs::path root, python;
    std::vector<std::string> args;
    if (!FindKit(root, python, args))
    {
        GameBuild_Available(error);
        return false;
    }
    // (an Xbox 360 game an older version installed: its program is stored decrypted first)
    for (size_t i = 0, n = Release_Count(); i < n; i++)
        if (const GameRelease* r = Release_At(i); r->gameInfo == &game && Game_IsExternal(&game) &&
                                                  !Xex_PrepareInstall(GameFolder_Of(game) / "game" / r->gameId, error))
            return false;
    // (with code mods: the library of that set of them, game_dll.h, so the plain game's and
    // other sets' builds stay)
    fs::path out = GameDll_Path(game, mods), dir = out.parent_path(), log = GameBuild_Log(game);
    std::error_code ec;
    fs::create_directories(dir, ec);
    s_progress = dir / (std::string(game.id) + "-build.progress");
    s_status = dir / (std::string(game.id) + "-build.status");
    fs::remove(s_progress, ec);
    fs::remove(s_status, ec);
    fs::remove(log, ec);   // this build's output only
    const bool rom = RomConsole_Of(&game) != nullptr;
    if (rom)
    {
        // a small console's game: from its one file, in seconds, so there is nothing to check first
        mode = GameBuildMode::Build;
        fs::path install;
        for (size_t i = 0, n = Release_Count(); i < n; i++)
            if (Release_At(i)->gameInfo == &game) install = GameFolder_Of(game) / "game" / Release_At(i)->gameId;
        args.push_back(Utf8(root / "tools" / "build_rom_code.py"));
        for (const std::string& s : RomBuild_Args(game, install, out, WorkDir(game))) args.push_back(s);
        args.insert(args.end(), { "--progress", Utf8(s_progress), "--status", Utf8(s_status) });
    }
    else
        args.insert(args.end(), { Utf8(root / "tools" / "build_game_code.py"), "--game", game.id, "--out", Utf8(out),
                                  "--progress", Utf8(s_progress), "--status", Utf8(s_status) });
    for (const fs::path& m : mods) args.insert(args.end(), { "--mod", Utf8(m) });
    if (mode == GameBuildMode::Check) args.push_back("--check");
    else if (mode == GameBuildMode::IfChanged) args.push_back("--if-changed");
    // the game's "Fully native (experimental)" setting, set for it or globally (the build
    // script only sees the game's own config.ini, which holds just what differs for it): the
    // build stops if code is left out, and marks the library built fully native
    // (<library>.native, which Build all looks for: build_queue.cpp). A Check only compares.
    if (!rom && mode != GameBuildMode::Check && GameFolder_SettingsOf(game).fullyNative) args.push_back("--native");
    // the hub: the build's own files go into the game's folder, games/<game>/build/
    if (!rom && GameFolder_PerGame()) args.insert(args.end(), { "--work", Utf8(WorkDir(game)) });
    // an experimental game: its recipe is made first, from its installed disc, into
    // games/<game>/recipe/ (tools/new_game.py --local; kept, so a rebuild reuses it)
    if (game.experimental && !rom)
    {
        for (size_t i = 0, n = Release_Count(); i < n; i++)
            if (Release_At(i)->gameInfo == &game)
                args.insert(args.end(), { "--new-game", Utf8(GameFolder_Of(game) / "game" / Release_At(i)->gameId) });
        // its first build also tries the game for a few seconds with this program (the probe),
        // to find the code it loads while running, and builds again with it
#ifdef _WIN32
        fs::path self = Platform_ExeDir() / (std::string(AppInfo::kName) + ".exe");
#else
        fs::path self = Platform_ExePath();   // (not ExeDir: in a macOS app bundle that is another folder)
#endif
#ifndef __ANDROID__   // (the app has no program to try it with: no probe there)
        args.insert(args.end(), { "--probe-exe", Utf8(self) });
#else
        (void)self;
#endif
    }
    // (it compiles on every processor thread: behind the hub and whatever else runs on the PC. The
    // pieces a playing game waits for, hot_code.cpp, start as usual)
    s_child = Platform_StartChild(python, args, root, log, error, ChildPriority::Low);
    if (!s_child) return false;
    LOG_INFO("game code: {} {} with {} code mod(s), with {} (log {})",
             mode == GameBuildMode::Check ? "checking" : mode == GameBuildMode::IfChanged ? "checking, then building if changed,"
                                                                                           : "building",
             game.id, mods.size(), python.string(), log.string());
    s_canceled = false;
    s_state = GameBuildState{};
    s_state.mode = mode;
    s_state.running = true;
    s_state.step = 1;
    s_state.text = "Starting";
    return true;
}

bool GameBuild_HotCommand(const GameInfo& game, const std::string& releaseId, uint32_t addr, const std::string& module,
                          const fs::path& piece, fs::path& python, std::vector<std::string>& args, fs::path& root,
                          const fs::path& image, uint32_t imageBase)
{
    if (!FindKit(root, python, args)) return false;
    args.insert(args.end(), { Utf8(root / "tools" / "hot_entry.py"), "--game", game.id, "--release", releaseId,
                              "--addr", std::format("{:08X}", addr), "--out", Utf8(piece) });
    if (!module.empty()) args.insert(args.end(), { "--module", module });
    if (!image.empty()) args.insert(args.end(), { "--image", Utf8(image), "--image-base", std::format("{:08X}", imageBase) });
    if (GameFolder_PerGame()) args.insert(args.end(), { "--work", Utf8(WorkDir(game)) });
    return true;
}

fs::path GameBuild_HotDir(const GameInfo& game)
{
    return (GameFolder_PerGame() ? WorkDir(game) : Platform_UserDir()) / "hot";
}

bool GameBuild_StartLayout(const GameInfo& game, std::string& error)
{
    if (s_child)
    {
        error = "the game's code is being built";
        return false;
    }
    fs::path root, python;
    std::vector<std::string> args;
    if (!FindKit(root, python, args))
    {
        GameBuild_Available(error);
        return false;
    }
    // the progress and status like a build's; its own log (the last build's stays)
    fs::path out = GameDll_Path(game), dir = out.parent_path();
    fs::path log = dir / (std::string(game.id) + "-layout.log");
    std::error_code ec;
    fs::create_directories(dir, ec);
    s_progress = dir / (std::string(game.id) + "-build.progress");
    s_status = dir / (std::string(game.id) + "-build.status");
    fs::remove(s_progress, ec);
    fs::remove(s_status, ec);
    args.insert(args.end(), { Utf8(root / "tools" / "build_game_code.py"), "--game", game.id, "--out", Utf8(out),
                              "--layout-only", "--progress", Utf8(s_progress), "--status", Utf8(s_status) });
    if (GameFolder_PerGame()) args.insert(args.end(), { "--work", Utf8(WorkDir(game)) });
    s_child = Platform_StartChild(python, args, root, log, error);
    if (!s_child) return false;
    LOG_INFO("game code: noting the layout of {}'s installed disc (log {})", game.id, log.string());
    s_canceled = false;
    s_state = GameBuildState{};
    s_state.kind = GameBuildState::Kind::Layout;
    s_state.running = true;
    s_state.step = 1;
    s_state.steps = 1;
    s_state.text = "Noting the details of this version of the game";
    return true;
}

bool GameBuild_SetUpMod(const ModRelease& mod, const fs::path& baseDir, const fs::path& flatGameDir,
                        const fs::path& zip, std::string& error)
{
    if (s_child)
    {
        error = "the game's code is being built";
        return false;
    }
    fs::path root, python;
    std::vector<std::string> args;
    if (!FindKit(root, python, args))
    {
        GameBuild_Available(error);
        return false;
    }
    // its folder next to the base release's (games/<game>/game/<ID>/ in the hub), and the
    // script's progress, status and log next to the game's code like a build's
    fs::path dest = GameFolder_InstallDir(mod.gameId, flatGameDir);
    fs::path dir = GameDll_Path(*mod.gameInfo).parent_path();
    fs::path log = dir / (std::string(mod.gameId) + "-setup.log");
    std::error_code ec;
    fs::create_directories(dir, ec);
    s_progress = dir / (std::string(mod.gameId) + "-setup.progress");
    s_status = dir / (std::string(mod.gameId) + "-setup.status");
    fs::remove(s_progress, ec);
    fs::remove(s_status, ec);
    args.insert(args.end(), { Utf8(root / "tools" / "mod_release.py"), mod.gameId, Utf8(zip), "--game", mod.gameInfo->id,
                              "--base", Utf8(baseDir), "--into", Utf8(dest.parent_path()), "--progress",
                              Utf8(s_progress), "--status", Utf8(s_status) });
    s_child = Platform_StartChild(python, args, root, log, error);
    if (!s_child) return false;
    LOG_INFO("mod release: setting up {} from {} (log {})", mod.gameId, zip.string(), log.string());
    s_canceled = false;
    s_state = GameBuildState{};
    s_state.kind = GameBuildState::Kind::ModSetup;
    s_state.installed = dest;
    s_state.running = true;
    s_state.step = 1;
    s_state.steps = 1;
    s_state.text = std::string("Setting up ") + mod.name;
    return true;
}

GameBuildState GameBuild_Poll()
{
    GameBuildState st = s_state;
    s_state.finished = false;   // "finished" is reported once
    if (!s_child) return st;
    uint64_t now = Platform_TickMs();
    if (now >= s_nextRead)   // a few times a second is plenty
    {
        s_nextRead = now + 200;
        ReadProgress();
    }
    int code = 0;
    if (!Platform_ChildDone(s_child, code)) return s_state;
    s_child = nullptr;
    // "ok <message>" / "failed <message>", written last by the script
    std::string status = ReadAll(s_status);
    while (!status.empty() && (status.back() == '\n' || status.back() == '\r')) status.pop_back();
    s_state.running = false;
    s_state.finished = true;
    s_state.ok = code == 0 && status.rfind("ok ", 0) == 0;
    if (s_canceled) s_state.message = "Canceled.";
    else if (status.find(' ') != std::string::npos) s_state.message = status.substr(status.find(' ') + 1);
    else s_state.message = "the build stopped (exit code " + std::to_string(code) + "; see the log)";
    // a check's outcome: "ok unchanged <message>" or "ok changed <files> <message>"
    // (tools/build_game_code.py --check / --if-changed; --if-changed builds a changed game and
    // says so the usual way)
    if (s_state.ok && s_state.mode != GameBuildMode::Build)
    {
        if (s_state.message.rfind("unchanged ", 0) == 0)
        {
            s_state.unchanged = true;
            s_state.message = s_state.message.substr(10);
        }
        else if (s_state.message.rfind("changed ", 0) == 0)
        {
            std::string rest = s_state.message.substr(8);
            size_t sp = rest.find(' ');
            s_state.changedFiles = std::atoi(rest.substr(0, sp).c_str());
            s_state.message = sp == std::string::npos ? std::string() : rest.substr(sp + 1);
        }
    }
    LOG_INFO("{} {} ({})",
             s_state.kind == GameBuildState::Kind::ModSetup ? "mod release: setup"
             : s_state.kind == GameBuildState::Kind::Layout ? "game code: layout"
             : s_state.mode == GameBuildMode::Check         ? "game code: check"
                                                            : "game code: build",
             s_state.ok ? "done" : "failed", s_state.message);
    st = s_state;
    s_state.finished = false;
    return st;
}

GameBuildState GameBuild_Peek()
{
    return s_state;
}

uint64_t GameBuild_CacheSize(const GameInfo& game)
{
    uint64_t total = 0;
    std::error_code ec;
    for (const fs::path& d : CacheDirs(game))
        for (auto it = fs::recursive_directory_iterator(d, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec))
            if (it->is_regular_file(ec)) total += it->file_size(ec);
    return total;
}

bool GameBuild_ClearCache(const GameInfo& game, std::string& error)
{
    if (s_child)
    {
        error = "the game's code is being built";
        return false;
    }
    for (const fs::path& d : CacheDirs(game))
    {
        std::error_code ec;
        fs::remove_all(d, ec);
        if (ec)
        {
            error = std::format("cannot remove {} ({})", d.string(), ec.message());
            return false;
        }
    }
    LOG_INFO("game code: removed the build files of {}", game.id);
    return true;
}

void GameBuild_Cancel()
{
    if (!s_child) return;
    s_canceled = true;
    Platform_ChildStop(s_child);
}

// tools/sdk_find.py's VERSION: raised there when the SDK search finds more or finds it differently
// (5: WPADControlLed, Angry Birds Trilogy's Wii Remote stopped at profile creation; 6:
// WPADGetStatus from KPAD's read, Super Mario Galaxy 2's title ignored the remote; 7: no guessed
// PADInit, LEGO Indiana Jones 2's IPC allocator had the name; 8: code shapes for
// VIGetRetraceCount and PADControlMotor, Star Wars Rogue Squadron II froze at mission start
// with a VI register reader under the frame-count hook). Keep the two
// equal: tools/build_game_code.py remakes an experimental recipe older than sdk_find.VERSION.
// (9: OSFatal by its shape: Xenoblade Chronicles got a Shift-JIS font converter by position)
// (10: SDK masters per SDK build from hub games; a same-build position decides: the old
// GameCube games' PADReset, PADInit/PADRead of Collector's Edition's programs)
static constexpr int kSdkFinderVersion = 10;

bool GameBuild_RecipeOutdated(const GameInfo& game)
{
    if (!game.experimental) return false;   // (a built-in game's recipe ships with the program)
    std::ifstream in(GameFolder_Of(game) / "recipe" / "recipe.json");
    if (!in) return false;   // not built yet: the build makes it
    nlohmann::json j = nlohmann::json::parse(in, nullptr, false, true);
    if (!j.is_object()) return false;
    // (a recipe from before the field was written: 1, as build_game_code.py reads it)
    const int made = j.value("finder_version", 1);
    return made < kSdkFinderVersion;
}
