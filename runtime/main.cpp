// SPDX-License-Identifier: GPL-3.0-or-later
// The program's entry: reads the command line and the settings, shows the launcher (hub) or
// goes straight to a game, then runs the game on its own thread through the platform layer.
#include "log.h"
#include "app_info.h"
#include "app_rename.h"
#include "config.h"
#include "crash_report.h"
#include "dolphin_flags.h"
#include "save_import.h"
#include "achievements/achievements.h"
#include "gx/video.h"
#include "gx/fifo_record.h"
#include "cpu/cpu.h"
#include "kernel/memory.h"
#include "kernel/boot.h"
#include "kernel/scheduler.h"
#include "kernel/threads.h"
#include "hw/hw.h"
#include "ios/disc.h"
#include "ios/ios.h"
#include "mods/mods.h"
#include "gecko/gecko.h"
#include "region.h"
#include "external.h"
#include "game.h"
#include "game_folder.h"
#include "install/local_games.h"
#include "install/releases.h"
#include "platform/platform.h"
#include "platform/window.h"
#include "platform/embed.h"
#include "report_send.h"
#include "install/title_db.h"
#include <algorithm>
#include <clocale>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;

// ---- defined elsewhere in the runtime (no header of their own here)
void Log_Open(const char* path);
void NAND_InitSystemFiles();
void Renderer_Init();
void AudioOut_Init();
void Crash_Init();
void Crash_StartWatchdog();
extern bool g_noMessageBox;
extern int g_logLevel;
extern bool g_audioMute;
extern FILE* g_audioDump;
extern uint32_t g_screenshotStart;
extern int g_dbgNoDepth;
extern int g_dbgNoCull;
extern uint32_t g_captureFrame;
extern bool g_profileGX;
extern bool g_dumpTextures;
extern bool g_autoPress;
extern int g_screenshotEvery;
extern bool g_gpuThread;
extern bool g_dspLleWanted;
int Renderer_PrecompileShaders(const std::string& dir);
void Renderer_SetGame(const std::string& gameId);
void Gamepad_LoadScript(const char* path);
void Tas_Load(const char* path);
void Tas_SetTelemetry(const char* path);
void Tas_SetOutDir(const char* dir);
bool Tas_Active();
bool Launcher_Run(std::string& dataDir, const std::string& isoPath, const fs::path& installDest);
bool InstallUI_Run(const fs::path& dest, const std::string& image, const std::string& damage, fs::path& installedTo,
                   bool firstStart);
void Crash_SetWatch(uint32_t addr);
void Crash_StartProfiler(int startSec, int durationSec);
void SettingsUI_SetRelease(const std::string& gameId, const std::string& dataDir);
void Hotkeys_Start(const std::string& gameId);
void HubLink_Start();
#ifdef __ANDROID__
void HubLink_Init();
#endif
void GcAdapter_Start();
void DsuClient_Configure(bool enabled, const std::string& servers);

// --play: the hub starts the --data game at once and closes with it (ui/launcher.cpp reads
// and clears it; defined here because Android builds have no launcher)
bool g_hubPlay = false;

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
    // --fifo-play
    std::string fifoFile;
    int fifoLoops = 0;          // 0: until the window is closed
    bool fifoFast = false;
    // for the RECOMP_START_STATE test aid
    std::string gameId;
    std::string logPath;
};
GameStart s_start;

bool HasArg(int argc, char** argv, const char* flag)
{
    for (int i = 1; i < argc; i++)
        if (std::strcmp(argv[i], flag) == 0) return true;
    return false;
}

// a real access violation, so the crash handler runs exactly as it would for a real crash
void CrashOnPurpose()
{
    *(volatile int*)(uintptr_t)8 = 0;
}

// Thread body for --fifo-play: only RAM and the renderer, then the recording
void FifoPlayThread()
{
    if (!Memory_Init()) FATAL("Could not reserve the console's memory");
    Crash_Init();
    g_config.texturePack = false;   // show the recording as it was captured
    Renderer_Init();
    FifoPlay_Run(s_start.fifoFile, s_start.fifoLoops, s_start.fifoFast);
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
        if (SaveImport_DiscId(s_start.dataDir, discId, wii)) SaveImport_TakeWaiting(discId, s_start.nandDir);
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

// The first .iso / .ISO in dir, or empty
std::string FindDiscImage(const fs::path& dir)
{
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    {
        const fs::path ext = it->path().extension();
        if (ext == ".iso" || ext == ".ISO") return it->path().string();
    }
    return {};
}
}  // namespace

void Video_ApplyGameSettings(const std::string& gameId)
{
    VideoConfig& v = g_videoConfig;
    uint32_t value = 0;
    Renderer_SetGame(gameId);
    if (DolphinValue_For(gameId, DV_MISSING_COLOR, value)) v.missingColor = value;

    const uint32_t flags = DolphinFlags_For(gameId);
    v.dolphinFlags = flags;

    // EFB copies to RAM: Dolphin's choice for the game, then the setting, then the environment
    v.efbCopiesToRam = (flags & DF_EFB_COPY_TO_RAM) != 0;
    if (g_config.efbCopies == 1) v.efbCopiesToRam = true;
    else if (g_config.efbCopies == 2) v.efbCopiesToRam = false;
    const char* efbEnv = std::getenv("RECOMP_EFB_COPIES");
    if (efbEnv) v.efbCopiesToRam = std::strcmp(efbEnv, "ram") == 0;
    if (v.efbCopiesToRam)
        LOG_INFO("EFB copies are written to RAM ({})", efbEnv ? "RECOMP_EFB_COPIES"
                                                        : g_config.efbCopies == 1 ? "set in the settings"
                                                                                  : "Dolphin's settings for this game");

    v.efbFormatChanges = (flags & DF_EFB_FORMAT_CHANGES) != 0;
    v.efbCopiesNoDefer = (flags & DF_NO_DEFER_EFB_COPIES) != 0;

    v.xfbToRam = (flags & DF_XFB_TO_RAM) != 0;
    if (const char* xfbEnv = std::getenv("RECOMP_XFB_TO_RAM")) v.xfbToRam = xfbEnv[0] == '1';
    if (v.xfbToRam) LOG_INFO("the XFB is written to RAM for this game");

    v.vertexRounding = (flags & DF_VERTEX_ROUNDING) != 0;
    v.noForcedFiltering = (flags & DF_NO_FORCED_FILTERING) != 0;

    v.suggestedAspect = DolphinValue_For(gameId, DV_SUGGESTED_ASPECT, value) ? (int)value : 0;
    v.stereoConvergence = DolphinValue_For(gameId, DV_STEREO_CONVERGENCE, value) ? (int)value : -1;
    v.maxMsaa = DolphinValue_For(gameId, DV_MSAA, value) ? std::max((int)value, 1) : 0;
    // (no value: 0)
    v.efbClearByte = DolphinValue_For(gameId, DV_EFB_CLEAR_BYTE, value) ? (int)(value & 0xFF) : 0;
    v.gameAnisotropy = DolphinValue_For(gameId, DV_MAX_ANISOTROPY, value) && value == 0xFFFFFFFFu;
    v.texSamples = DolphinValue_For(gameId, DV_TEX_SAMPLES, value) ? (int)value : 128;
}

#ifdef __ANDROID__
int RecompArch_Main(int argc, char** argv)   // platform/android/jni.cpp calls it on its game thread
#else
int main(int argc, char** argv)
#endif
{
#if defined(__linux__) && !defined(__ANDROID__)
    // Text conversions in UTF-8. A program starts in the plain C locale, where libarchive
    // cannot turn a zip entry's non-ASCII name into text, so an update holding such a file
    // failed. Only LC_CTYPE changes: numbers and messages keep the C rules. The first of
    // these names the system knows is used.
    const char* utf8Ctype = nullptr;
    for (const char* name : {"C.UTF-8", "C.utf8", "en_US.UTF-8"})
        if ((utf8Ctype = std::setlocale(LC_CTYPE, name))) break;
#endif
    Platform_Init(argc, argv);

    // flags that matter before anything else
    if (HasArg(argc, argv, "--console")) Platform_OpenConsole();
    if (HasArg(argc, argv, "--hidden"))
    {
        // a run nobody sees: no dialogs, no sound, nothing real connected, settings never saved
        g_hiddenRun = true;
        g_noMessageBox = true;
        g_audioMute = true;
    }
    // RECOMP_MUTE=1 in the environment is --mute, for test runners that cannot add an argument
    // to every launch (the game a hub starts inherits it too)
    if (const char* muteEnv = std::getenv("RECOMP_MUTE"); muteEnv && muteEnv[0] == '1') g_audioMute = true;
    if (argc == 3 && std::strcmp(argv[1], "--precompile-shaders") == 0)
        return Renderer_PrecompileShaders(argv[2]) != 0 ? 1 : 0;

    const std::string root = Platform_UserDir().string();
    // a renamed program (BlackKnightRecomp -> RecompArch_BlackKnight, Dec 2026; app_rename.h):
    // the log and crash markers its old name left in the data folder become its own, before
    // the crash check below reads them (Platform_UserDir has already taken over the old data
    // folder where it isn't next to the exe)
    AppRename_Note(AppRename_MoveFiles(Platform_UserDir(), AppRename_Names(AppInfo::kOldNames), AppInfo::kName));
    // before the log is reopened: a session that ended badly gets its report from the old log
    CrashReport_SessionStart(Platform_UserDir());

    // the log: the game's own when this run plays a game, else the hub's
    const bool playsGame = HasArg(argc, argv, "--skip-launcher") || HasArg(argc, argv, "--hub-child") ||
                           HasArg(argc, argv, "--tas") || HasArg(argc, argv, "--fifo-play");
    std::string logPath = root + "/" + AppInfo::kName + (playsGame ? ".log" : "-hub.log");
    for (int i = 1; i + 1 < argc; i++)
        if (std::strcmp(argv[i], "--log") == 0) logPath = argv[i + 1];
    CrashReport_SetLogPath(logPath);
    Log_Open(logPath.c_str());
    for (const std::string& line : AppRename_TakeNotes()) LOG_INFO("{}", line);
#if defined(__linux__) && !defined(__ANDROID__)
    if (!utf8Ctype) LOG_WARN("no UTF-8 locale found (tried C.UTF-8, C.utf8, en_US.UTF-8): files with non-ASCII names in an update or mod archive cannot be read");
#endif

    LocalGames_SetHubDir(Platform_UserDir());

    // --send-report <folder> [note]: send a crash report and quit
    if (argc >= 3 && std::strcmp(argv[1], "--send-report") == 0)
    {
        std::string result;
        const bool sent = ReportSend_Send(argv[2], argc >= 4 ? argv[3] : "", result);
        LOG_INFO("report: {}", result);
        std::fprintf(stderr, "%s\n", result.c_str());
        Platform_ExitProcess(sent ? 0 : 1);
    }

    Config_Load(root + "/config.ini");
    TitleDb_Setup(g_config.language, Platform_UserDir());

    // the game from the settings, if it is still there and is one this program plays
    std::string dataDir = g_config.dataDir;
    std::string isoPath = g_config.isoPath;
    if (!dataDir.empty())
    {
        const std::string id = Release_InstalledId(dataDir);
        if (id.empty())
        {
            LOG_WARN("skipping the remembered folder {}: it contains no installed game", dataDir);
            dataDir.clear();
        }
        else if (!Release_Find(id))
        {
            LOG_WARN("{} holds {}, which this program does not play; ignoring it", dataDir, id);
            dataDir.clear();
        }
    }

    // ---- the command line
    std::string nandOverride;
    bool sixtyFramesRequested = false, gfxOnCpuThread = false, skipLauncher = false, hubChild = false;
    int internalScaleArg = 0;   // 0: the setting
    for (int i = 1; i < argc; i++)
    {
        const std::string a = argv[i];
        const int left = argc - 1 - i;   // arguments after this one
        if (a == "--log" && left >= 1) ++i;   // (used above for the log file; skip its value here)
        else if (a == "--data" && left >= 1) dataDir = argv[++i];
        else if (a == "--iso" && left >= 1) isoPath = argv[++i];
        else if (a == "--verbose") g_logLevel = 0;
        else if (a == "--60fps") sixtyFramesRequested = true;
        else if (a == "--profile" && left >= 2)
        {
            s_start.profileStart = std::atoi(argv[++i]);
            s_start.profileDuration = std::atoi(argv[++i]);
        }
        else if (a == "--dump-audio") g_audioDump = std::fopen("audio_dump.raw", "wb");
        else if (a == "--shots-start" && left >= 1) g_screenshotStart = (uint32_t)std::atoi(argv[++i]);
        else if (a == "--dbg-nodepth") g_dbgNoDepth = 1;
        else if (a == "--dbg-nocull") g_dbgNoCull = 1;
        else if (a == "--watch" && left >= 1)
            s_start.crashWatchAddress = (uint32_t)std::strtoul(argv[++i], nullptr, 16);   // ("0x" is optional)
        else if (a == "--capture" && left >= 1) g_captureFrame = (uint32_t)std::atoi(argv[++i]);
        else if (a == "--nobox") g_noMessageBox = true;
        else if (a == "--test-crash") s_start.testCrash = true;
        else if (a == "--test-crash-after" && left >= 1) s_start.testCrashAfter = std::atoi(argv[++i]);
        else if (a == "--profile-gx") g_profileGX = true;
        else if (a == "--single-core") gfxOnCpuThread = true;
        else if (a == "--skip-launcher") skipLauncher = true;
        else if (a == "--play") g_hubPlay = true;
        else if (a == "--hub-child")
        {
            // a dialog in this process could hide behind the hub and stall the game: log only
            hubChild = true;
            g_noMessageBox = true;
        }
        else if (a == "--embed" && left >= 1)
        {
            EmbedShared* block = nullptr;
            if (Embed_Open(argv[++i], &block))
                LOG_INFO("drawing into the hub's window through shared textures");
        }
        else if (a == "--dump-textures") g_dumpTextures = true;
        else if (a == "--autopress") g_autoPress = true;
        else if (a == "--input-script" && left >= 1) Gamepad_LoadScript(argv[++i]);
        else if (a == "--tas" && left >= 1) Tas_Load(argv[++i]);
        else if (a == "--telemetry" && left >= 1) Tas_SetTelemetry(argv[++i]);
        else if (a == "--tas-out" && left >= 1) Tas_SetOutDir(argv[++i]);
        else if (a == "--nand" && left >= 1) nandOverride = argv[++i];
        else if (a == "--mods" && left >= 1) Mods_SetDirOverride(argv[++i]);
        else if (a == "--mute") g_audioMute = true;
        else if (a == "--scale" && left >= 1) internalScaleArg = std::clamp(std::atoi(argv[++i]), 1, 8);
        else if (a == "--shots" && left >= 1) g_screenshotEvery = std::atoi(argv[++i]);
        else if (a == "--fifo-record" && left >= 3)
        {
            const char* file = argv[++i];
            const int start = std::atoi(argv[++i]);
            const int frames = std::atoi(argv[++i]);
            FifoRec_StartAt(file, start, std::max(1, frames));
        }
        else if (a == "--fifo-play" && left >= 1) s_start.fifoFile = argv[++i];
        else if (a == "--fifo-loops" && left >= 1) s_start.fifoLoops = std::atoi(argv[++i]);
        else if (a == "--fifo-fast") s_start.fifoFast = true;
        // (--console, --hidden, --precompile-shaders and --send-report were handled above;
        // anything unknown is skipped)
    }
    const int scale = internalScaleArg ? internalScaleArg : g_config.internalScale;

    // ---- a FIFO recording instead of a game
    if (!s_start.fifoFile.empty())
    {
        g_videoConfig.internalScale = scale;
        g_videoConfig.windowWidth = g_config.windowWidth;
        g_videoConfig.windowHeight = g_config.windowHeight;
        g_videoConfig.fullscreen = g_config.fullscreen;
        g_videoConfig.vsync = g_config.vsync;
        Video_TakeDisplaySettings(g_config);
        g_gpuThread = false;   // the player is the only thing feeding the GPU
        Platform_RunGame(FifoPlayThread);
    }

    // ---- find the game
    const fs::path rootPath(root);
    if (isoPath.empty())
    {
        isoPath = FindDiscImage(rootPath / "game");
        if (isoPath.empty()) isoPath = FindDiscImage(rootPath / ".." / "game");
    }
    fs::path gameFolder = rootPath / "game";
    {
        std::error_code ec;
        if (!fs::exists(gameFolder, ec) && fs::exists(rootPath / ".." / "game", ec))
            gameFolder = fs::weakly_canonical(rootPath / ".." / "game", ec);
    }
    const fs::path installDest = gameFolder;
    if (dataDir.empty())
    {
        const std::vector<fs::path> installs = GameFolder_FindInstalls(gameFolder);
        if (installs.size() == 1) dataDir = installs[0].string();
    }

    // the launcher, unless this run goes straight to the game
    const bool noLauncher = skipLauncher || hubChild;
    if (!Tas_Active() && !noLauncher)
    {
        if (!Launcher_Run(dataDir, isoPath, installDest))
        {
            // the hub was closed. Exit here, not by returning: other threads still use global objects
            CrashReport_SessionEnd();
            Platform_ExitProcess(0);
        }
    }

    if (dataDir.empty())
    {
        if (GameFolder_FindInstalls(gameFolder).size() > 1)
            FATAL("Several installed games were found in {}. Start {} normally and pick one, or pass --data <folder>.",
                  gameFolder.string(), AppInfo::kName);
        if (g_noMessageBox)
            FATAL("No game data was found. Either start {} normally once, which installs the game, "
                  "or run: recomparch_install <disc image>", AppInfo::kName);
        fs::path installed;
        if (!InstallUI_Run(installDest, isoPath, "", installed, true)) Platform_ExitProcess(1);
        dataDir = installed.string();
    }

    const std::string gameId = Release_InstalledId(dataDir);
    const GameRelease* release = Release_Find(gameId);
    // the game's own settings, before any of them is used below
    if (release && release->gameInfo) GameFolder_UseSettings(*release->gameInfo);

    if (sixtyFramesRequested)
        g_cfgFrameRate = 60;
    else
        g_cfgFrameRate = g_config.frameRate;
    g_gpuThread = g_config.gpuThread && !gfxOnCpuThread;

    Video_ApplyGameSettings(gameId);

    // Dolphin's per-game settings that are not about graphics
    const uint32_t flags = DolphinFlags_For(gameId);
    if (flags) LOG_INFO("Dolphin settings for {}: {}", gameId, DolphinFlags_Describe(flags));
    g_mmuGame = g_mmuDolphin = (flags & DF_MMU) != 0;
    g_lowDcbz = (flags & DF_LOW_DCBZ) != 0;
    if ((flags & DF_SINGLE_CORE) && g_gpuThread)
    {
        g_gpuThread = false;
        LOG_INFO("graphics run on the CPU thread for this game, as in Dolphin");
    }
    g_dspLleWanted = (flags & DF_DSP_LLE) != 0;
    if (const char* lle = std::getenv("RECOMP_DSP_LLE")) g_dspLleWanted = lle[0] == '1';   // (first character only)

    g_videoConfig.internalScale = scale;
    g_videoConfig.windowWidth = g_config.windowWidth;
    g_videoConfig.windowHeight = g_config.windowHeight;
    g_videoConfig.fullscreen = g_config.fullscreen;
    g_videoConfig.vsync = g_config.vsync;
    Video_TakeDisplaySettings(g_config);
    LOG_INFO("{}: data {}, disc image {}, {} fps, scale {}x", AppInfo::kName, dataDir,
             isoPath.empty() ? "(none)" : isoPath, (uint32_t)g_cfgFrameRate, scale);

    // a game of another core runs as its own program
    if (release && Game_IsExternal(release->gameInfo))
    {
        CrashReport_SessionEnd();
        std::string error;
        External_Run(*release, dataDir, hubChild, error);
        FATAL("This game runs on a different core, and launching it failed: {}", error);
    }

    std::string error;
    if (!Region_Select(gameId, error)) FATAL("{}", error);
    CrashReport_SetGame(Region_Current(), dataDir);

    const auto modFolders = Mods_Roots(g_config.modsDir);
    Mods_SetLoaded(Mods_Scan(modFolders, g_config.mods, gameId));
    Mods_SetCacheDir(GameFolder_Current() / "mod_cache" / gameId);

    Gecko_Init(gameId, dataDir);
    SettingsUI_SetRelease(gameId, dataDir);

    // what the game thread starts from
    s_start.dataDir = dataDir;
    s_start.isoPath = isoPath;
    s_start.gameId = gameId;
    s_start.logPath = logPath;
    s_start.nandDir = nandOverride.empty() ? (GameFolder_Current() / "nand").string() : nandOverride;

    if (!g_hiddenRun) Hotkeys_Start(gameId);
    if (hubChild) HubLink_Start();
#ifdef __ANDROID__
    HubLink_Init();
#endif
    if (!g_hiddenRun) GcAdapter_Start();
    DsuClient_Configure(g_config.dsuEnabled, g_config.dsuServers);

    Platform_RunGame(GameThread);
}
