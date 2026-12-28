// SPDX-License-Identifier: GPL-3.0-or-later
// The Xbox 360 and Xbox games' libraries, and their programs as a developer option (external.h)
#include "external.h"
#include "config.h"
#include "cpu/game_dll.h"
#include "game.h"
#include "log.h"
#include "install/releases.h"
#include "platform/embed.h"
#include "platform/platform.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

namespace fs = std::filesystem;

extern bool g_audioMute;   // --mute, --hidden or RECOMP_MUTE=1 (platform/*/audio_out.cpp)

namespace
{
bool IsX360(const GameInfo& game) { return game.core && std::strcmp(game.core, "core_x360") == 0; }

void SetEnv(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}
}  // namespace

fs::path External_ProgramPath(const GameInfo& game)
{
    fs::path p = Platform_ExeDir() / fs::path(std::u8string((const char8_t*)game.program));
#ifdef _WIN32
    p += ".exe";
#endif
    return p.make_preferred();
}

fs::path External_FamilyPath(const GameInfo& game)
{
    // The player's own build (the launcher's "Build", tools/build_xbox_code.py with the build kit
    // next to this program; batch 10): in the game's folder, like a GameCube/Wii game's code,
    // games/<Name>/game_code/<game>.dll. It is the one a build makes, so it is also the one
    // messages name when neither is there.
    std::error_code ec;
    const fs::path own = GameDll_Path(game);
    if (fs::is_regular_file(own, ec)) return own;
    // A developer's build (cores/x360, cores/xbox in this program's own build, -DRECOMP_BUILD_CORES=ON):
    // <program's folder>/<program's name>/recomparch_xbox.dll (original Xbox) or
    // recomparch_x360.dll (Xbox 360): the program's name keeps one game's library apart from
    // another's (each holds its own game's code: cores/xbox/host/family.c,
    // cores/x360/host/x360_family.cpp)
    const fs::path dev = External_DevLibraryPath(game);
    return fs::is_regular_file(dev, ec) ? dev : own;
}

fs::path External_CoreDir(const GameInfo& game)
{
    // the core's runtime (ReXGlue's DLLs and SDL3 for the Xbox 360), whichever folder the game's
    // library itself is in: a release has it in its build kit's SDK, cores/x360/sdk/bin
    // (tools/stage_build_kit.py), a developer's build next to the games' programs, cores/x360
    std::error_code ec;
    const fs::path core = Platform_ExeDir() / "cores" / (IsX360(game) ? "x360" : "xbox");
    if (fs::is_directory(core / "sdk" / "bin", ec)) return (core / "sdk" / "bin").make_preferred();
    return fs::path(core).make_preferred();
}

fs::path External_IconPath(const GameInfo& game)
{
    // made by the player's build next to the library (tools/build_xbox_code.py), else the one a
    // developer's build of the program leaves next to it
    std::error_code ec;
    fs::path own = GameDll_Path(game).replace_extension(".png");
    if (fs::exists(own, ec)) return own;
    return External_ProgramPath(game).parent_path() / "icon.png";
}

fs::path External_DevLibraryPath(const GameInfo& game)
{
    // (Linux: <program's name>_family/, because the program itself, with no .exe on its name, is
    // <program's folder>/<program's name>: cores/x360/templates/CMakeLists.txt.in, cores/xbox/game.cmake)
    const fs::path program = External_ProgramPath(game);
#if defined(__linux__) && !defined(__ANDROID__)
    fs::path p = program.parent_path() / (program.stem().string() + "_family") / (IsX360(game) ? "recomparch_x360" : "recomparch_xbox");
#else
    fs::path p = program.parent_path() / program.stem() / (IsX360(game) ? "recomparch_x360" : "recomparch_xbox");
#endif
#ifdef _WIN32
    p += ".dll";
#else
    p += ".so";
#endif
    return p.make_preferred();
}

bool External_DevProgram(const GameInfo& game)
{
    if (!Game_IsExternal(&game)) return false;
    if (const char* e = std::getenv("RECOMP_DEV_OWN_PROGRAM"); e && e[0] == '1') return true;
    // (the switches batches 6 and 7 had for the pad bridge's fallback mean the same now)
    const char* old = std::getenv(IsX360(game) ? "RECOMP_X360_FAMILY" : "RECOMP_XBOX_FAMILY");
    return old && old[0] == '0';
}

fs::path External_BuiltPath(const GameInfo& game)
{
    return External_DevProgram(game) ? External_ProgramPath(game) : External_FamilyPath(game);
}

bool External_Built(const GameInfo& game)
{
    std::error_code ec;
    return Game_IsExternal(&game) && fs::is_regular_file(External_BuiltPath(game), ec);
}

bool External_Outdated(const GameInfo& game)
{
    // Only the player's own build has a stamp: the build kit's (cores/kit_stamp.txt, written by
    // the packaging: a hash of the cores' sources, the toolkits and the family interface) copied
    // next to the library as <library>.stamp when it was built. A program update that changed
    // any of them makes the library one to look at: the launcher checks it first (Build all after
    // an update; tools/build_xbox_code.py --check compares every file it was built from), and
    // renews its stamp when nothing it was built from changed. Only the others are built again.
    // A development build has no kit stamp: never outdated here.
    std::error_code ec;
    const fs::path lib = GameDll_Path(game);
    if (!Game_IsExternal(&game) || External_DevProgram(game) || !fs::is_regular_file(lib, ec)) return false;
    auto read = [](const fs::path& p) {
        std::ifstream f(p, std::ios::binary);
        std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
        return s;
    };
    const std::string kit = read(Platform_ExeDir() / "cores" / "kit_stamp.txt");
    if (kit.empty()) return false;
    fs::path stamp = lib;
    stamp += ".stamp";
    return read(stamp) != kit;
}

bool External_Imported(const GameInfo& game)
{
    std::error_code ec;
    const fs::path lib = GameDll_Path(game);
    fs::path stamp = lib;
    stamp += ".stamp";
    return Game_IsExternal(&game) && fs::is_regular_file(lib, ec) && !fs::exists(stamp, ec);
}

bool External_KitBuilds(const GameInfo& game)
{
#ifdef __ANDROID__
    // (the APK's Xbox 360 build kit, tools/package_android.sh -x; the original Xbox's comes with
    // its own Android batch: a cores/xbox check would go here)
    std::error_code ec;
    return IsX360(game) && fs::is_regular_file(Platform_ExeDir() / "cores" / "x360" / "sdk" / "native-libs.txt", ec);
#else
    (void)game;
    return true;
#endif
}

std::vector<std::string> External_Args(const GameInfo& game, const fs::path& data)
{
    std::vector<std::string> a;
    std::u8string d = fs::absolute(data).u8string();
    const std::string dataDir(d.begin(), d.end());
    if (IsX360(game))
    {
        // ReXGlue settings (its docs: reference/cvars.md): the game, and what the game itself
        // needs (recipe.json "program_settings", e.g. Free Riders'
        // gpu.xenos.allow_invalid_fetch_constants=true, as Xenia runs it). Everything else is the
        // program's own (its settings overlay, F4): a developer's program, not a player's.
        a.push_back("--title.game_root=" + dataDir);
        // (a window, not ReXGlue's default fullscreen, unless the hub's own setting says fullscreen)
        a.push_back(std::string("--ui.fullscreen=") + (g_config.fullscreen ? "true" : "false"));
        for (const char* s = game.programSettings; s && *s;)
        {
            const char* e = std::strchr(s, '\n');
            size_t n = e ? (size_t)(e - s) : std::strlen(s);
            if (n) a.push_back("--" + std::string(s, n));
            s = e ? e + 1 : s + n;
        }
        // its files next to this program's own where those aren't next to the exe (a Linux
        // AppImage: the exe's folder is read-only)
        fs::path user = Platform_UserDir(), exeDir = Platform_ExeDir();
        if (fs::weakly_canonical(user) != fs::weakly_canonical(exeDir))
        {
            std::u8string r = (user / "cores" / External_ProgramPath(game).parent_path().filename()).u8string();
            a.push_back("--app.root=" + std::string(r.begin(), r.end()));
        }
    }
    else
    {
        // core_xbox (cores/xbox/host/main.c): the game's folder
        a.push_back("--game");
        a.push_back(dataDir);
        if (g_audioMute) a.push_back("--mute");   // (the same as RECOMP_MUTE=1 there)
    }
    return a;
}

bool External_RunProgram(const GameRelease& release, const fs::path& data, bool hubChild, std::string& error)
{
    const GameInfo& game = *release.gameInfo;
    const fs::path exe = External_ProgramPath(game);
    std::error_code ec;
    if (!fs::is_regular_file(exe, ec))
    {
        error = std::string(game.title) + ": RECOMP_DEV_OWN_PROGRAM is set, but its program " + exe.string() + " is not built";
        return false;
    }
    // a muted hub makes RECOMP_MUTE=1 certain for the program too (it inherits the environment)
    if (g_audioMute) SetEnv("RECOMP_MUTE", "1");
    // the original Xbox program shows its picture only in xboxrecomp's framebuffer window
    // (src/video/fb_present.c), which opens only with RECOMP_FB_WINDOW set
    if (!IsX360(game) && !std::getenv("RECOMP_FB_WINDOW")) SetEnv("RECOMP_FB_WINDOW", "1");
    // the program draws in a window of its own: the hub is told now instead of waiting for a
    // picture in its game area that never comes (platform/embed.h)
    if (Embed_Active()) Embed_Leave();
    const std::vector<std::string> args = External_Args(game, data);
    std::string line;
    for (const std::string& s : args) line += " " + s;
    LOG_WARN("{}: developer option RECOMP_DEV_OWN_PROGRAM: starting its own program {} ({}):{} (its own window, "
             "controllers and settings; the hub's settings pages don't reach it)",
             game.title, exe.string(), release.name, line);
    const fs::path work = IsX360(game) ? exe.parent_path() : data;
#ifdef _WIN32
    if (hubChild)
    {
        // A hub child lives in the hub's job (ending the child ends what it started): it can't
        // hand over to the program and end, so it stays as the program's parent, without anything
        // of the old pad bridge: it ends with the program's exit code, and the hub's Stop closes
        // the program's windows (ended after 5 s if it doesn't close)
        PlatformChild* child = Platform_StartProgram(exe, args, work, "RECOMP_DEV_OWN_PROGRAM", "1", false, error);
        if (!child) return false;
        Platform_ParentSend("@@hub state running");
        auto closeAsked = std::chrono::steady_clock::time_point{};
        for (;;)
        {
            int code = 0;
            if (Platform_ChildDone(child, code))
            {
                LOG_INFO("{} ended (exit code {})", game.title, code);
                Platform_ExitProcess(code);
            }
            bool stop = false;
            for (const std::string& cmd : Platform_ParentLines()) stop |= cmd == "stop";
            if ((stop || Platform_ParentGone()) && closeAsked == std::chrono::steady_clock::time_point{})   // (gone: the hub crashed)
            {
                LOG_INFO("hub: stop: asking {} to close", game.title);
                Platform_ChildClose(child);
                closeAsked = std::chrono::steady_clock::now();
            }
            if (closeAsked != std::chrono::steady_clock::time_point{} &&
                std::chrono::steady_clock::now() - closeAsked > std::chrono::seconds(5))
            {
                Platform_ChildStop(child);
                closeAsked = std::chrono::steady_clock::now() + std::chrono::hours(24);   // (once)
            }
            Platform_SleepMs(50);
        }
    }
#else
    (void)hubChild;
#endif
    return Platform_ExecProgram(exe, args, work, error);
}
