// SPDX-License-Identifier: GPL-3.0-or-later
// The program's entry: reads the command line and the settings, shows the launcher (hub) or
// goes straight to a game, then runs the game on its own thread through the platform layer.
#include "hub_gone.h"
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
#include "cpu/game_dll.h"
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
#include "family/family_core.h"
#include "family/family_host.h"
#include "family/family_library.h"
#include "family/gc_wii_family.h"
#include "game.h"
#include "game_folder.h"
#include "input/pad_ports.h"
#include "input/test_pad.h"
#include "install/local_games.h"
#include "install/releases.h"
#include "install/rom_games.h"
#include "platform/platform.h"
#include "platform/window.h"
#include "platform/embed.h"
#include "report_send.h"
#include "save_guard.h"
#include "install/title_db.h"
#include "install/player_bios.h"
#include "install/player_key.h"
#include "ps1/ps1_family.h"
#include "ui/updater.h"
#include "install/xex_plain.h"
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
void Renderer_Init();
void Crash_Init();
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
void Hotkeys_Start(const std::string& gameId);
void HubLink_Start();
#ifdef __ANDROID__
void HubLink_Init();
#endif
bool GcAdapter_StartFor(const char* familyId, const int controllerType[4]);
void DsuClient_Configure(bool enabled, const std::string& servers);

// --play: the hub starts the --data game at once and closes with it (ui/launcher.cpp reads
// and clears it; defined here because Android builds have no launcher)
bool g_hubPlay = false;

namespace
{
// What only the GameCube/Wii family takes from the command line (family/gc_wii_family.h);
// handed to it through RaGameInfo.family_options
GcWiiOptions s_gcWii;

// --fifo-play: a static because Platform_RunGame only accepts a plain function pointer
struct FifoPlayStart
{
    std::string file;
    int loops = 0;          // 0: until the window is closed
    bool fast = false;
};
FifoPlayStart s_fifo;

bool HasArg(int argc, char** argv, const char* flag)
{
    for (int i = 1; i < argc; i++)
        if (std::strcmp(argv[i], flag) == 0) return true;
    return false;
}

// Thread body for --fifo-play: only RAM and the renderer, then the recording
void FifoPlayThread()
{
    if (!Memory_Init()) FATAL("Could not reserve the console's memory");
    Crash_Init();
    g_config.texturePack = false;   // show the recording as it was captured
    Renderer_Init();
    FifoPlay_Run(s_fifo.file, s_fifo.loops, s_fifo.fast);
}

// The host's own services for the game, started between the family's open and start (they
// were started at this point before family.h too): hotkeys, the hub's pipe, the GameCube
// adapter (only for a GameCube/Wii game: input/gc_adapter.h GcAdapter_WantedFor), DSU motion
struct HostServicesStart
{
    std::string gameId;
    bool hubChild = false;
    const char* familyId = nullptr;   // the family that plays (RaFamily.id: "gc_wii", "saturn"...)
};
void StartHostServices(void* ctx)
{
    const HostServicesStart& s = *static_cast<const HostServicesStart*>(ctx);
    if (!g_hiddenRun) Hotkeys_Start(s.gameId);
    if (s.hubChild) HubLink_Start();
#ifdef __ANDROID__
    HubLink_Init();
#endif
    // (a Saturn, PlayStation, Xbox... game never opens the adapter, so it can't show the
    // adapter's driver / in-use notices either)
    if (!g_hiddenRun) GcAdapter_StartFor(s.familyId, g_config.controllerType);
    DsuClient_Configure(g_config.dsuEnabled, g_config.dsuServers);
}

// The end for a game that can't be played as it is: a file its console doesn't know or that is
// encrypted, a part of the game or the program that is missing. The program works as it should, so
// there is no crash report and the next start finds nothing to blame. The hub shows the sentence on
// the game's page (ui/hub_game.cpp); a program started by hand shows it in a box. What is a fault of
// the program goes to FATAL, and a crash to the crash handler, wherever it happens.
[[noreturn]] void RefuseGame(const std::string& sentence, bool hubChild)
{
    LOG_WARN("the game didn't start: {}", sentence);
    if (hubChild)
    {
        std::string line = sentence;   // (the hub reads lines)
        for (char& c : line)
            if (c == '\n' || c == '\r') c = ' ';
        Platform_ParentSend("@@hub refused " + line);
    }
    else if (!g_noMessageBox)
        Platform_ErrorBox(AppInfo::kTitle, sentence);
    CrashReport_SessionEnd();
    Platform_ExitProcess(1);
}

// A library family (Xbox, Xbox 360) or a small console's on Linux: launched on the game thread (Platform_RunGame takes
// a plain function, so what it needs is kept here; main() below explains why)
struct LibraryLaunch
{
    const RaFamily* family = nullptr;
    const RaGameInfo* game = nullptr;
    HostServicesStart* services = nullptr;
};
[[maybe_unused]] LibraryLaunch s_libraryLaunch;

[[maybe_unused]] void LaunchLibraryFamily()
{
    std::string error, refusal;
    if (!Family_Launch(s_libraryLaunch.family, FamilyHost_Get(), s_libraryLaunch.game, StartHostServices,
                       s_libraryLaunch.services, error, &refusal))
    {
        if (!refusal.empty()) RefuseGame(refusal, s_libraryLaunch.services->hubChild);
        FATAL("{}", error);
    }
    // (its start returned: the game ran to its end; Platform_RunGame's thread ends the program)
    SaveGuard_Ended();
    CrashReport_SessionEnd();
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
#if (defined(__linux__) && !defined(__ANDROID__)) || defined(__APPLE__)
    // Text conversions in UTF-8. A program starts in the plain C locale, where libarchive
    // cannot turn a zip entry's non-ASCII name into text, so an update holding such a file
    // failed. Only LC_CTYPE changes: numbers and messages keep the C rules. The first of
    // these names the system knows is used.
    const char* utf8Ctype = nullptr;
    for (const char* name : {"C.UTF-8", "C.utf8", "en_US.UTF-8"})
        if ((utf8Ctype = std::setlocale(LC_CTYPE, name))) break;
#endif
    Platform_Init(argc, argv);
    // the hub's commands (hub_link.cpp) reach the console family that plays the game; until one
    // is open they go to GameCube/Wii's, as they did before there were families
    Family_SetFallback(GcWii_Family(RA_FAMILY_ABI));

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
#if (defined(__linux__) && !defined(__ANDROID__)) || defined(__APPLE__)
    if (!utf8Ctype) LOG_WARN("no UTF-8 locale found (tried C.UTF-8, C.utf8, en_US.UTF-8): files with non-ASCII names in an update or mod archive cannot be read");
#endif

#ifndef __ANDROID__
    // an update that was cut off is finished before anything else is read or shown (ui/updater.h)
    if (kGameCount > 1 && !playsGame && !(argc >= 3 && std::strcmp(argv[1], "--send-report") == 0) && !Updater_AtStart())
    {
        LOG_INFO("update: RecompArch-Updater is at work: it starts the program when it is done");
        if (!g_noMessageBox && !HasArg(argc, argv, "--nobox"))
            Platform_MessageBox(AppInfo::kTitle, "RecompArch is being updated. It starts by itself when that is done.", MsgButtons::Ok, MsgIcon::Info);
        Platform_ExitProcess(0);
    }
#endif

    LocalGames_SetHubDir(Platform_UserDir());
#if defined(__linux__) && !defined(__ANDROID__)
    // the player's key files (keys/): the same folder as before, except where the program's own is
    // read-only (an AppImage), where a key couldn't be kept
    PlayerKey_SetFolder(Platform_UserDir());
#endif
#ifndef __ANDROID__
    Ps1Family_SetBiosSource(PlayerBios_Load);   // (the player's own PlayStation BIOS, if there is one; it lies with the keys)
#endif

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
    bool sixtyFramesRequested = false, gfxOnCpuThread = false, skipLauncher = false, hubChild = false;
    int internalScaleArg = 0;   // 0: the setting
    std::string devFamily, devFamilyCode;   // --family, --family-code (below)
    for (int i = 1; i < argc; i++)
    {
        const std::string a = argv[i];
        const int left = argc - 1 - i;   // arguments after this one
        if (a == "--log" && left >= 1) ++i;   // (used above for the log file; skip its value here)
        else if (a == "--data" && left >= 1) dataDir = argv[++i];
        else if (a == "--iso" && left >= 1) isoPath = argv[++i];
        // for developers: a console family's library and the program file it should play, for a
        // console no recipe uses yet; the program's folder also gets its saves
        else if (a == "--family" && left >= 2)
        {
            devFamily = argv[++i];
            isoPath = argv[++i];
            dataDir = fs::absolute(isoPath).parent_path().string();
        }
        // ... and that program's compiled code, a library
        else if (a == "--family-code" && left >= 1) devFamilyCode = fs::absolute(argv[++i]).string();
        else if (a == "--verbose") g_logLevel = 0;
        else if (a == "--60fps") sixtyFramesRequested = true;
        else if (a == "--profile" && left >= 2)
        {
            s_gcWii.profileStart = std::atoi(argv[++i]);
            s_gcWii.profileDuration = std::atoi(argv[++i]);
        }
        else if (a == "--dump-audio") g_audioDump = std::fopen("audio_dump.raw", "wb");
        else if (a == "--shots-start" && left >= 1) g_screenshotStart = (uint32_t)std::atoi(argv[++i]);
        else if (a == "--dbg-nodepth") g_dbgNoDepth = 1;
        else if (a == "--dbg-nocull") g_dbgNoCull = 1;
        else if (a == "--watch" && left >= 1)
            s_gcWii.crashWatchAddress = (uint32_t)std::strtoul(argv[++i], nullptr, 16);   // ("0x" is optional)
        else if (a == "--capture" && left >= 1) g_captureFrame = (uint32_t)std::atoi(argv[++i]);
        else if (a == "--nobox") g_noMessageBox = true;
        else if (a == "--test-crash") s_gcWii.testCrash = true;
        else if (a == "--test-crash-after" && left >= 1) s_gcWii.testCrashAfter = std::atoi(argv[++i]);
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
        else if (a == "--pad-ports" && left >= 1) PadPorts_TakeOver(argv[++i]);   // the hub's controller numbers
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
        else if (a == "--nand" && left >= 1) s_gcWii.nandDir = argv[++i];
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
        else if (a == "--fifo-play" && left >= 1) s_fifo.file = argv[++i];
        else if (a == "--fifo-loops" && left >= 1) s_fifo.loops = std::atoi(argv[++i]);
        else if (a == "--fifo-fast") s_fifo.fast = true;
        // (--console, --hidden, --precompile-shaders and --send-report were handled above;
        // anything unknown is skipped)
    }
    // (from here on, not only once the game plays: what comes before can hang too)
    if (hubChild) HubGone_Watch();
    // ---- a FIFO recording instead of a game
    if (!s_fifo.file.empty())
    {
        g_videoConfig.internalScale = internalScaleArg ? internalScaleArg : g_config.internalScale;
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
    const bool noLauncher = skipLauncher || hubChild || !devFamily.empty();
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
    if (release) CrashReport_SetGameName(*release);
    // the same game, still ending because its hub crashed a moment ago: this one must neither read a save that isn't written
    // yet nor write it at the same time (hub_gone.h). Nearly always that is over at once, or after 6 s when the game hangs
    {
        const fs::path saves = devFamily.empty() && release && release->gameInfo ? GameFolder_Of(*release->gameInfo) : fs::path(dataDir);
        if (!HubGone_WaitForLast(saves, 20'000))
            RefuseGame("The last session of this game is still saving, because RecompArch ended unexpectedly. Wait a moment, then start the game again. If it still says so after a few minutes, the disk may not be answering: restart the computer.", hubChild);
        HubGone_SetFolder(saves);
    }
    // the game's own settings, before any of them is used below
    if (release && release->gameInfo) GameFolder_UseSettings(*release->gameInfo);
    const int scale = internalScaleArg ? internalScaleArg : g_config.internalScale;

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

    // An Xbox or Xbox 360 game plays inside this process from its console family's library
    // (external.h External_FamilyPath): the library is loaded, the host's services started
    // (crash handler, sound, compositor, status line), then the family opens and starts the game
    // like any family below. (The pad bridge and the game's own program as a player's path were
    // retired in batch 8; the program stays only as a hidden developer option.)
    const RaFamily* libraryFamily = nullptr;
    // A small console's game (install/rom_games.h): its family is in this program, or in a library
    // beside it, and loads the game's code library itself; the host's services are the same as a library family's
    const RomConsole* rom = release && devFamily.empty() ? RomConsole_Of(release->gameInfo) : nullptr;
    if (!devFamily.empty())
    {
        std::string why;
        const fs::path file = fs::absolute(devFamily);
        libraryFamily = FamilyHost_LoadLibrary(file, file.parent_path(), why, false);   // (as a console's own library is loaded)
        if (!libraryFamily) FATAL("--family: {}", why);
    }
    else if (rom && *rom->library)
    {
        // (a console whose family is a library beside this program: install/library_consoles.h)
        std::string why;
        libraryFamily = FamilyHost_LoadConsole(*rom, release->gameInfo->title, why);
        if (!libraryFamily) RefuseGame(why, hubChild);
    }
    else if (release && Game_IsExternal(release->gameInfo))
    {
        const GameInfo& info = *release->gameInfo;
        if (External_DevProgram(info))
        {
            CrashReport_SessionEnd();
            std::string error;
            External_RunProgram(*release, dataDir, hubChild, error);
            FATAL("{}", error);
        }
        // (an Xbox 360 game an older version installed: its program is stored decrypted first,
        // install/xex_plain.h; the hub has asked for the key by now)
        std::string why, note;
        if (!Xex_PrepareInstall(dataDir, why, &note)) RefuseGame(std::format("{} can't be played: {}", info.title, why), hubChild);
        if (!note.empty()) LOG_WARN("{}: {}", info.title, note);
        libraryFamily = FamilyHost_LoadLibrary(External_FamilyPath(info), External_CoreDir(info), why, FamilyLibrary_Global(info.core));
        if (!libraryFamily)
            RefuseGame(std::format("{} can't be played: its game library {}. Build the game again (Build in the hub's game list, or "
                                   "cores/{} in docs/adding-a-game.md).",
                                   info.title, why, std::strcmp(info.core, "core_x360") == 0 ? "x360" : "xbox"), hubChild);
    }
    const bool otherFamily = libraryFamily || rom;
    if (otherFamily && devFamily.empty())   // (--family has no recipe, so no game folder: its log stays where it is)
    {
        const GameInfo& info = *release->gameInfo;
        // its log goes into its own game's folder (games\<Name>\RecompArch.log), so games played
        // at the same time from one hub folder never write the same log (the hub folder's log
        // ends with a line naming it)
        if (GameFolder_PerGame())
        {
            const std::string moved = (GameFolder_Of(info) / (std::string(AppInfo::kName) + ".log")).string();
            std::error_code ec;
            fs::create_directories(GameFolder_Of(info), ec);
            if (Log_MoveTo(moved)) CrashReport_SetLogPath(moved);
            else LOG_WARN("the log could not be moved to {}; it stays in {}", moved, logPath);
        }
    }

    // ---- the console family that plays it (family/family.h), through the same plug every
    // console will use: asked "is this game yours?", opened, then the host's own services
    // (hotkeys, the hub's pipe, controllers), then started. The list holds GameCube/Wii; an
    // Xbox or Xbox 360 game brings its family in a library (above).
    s_gcWii.logPath = logPath;
    const GameInfo* info = release ? release->gameInfo : nullptr;
    RaGameInfo game = {};
    game.struct_size = sizeof(game);
    game.game_id = gameId.c_str();
    game.console = info && info->console ? info->console : "";
    game.core = info && info->core ? info->core : "";
    // A small console's family reads its paths as UTF-8, as family.h says. This program's narrow paths are
    // UTF-8 as well where its manifest is understood (Windows 10 1903 and later) and on Linux; said outright here,
    // so that a system that doesn't know the manifest's line finds a folder with an accent in its name too.
    const auto utf8Path = [](const fs::path& p) {
        const std::u8string u = p.u8string();
        return std::string(u.begin(), u.end());
    };
    const std::string installDir = rom ? utf8Path(dataDir) : dataDir;
    game.install_dir = installDir.c_str();
    // (a console from a library beside the program gets the game's file by name; the small consoles in the program take it from
    // the install themselves)
    const fs::path romMain = rom ? Rom_MainFile(dataDir) : fs::path();
    const std::string romFile = rom && (*rom->library || romMain != fs::path(dataDir) / kRetroGameFile) ? utf8Path(romMain) : isoPath;
    game.disc_image = romFile.c_str();
    if (!devFamily.empty()) game.console = libraryFamily->id;
    const std::string libraryPath = !devFamily.empty() ? devFamilyCode
                                    : rom              ? utf8Path(GameDll_Path(*release->gameInfo))
                                    : libraryFamily    ? External_FamilyPath(*release->gameInfo).string() : std::string();
    game.game_code_lib = libraryPath.c_str();   // (an Xbox family's library holds its game's code; a small console's game has its own)
    game.family_options = otherFamily ? nullptr : &s_gcWii;   // (read only by the GameCube/Wii family)

    size_t familyCount = 0;
    const RaFamily* const* families = libraryFamily ? &libraryFamily : FamilyHost_List(familyCount);
    if (libraryFamily) familyCount = 1;
    std::string skipped;
    const RaFamily* family = Family_Pick(families, familyCount, FamilyHost_Get(), &game, &skipped);
    if (!skipped.empty()) LOG_WARN("{}", skipped);
    if (!family && !skipped.empty()) FATAL("No console family plays {}: {}", gameId, skipped);   // (a table of ours is broken)
    if (!family) RefuseGame(std::format("No console family in this program plays {} ({})", gameId.empty() ? dataDir : gameId,
                                        *game.console ? game.console : "unknown console"), hubChild);
    LOG_INFO("console family: {}", family->name);
    if (otherFamily)
    {
        // the host's services such a family uses (family_host.h), before it opens the game; its
        // folders are the game's own (games\<Name>\)
        if (!devFamily.empty()) FamilyHost_SetGameFolder(dataDir);
        else if (GameFolder_PerGame()) FamilyHost_SetGameFolder(GameFolder_Of(*release->gameInfo));
        if (!FamilyHost_StartServices(family)) LOG_WARN("{}: its pictures can't be shown on this computer", family->name);
        // its saves as the last session left them, before this one can change them (save_backup.h)
        FamilyHost_BackUpSaves(family, dataDir, libraryPath);
        TestPad_Start();   // (a test script's timeline starts now: input/test_pad.h)
    }

    HostServicesStart services;
    services.gameId = gameId;
    services.hubChild = hubChild;
    services.familyId = family->id;
    std::string error, refusal;
#if (defined(__linux__) && !defined(__ANDROID__)) || defined(__APPLE__)
    // Linux and macOS: SDL keeps a window's events on the main thread (platform/linux/window.cpp), and a
    // library family's start runs its game until the end (the Xbox 360's ReXGlue, the Xbox's
    // boot): so the family plays on a game thread, as GameCube/Wii games do (Platform_RunGame),
    // and the main thread keeps the compositor's window (close, resize, focus, fullscreen). (On
    // Windows the families pump this thread's window messages themselves.) main()'s locals stay
    // alive: Platform_RunGame never returns.
    if (otherFamily)
    {
        s_libraryLaunch = { family, &game, &services };
        Platform_RunGame(LaunchLibraryFamily);
    }
#endif
    if (!Family_Launch(family, FamilyHost_Get(), &game, StartHostServices, &services, error, &refusal))
    {
        if (!refusal.empty()) RefuseGame(refusal, hubChild);
        FATAL("{}", error);
    }
    // (a family whose start returns has run its game to the end)
    SaveGuard_Ended();
    CrashReport_SessionEnd();
    Platform_ExitProcess(0);
}
