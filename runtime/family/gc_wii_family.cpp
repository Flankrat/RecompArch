// SPDX-License-Identifier: GPL-3.0-or-later
// GameCube / Wii as a console family (gc_wii_family.h). The game thread and the steps that
// prepare it are main.cpp's former code, moved here unchanged (batch 4, Dec 2026); only the
// way they are reached changed: open() and start() of the family table at the end.
#include "family/gc_wii_family.h"
#include "config.h"
#include "crash_report.h"
#include "family/family_core.h"
#include "game_folder.h"
#include "log.h"
#include "region.h"
#include "save_import.h"
#include "achievements/achievements.h"
#include "cpu/cpu.h"
#include "gecko/gecko.h"
#include "gx/video.h"
#include "hw/hw.h"
#include "ios/disc.h"
#include "ios/ios.h"
#include "ios/usb/figures.h"
#include "kernel/boot.h"
#include "kernel/memory.h"
#include "kernel/scheduler.h"
#include "kernel/threads.h"
#include "mods/mods.h"
#include "platform/platform.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;

// ---- defined elsewhere in the runtime (no header of their own here)
void NAND_InitSystemFiles();
void Renderer_Init();
void AudioOut_Init();
void Crash_Init();
void Crash_StartWatchdog();
void Crash_SetWatch(uint32_t addr);
void Crash_StartProfiler(int startSec, int durationSec);
void SettingsUI_SetRelease(const std::string& gameId, const std::string& dataDir);
extern bool g_audioMute;
extern bool g_gpuThread;
extern bool g_dspLleWanted;
extern std::atomic<bool> g_pauseRequested;   // cpu/cpu.cpp: the game thread waits while it is set

namespace
{
// Everything the game thread receives. It is a struct because Platform_RunGame
// only accepts a plain function pointer.
struct GameStart
{
    std::string dataDir;
    std::string isoPath;
    std::string nandDir;
    uint32_t crashWatchAddress = 0;     // 0: no watch
    int profileStart = -1;      // below 0: no profiler
    int profileDuration = 0;
    bool testCrash = false;
    int testCrashAfter = 0;     // seconds; 0: off
    // for the RECOMP_START_STATE test aid
    std::string gameId;
    std::string logPath;
};
GameStart s_start;

// a real access violation, so the crash handler runs exactly as it would for a real crash
void CrashOnPurpose()
{
    *(volatile int*)(uintptr_t)8 = 0;
}

// Test aid (only with RECOMP_START_STATE=<file>): writes what main() decided from the command
// line and the environment to <file>, seven key=value lines, then ends the run. watchSet/watched:
// whether Crash_SetWatch was called, and with which address.
void WriteStartState(const char* file, bool watchSet, uint32_t watched)
{
    std::string text;
    text += std::format("game={}\n", s_start.gameId);
    text += std::format("log={}\n", s_start.logPath);
    text += std::format("mute={}\n", g_audioMute ? 1 : 0);
    text += std::format("frame_rate={}\n", (uint32_t)g_cfgFrameRate);
    text += watchSet ? std::format("watch={:08x}\n", watched) : std::string("watch=none\n");
    text += std::format("dsp_lle={}\n", g_dspLleWanted ? 1 : 0);
    text += std::format("efb_clear_byte={}\n", g_videoConfig.efbClearByte);
    std::ofstream out(fs::path(file), std::ios::binary | std::ios::trunc);
    if (out) out.write(text.data(), (std::streamsize)text.size());
    if (out) out.close();
    const bool ok = out.good();
    if (!ok) LOG_WARN("start state test aid: could not write {}", file);
    CrashReport_SessionEnd();   // a deliberate end, not a crash: the next start must not report it
    Platform_ExitProcess(ok ? 0 : 1);
}

// Thread body of a game
void GameThread()
{
    if (!Memory_Init()) FATAL("Could not reserve the console's memory");
    Crash_Init();

    // saves the player imported before this game was installed
    if (!s_start.nandDir.empty())
    {
        std::string discId;
        bool wii = false;
        if (SaveImport_DiscId(s_start.dataDir, discId, wii)) 
            SaveImport_TakeWaiting(discId, s_start.nandDir, wii ? Wii_TitlesFolder(s_start.dataDir, discId) : kWiiDiscTitles);
    }

    Cpu_Init();
    Sched_Init();
    Threads_Init();
    HW_Init();
    Renderer_Init();
    AudioOut_Init();
    if (g_gpuThread) GX_StartThread();

    if (!Disc_Open(s_start.dataDir, s_start.isoPath, Mods_Loaded()))
        FATAL("Could not open the game data in {}", s_start.dataDir);

    std::error_code ec;
    fs::create_directories(s_start.nandDir, ec);
    IOS_Init(s_start.nandDir);
    NAND_InitSystemFiles();

    const uint32_t entry = Boot_Setup(s_start.dataDir);
    if (entry) Achievements_StartGame(Region_Selected() ? Region_Current().gameId : "", s_start.dataDir);
    bool watchSet = false;
    uint32_t watched = 0;
    if (s_start.crashWatchAddress)
    {
        watched = s_start.crashWatchAddress;
        Crash_SetWatch(watched);
        watchSet = true;
    }
    if (!entry) FATAL("The game could not be booted from {}", s_start.dataDir);

    // test aid: report the start-up state and stop here (see WriteStartState)
    if (const char* stateFile = std::getenv("RECOMP_START_STATE"); stateFile && *stateFile)
        WriteStartState(stateFile, watchSet, watched);

    Crash_StartWatchdog();
    if (s_start.profileStart >= 0) Crash_StartProfiler(s_start.profileStart, s_start.profileDuration);

    if (s_start.testCrash)
    {
        LOG_INFO("--test-crash: crashing on purpose now to test the crash handler");
        CrashOnPurpose();
    }
    if (s_start.testCrashAfter > 0)
    {
        const int secs = s_start.testCrashAfter;
        std::thread([secs] {
            Platform_SleepMs((uint32_t)secs * 1000);
            LOG_INFO("--test-crash-after: crashing on purpose now, {} seconds in", secs);
            CrashOnPurpose();
        }).detach();
    }

    Threads_RunMain(entry);
}

// ---- the family table's functions

// The one game of this process. Its contents are this file's globals (s_start and the
// runtime's own), so the handle is only a marker that open() succeeded.
int s_gameMarker = 0;
RaGame* Game() { return reinterpret_cast<RaGame*>(&s_gameMarker); }

int Probe(const RaHost*, const RaGameInfo* game)
{
    // every game whose recipe names no other core (a disc without a recipe has none either)
    if (!game) return 0;
    return !game->core || !*game->core || std::strcmp(game->core, "core_gc_wii") == 0 ? 1 : 0;
}

// main.cpp's former steps between "the settings are read" and "the game thread starts".
// Failures end the process with FATAL's message, as they did there.
RaGame* Open(const RaHost*, const RaGameInfo* game, char* err, size_t errSize)
{
    static const GcWiiOptions kNone;
    const GcWiiOptions& o = game->family_options ? *static_cast<const GcWiiOptions*>(game->family_options) : kNone;
    const std::string gameId = game->game_id ? game->game_id : "";
    const std::string dataDir = game->install_dir ? game->install_dir : "";

    std::string error;
    if (!Region_Select(gameId, error))
    {
        // (its code isn't built, or not for this program or release: an answer for the player)
        std::snprintf(err, errSize, "%s", error.c_str());
        return nullptr;
    }
    CrashReport_SetGame(Region_Current(), dataDir);

    const auto modFolders = Mods_Roots(g_config.modsDir);
    Mods_SetLoaded(Mods_Scan(modFolders, g_config.mods, gameId));
    Mods_SetCacheDir(GameFolder_Current() / "mod_cache" / gameId);

    Gecko_Init(gameId, dataDir);
    SettingsUI_SetRelease(gameId, dataDir);

    // what the game thread starts from
    s_start.dataDir = dataDir;
    s_start.isoPath = game->disc_image ? game->disc_image : "";
    s_start.gameId = gameId;
    s_start.logPath = o.logPath;
    s_start.nandDir = o.nandDir.empty() ? (GameFolder_Current() / "nand").string() : o.nandDir;
    s_start.crashWatchAddress = o.crashWatchAddress;
    s_start.profileStart = o.profileStart;
    s_start.profileDuration = o.profileDuration;
    s_start.testCrash = o.testCrash;
    s_start.testCrashAfter = o.testCrashAfter;
    return Game();
}

int Start(RaGame*)
{
    Platform_RunGame(GameThread);   // (does not return: the process ends with the game)
}

int Pause(RaGame*, int paused)
{
    g_pauseRequested = paused != 0;
    return RA_OK;
}

RaRunState State(RaGame*) { return g_pauseRequested ? RA_STATE_PAUSED : RA_STATE_RUNNING; }

// The hub's reload-config is applied by the host (hub_link.cpp ReloadConfig), whose renderer,
// sound and controllers are this family's own: nothing more to do here.
int ApplySettings(RaGame*) { return RA_OK; }

// A game that is saving when it is stopped finishes first: a GameCube's memory card is written out
// half a second after the game's last write to it (hw/exi.cpp FlushSoon), a Wii's files when the
// game has closed them (ios/nand_host.h). The host ends the process right after this.
// Almost always that is over in well under a second. A disk that is busy with something else can take seconds
// to flush a file, though: so nearly all of the time a console's stop has (family_core.h), for both together.
// (It was 1.5 s, from when the hub ended a game by force after 2 s. A save that the game had finished got lost so.)
constexpr uint32_t kSaveLimitMs = kFamilyStopLimitMs - 1000;
int Stop(RaGame*)
{
    const auto from = std::chrono::steady_clock::now();
    EXI_FinishCardSaves(kSaveLimitMs);   // (a GameCube game's; a Wii game has no cards here)
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
    IOS_FinishNandSaves(kSaveLimitMs - (uint32_t)std::min<int64_t>(took, kSaveLimitMs));
    return RA_OK;
}

// The figures on an emulated portal or base are saves too (ios/usb/figures.h). At the same time as the others, so
// that both fit into the time there is.
int StopWithFigures(RaGame* game)
{
    std::thread figures([] { Figures_FinishSaves(kSaveLimitMs); });
    const int result = Stop(game);
    figures.join();
    return result;
}

const RaFamily s_family = {
    sizeof(RaFamily), RA_FAMILY_ABI, "gc_wii", "GameCube / Wii",
    nullptr, 0,   // (settings: the hub's built-in rows)
    Probe, Open, Start, Pause, State,
    nullptr,      // reset: the hub restarts the game
    ApplySettings, StopWithFigures,
    nullptr,      // status: the watchdog's status line (kernel/crash.cpp) already says it all
    nullptr,      // audio_pull: it plays through the host's output directly
    nullptr,      // on_crash: the host's crash handler is its own
};
}  // namespace

const RaFamily* GcWii_Family(uint32_t hostAbi) { return hostAbi == RA_FAMILY_ABI ? &s_family : nullptr; }
