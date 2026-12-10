// SPDX-License-Identifier: GPL-2.0-only
// RecompArch (based on BlackKnightRecomp): statically recompiled Sonic and the Black Knight (USA RENE8P,
// Europe RENP8P, Japan RENJ8P; the installed disc picks the recompiled code)
#include "log.h"
#include "app_info.h"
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
#include <filesystem>
#include <string>
#include <thread>

void Log_Open(const char* path);
void NAND_InitSystemFiles();
void Renderer_Init();
void AudioOut_Init();
void Crash_Init();
void Crash_StartWatchdog();
extern bool g_noMessageBox;
extern int g_logLevel;
// g_cfgFrameRate: ppc_context.h (through region.h)

// What the game thread needs from main()
static std::string s_dataDir, s_isoPath, s_nand;
static uint32_t s_watchAddr = 0;
static int s_profStart = -1, s_profDur = 0;
static bool s_testCrash = false;
static int s_testCrashAfter = 0;

// What Dolphin's settings say about a game's graphics (dolphin_flags.h), for the game and
// for a FIFO recording of it (gx/fifo_record.cpp FifoPlay_Run: as Dolphin's FIFO player
// takes the recorded game's settings; before, recordings played with none of them).
void Video_ApplyGameSettings(const std::string& gameId)
{
    // the pipelines it drew with before are made ahead (gx/renderer.cpp StartPipelinesAhead)
    { void Renderer_SetGame(const std::string&); Renderer_SetGame(gameId); }
    // the colour a vertex without one gets, where Dolphin's settings give the game one (it is
    // white otherwise: Super Mario Sunshine wants black)
    uint32_t mc;
    if (DolphinValue_For(gameId, DV_MISSING_COLOR, mc)) g_videoConfig.missingColor = mc;
    uint32_t df = DolphinFlags_For(gameId);
    g_videoConfig.dolphinFlags = df;   // (the settings with an "auto" choice follow it: gx/renderer.cpp)
    // its EFB copies go into RAM too (gx/renderer.cpp EFBCopyToRam): games such as Super
    // Mario Sunshine read them with the CPU
    g_videoConfig.efbCopiesToRam = (df & DF_EFB_COPY_TO_RAM) != 0;
    // the player's choice (Settings > Graphics > Advanced, global or the game's own) over that
    if (g_config.efbCopies == 1) g_videoConfig.efbCopiesToRam = true;
    else if (g_config.efbCopies == 2) g_videoConfig.efbCopiesToRam = false;
    // (test aid: RECOMP_EFB_COPIES=gpu keeps them on the GPU only, =ram puts any game's in RAM)
    if (const char* e = getenv("RECOMP_EFB_COPIES")) g_videoConfig.efbCopiesToRam = std::string(e) == "ram";
    if (g_videoConfig.efbCopiesToRam) LOG_INFO("GX: EFB copies written to RAM ({})", g_config.efbCopies == 1 ? "set in the settings" : "as Dolphin runs this game");
    // its EFB pixel format changes reinterpret the EFB (gx/renderer.cpp ReinterpretEFB)
    g_videoConfig.efbFormatChanges = (df & DF_EFB_FORMAT_CHANGES) != 0;
    // copies to RAM written at once (Dolphin's DeferEFBCopies off for the game)
    g_videoConfig.efbCopiesNoDefer = (df & DF_NO_DEFER_EFB_COPIES) != 0;
    // its display copies written into RAM as well, as YUYV: the game reads its XFB (Resident
    // Evil 0's menus, Metroid Prime Trilogy; Dolphin's XFBToTextureEnable = False; test aid
    // RECOMP_XFB_TO_RAM=1 / 0 for any game)
    g_videoConfig.xfbToRam = (df & DF_XFB_TO_RAM) != 0;
    if (const char* e = getenv("RECOMP_XFB_TO_RAM")) g_videoConfig.xfbToRam = *e == '1';
    if (g_videoConfig.xfbToRam) LOG_INFO("GX: display copies written to RAM too (as Dolphin runs this game)");
    // 2D vertices on whole native pixels above the native resolution (gx/renderer.cpp
    // UseVertexRounding), and the forced texture filtering setting left off where it breaks
    // the game's picture (gx/renderer.cpp BuildSampler)
    g_videoConfig.vertexRounding = (df & DF_VERTEX_ROUNDING) != 0;
    g_videoConfig.noForcedFiltering = (df & DF_NO_FORCED_FILTERING) != 0;
    // a 4:3-only game isn't stretched to 16:9 by the Widescreen setting (gx/video.cpp GameWide)
    uint32_t sa = 0;
    g_videoConfig.suggestedAspect = DolphinValue_For(gameId, DV_SUGGESTED_ASPECT, sa) ? (int)sa : 0;
    // the stereoscopic 3D convergence that suits the game, while the setting is at its default
    // (as Dolphin's game settings override its global one; gx/renderer.cpp StereoParams)
    uint32_t sc = 0;
    g_videoConfig.stereoConvergence = DolphinValue_For(gameId, DV_STEREO_CONVERGENCE, sc) ? (int)sc : -1;
    // anti-aliasing kept off where Dolphin's settings turn it off for the game (MSAA = 0 or 1:
    // one sample; gx/renderer.cpp InitDevice)
    uint32_t msaa = 0;
    g_videoConfig.maxMsaa = DolphinValue_For(gameId, DV_MSAA, msaa) ? (int)std::max<uint32_t>(1, msaa) : 0;
    // the byte left in RAM under an EFB copy kept on the GPU: 0 for every game, as Dolphin's
    // default (Hacks EFBToTextureClearByte = 0), unless its settings give another, so the game
    // filling that memory itself is seen (Rhythm Heaven Fever: 1), or it looks more like the
    // copy to a game that reads it (Excite Truck: 255; gx/renderer.cpp)
    uint32_t cb = 0;
    g_videoConfig.efbClearByte = DolphinValue_For(gameId, DV_EFB_CLEAR_BYTE, cb) ? (int)(cb & 0xFF) : 0;
    // the game's own anisotropic filtering, not the setting's (MaxAnisotropy = -1: gx/renderer.cpp)
    uint32_t an = 0;
    g_videoConfig.gameAnisotropy = DolphinValue_For(gameId, DV_MAX_ANISOTROPY, an) && an == 0xFFFFFFFFu;
    // how closely a texture loaded again within a frame is checked against its RAM: Dolphin's
    // default 128 words, or what its settings give the game (0: every byte, Pokemon XD and
    // ~180 others; 512 Metroid Prime; gx/renderer.cpp SampleHash)
    uint32_t ts = 128;
    DolphinValue_For(gameId, DV_TEX_SAMPLES, ts);
    g_videoConfig.texSamples = (int)ts;
}

// --fifo-play: a FIFO recording played back in place of the game (gx/fifo_record.h)
static std::string s_fifoPlay;
static int s_fifoLoops = 0;
static bool s_fifoFast = false;
static void PlayFifo()
{
    if (!Memory_Init()) FATAL("memory init failed");
    Crash_Init();
    g_config.texturePack = false;   // (a pack is a game's: the player has none selected)
    Renderer_Init();
    FifoPlay_Run(s_fifoPlay, s_fifoLoops, s_fifoFast);
}

static void RunGame()
{
    if (!Memory_Init()) FATAL("memory init failed");
    Crash_Init();
    // saves imported for this game before it was installed (Save Manager, save_import.h): into
    // its own saves now, before its memory card and NAND are opened
    {
        std::string discId;
        bool wii = false;
        if (!s_nand.empty() && SaveImport_DiscId(s_dataDir, discId, wii))
            SaveImport_TakeWaiting(discId, s_nand);
    }
    Cpu_Init();
    Sched_Init();
    Threads_Init();
    HW_Init();
    Renderer_Init();
    AudioOut_Init();
    { extern bool g_gpuThread; if (g_gpuThread) GX_StartThread(); }
    if (!Disc_Open(s_dataDir, s_isoPath, Mods_Loaded())) FATAL("cannot open disc data");
    std::filesystem::create_directories(s_nand);
    IOS_Init(s_nand);
    NAND_InitSystemFiles();

    uint32_t entry = Boot_Setup(s_dataDir);
    // RetroAchievements: logs in and loads the game's set in the background (or says why
    // achievements are off: mods, codes); needs the game's memory, mods and codes ready
    if (entry) Achievements_StartGame(Region_Selected() ? Region_Current().gameId : "", s_dataDir);
    if (s_watchAddr) { extern void Crash_SetWatch(uint32_t); Crash_SetWatch(s_watchAddr); }
    if (!entry) FATAL("boot failed");
    Crash_StartWatchdog();
    if (s_profStart >= 0) { extern void Crash_StartProfiler(int, int); Crash_StartProfiler(s_profStart, s_profDur); }
    if (s_testCrash)
    {
        // --test-crash: a write to an unmapped address, the way a real crash happens
        LOG_INFO("--test-crash: crashing on purpose");
        *(volatile int*)(uintptr_t)8 = 1;
    }
    if (s_testCrashAfter > 0)
        std::thread([] {
            Platform_SleepMs(s_testCrashAfter * 1000);
            LOG_INFO("--test-crash-after: crashing on purpose");
            *(volatile int*)(uintptr_t)8 = 1;
        }).detach();
    Threads_RunMain(entry);
}

// --play: the hub plays the game --data names at once and closes with it (ui/launcher.cpp, which
// reads it; defined here because the Android app builds no launcher)
bool g_hubPlay = false;

#ifdef __ANDROID__
// (Android: the app calls this on its game thread, platform/android/jni.cpp NativeLibrary.runGame)
int RecompArch_Main(int argc, char** argv)
#else
int main(int argc, char** argv)
#endif
{
    Platform_Init(argc, argv);
    // --console: the log in a console too (the program is a windowed one without a command
    // prompt; developers who want to watch it live ask for one)
    for (int i = 1; i < argc; i++)
        if (std::string(argv[i]) == "--console") Platform_OpenConsole();
    // --hidden: a run nobody should see or hear (the probe after a game's first build,
    // tools/new_game.py): set before the settings are read, which it changes for itself
    // (config.h g_hiddenRun); no sound (the window: platform/*/window.cpp)
    for (int i = 1; i < argc; i++)
        if (std::string(argv[i]) == "--hidden")
        {
            g_hiddenRun = true;
            g_noMessageBox = true;
            extern bool g_audioMute;
            g_audioMute = true;
        }
    // packaging: fill the shader cache that ships with the exe (no window, no game data)
    if (argc == 3 && std::string(argv[1]) == "--precompile-shaders")
    {
        extern int Renderer_PrecompileShaders(const std::string& dir);
        return Renderer_PrecompileShaders(argv[2]) ? 1 : 0;
    }
    std::string root = Platform_UserDir().string();   // the exe directory on Windows
    // before the log is opened: an earlier session that ended without a clean exit gets its
    // crash report from its log (crash_report.h)
    CrashReport_SessionStart(Platform_UserDir());
    // --log <file>: this run's log goes there instead (a probe run while the launcher is open,
    // tools/new_game.py --probe, keeps the launcher's log intact); its reports copy that log
    // The hub (no game on the command line: it shows the launcher and plays games in a process
    // of their own, ui/hub_game.h) keeps <name>-hub.log, so the game's <name>.log, which crash
    // reports and test scripts read, is the game's alone.
    bool runsGame = false;
    for (int i = 1; i < argc; i++)
    {
        std::string a = argv[i];
        runsGame |= a == "--skip-launcher" || a == "--hub-child" || a == "--tas" || a == "--fifo-play";
    }
    std::string logPath = root + "/" + AppInfo::kName + (runsGame ? ".log" : "-hub.log");
    for (int i = 1; i + 1 < argc; i++)
        if (std::string(argv[i]) == "--log") logPath = argv[i + 1];
    CrashReport_SetLogPath(logPath);
    Log_Open(logPath.c_str());
    // the hub: games installed in games/ that have no recipe here play as experimental games
    LocalGames_SetHubDir(Platform_UserDir());
    // test aid: --send-report <report folder> ["note"] sends it as the launcher's Send does
    // (report_send.h), then exits: 0 when it was sent
    if (argc >= 3 && std::string(argv[1]) == "--send-report")
    {
        std::string result;
        bool ok = ReportSend_Send(argv[2], argc >= 4 ? argv[3] : "", result);
        LOG_INFO("--send-report: {}", result);
        fprintf(stderr, "%s\n", result.c_str());
        Platform_ExitProcess(ok ? 0 : 1);
    }
    Config_Load(root + "/config.ini");
    // game titles from GameTDB's lists, in the language set (install/title_db.h; before the
    // experimental games are named from them)
    TitleDb_Setup(g_config.language, Platform_UserDir());
    std::string dataDir = g_config.dataDir, isoPath = g_config.isoPath;
    // the game folder remembered in config.ini may be gone (folder moved or copied with an
    // older config.ini that stored an absolute path, game removed): forget it, so the
    // installed games next to the exe are found as on a first start
    if (!dataDir.empty() && Release_InstalledId(dataDir).empty())
    {
        LOG_WARN("config.ini data = {} has no game data; ignoring it", dataDir);
        dataDir.clear();
    }
    // a game this program doesn't play (another game's program saved its folder in a shared
    // config.ini, e.g. two standalone programs in one folder): forget it too
    if (!dataDir.empty() && !Release_Find(Release_InstalledId(dataDir)))
    {
        LOG_WARN("config.ini data = {} is a game this program doesn't play; ignoring it", dataDir);
        dataDir.clear();
    }
    uint32_t watchAddr = 0;
    int profStart = -1, profDur = 0;
    std::string nandDir;   // --nand: separate save data (test runs)
    // command line overrides for this run only (never written to config.ini)
    bool fps60 = false, singleCore = false, skipLauncher = false, hubChild = false;
    int scaleOverride = 0;
    for (int i = 1; i < argc; i++)
    {
        std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) dataDir = argv[++i];
        else if (a == "--iso" && i + 1 < argc) isoPath = argv[++i];
        else if (a == "--verbose") g_logLevel = 0;
        else if (a == "--60fps") fps60 = true;
        else if (a == "--profile" && i + 2 < argc) { profStart = atoi(argv[++i]); profDur = atoi(argv[++i]); }
        else if (a == "--dump-audio") { extern FILE* g_audioDump; g_audioDump = fopen("audio_dump.raw", "wb"); }
        else if (a == "--shots-start" && i + 1 < argc) { extern uint32_t g_screenshotStart; g_screenshotStart = (uint32_t)atoi(argv[++i]); }
        else if (a == "--dbg-nodepth") { extern int g_dbgNoDepth; g_dbgNoDepth = 1; }
        else if (a == "--dbg-nocull") { extern int g_dbgNoCull; g_dbgNoCull = 1; }
        else if (a == "--watch" && i + 1 < argc) watchAddr = (uint32_t)strtoul(argv[++i], nullptr, 16);
        else if (a == "--capture" && i + 1 < argc) { extern uint32_t g_captureFrame; g_captureFrame = (uint32_t)atoi(argv[++i]); }
        else if (a == "--nobox") g_noMessageBox = true;
        else if (a == "--hidden") {}   // (read above, before the settings)
        else if (a == "--test-crash") s_testCrash = true;   // crashes after boot: tests the crash reports
        // crashes N seconds into the game (from another thread): a report with the game's
        // call chain in it, to check the reports' function names
        else if (a == "--test-crash-after" && i + 1 < argc) s_testCrashAfter = atoi(argv[++i]);
        else if (a == "--profile-gx") { extern bool g_profileGX; g_profileGX = true; }
        else if (a == "--single-core") singleCore = true;
        else if (a == "--skip-launcher") skipLauncher = true;
        // the hub plays the game --data names at once and closes with it (ui/launcher.cpp)
        else if (a == "--play") g_hubPlay = true;
        // played for the hub, which stays open beside it and talks to it (hub_link.h)
        // (no error boxes there: a crash or fatal error ends the game process at once and the
        // hub, which saw it end, offers the report it wrote. A box from the game process could
        // sit unseen behind the hub's window, the game frozen until it was answered, and
        // nothing offered to send)
        else if (a == "--hub-child") { hubChild = true; skipLauncher = true; g_noMessageBox = true; }
        // render inside the hub's window, through textures shared with it (platform/embed.h); our
        // fullscreen and keep-on-top requests go to the hub. If the hub's block isn't there, the
        // game plays in a window of its own.
        else if (a == "--embed" && i + 1 < argc)
        {
            EmbedShared* block = nullptr;
            std::string name = argv[++i];
            if (Embed_Open(name, &block)) LOG_INFO("hub: drawing into the hub's window through shared textures ({})", name);
        }
        else if (a == "--dump-textures") { extern bool g_dumpTextures; g_dumpTextures = true; }
        else if (a == "--autopress") { extern bool g_autoPress; g_autoPress = true; }
        else if (a == "--input-script" && i + 1 < argc) { extern void Gamepad_LoadScript(const char*); Gamepad_LoadScript(argv[++i]); }
        else if (a == "--tas" && i + 1 < argc) { extern void Tas_Load(const char*); Tas_Load(argv[++i]); }
        else if (a == "--telemetry" && i + 1 < argc) { extern void Tas_SetTelemetry(const char*); Tas_SetTelemetry(argv[++i]); }
        else if (a == "--tas-out" && i + 1 < argc) { extern void Tas_SetOutDir(const char*); Tas_SetOutDir(argv[++i]); }
        else if (a == "--nand" && i + 1 < argc) nandDir = argv[++i];
        else if (a == "--log" && i + 1 < argc) i++;   // (read before the log was opened)
        else if (a == "--mods" && i + 1 < argc) Mods_SetDirOverride(argv[++i]);
        else if (a == "--mute") { extern bool g_audioMute; g_audioMute = true; }
        else if (a == "--scale" && i + 1 < argc) scaleOverride = std::clamp(atoi(argv[++i]), 1, 8);
        else if (a == "--shots" && i + 1 < argc) { extern int g_screenshotEvery; g_screenshotEvery = atoi(argv[++i]); }
        // FIFO recordings (gx/fifo_record.h): one made by itself from a frame on, for a number
        // of frames; or one played back in place of the game (how many times; as fast as it can)
        else if (a == "--fifo-record" && i + 3 < argc)
        {
            std::string file = argv[++i];
            int start = atoi(argv[++i]);
            FifoRec_StartAt(file, start, std::max(1, atoi(argv[++i])));
        }
        else if (a == "--fifo-play" && i + 1 < argc) s_fifoPlay = argv[++i];
        else if (a == "--fifo-loops" && i + 1 < argc) s_fifoLoops = atoi(argv[++i]);
        else if (a == "--fifo-fast") s_fifoFast = true;
    }
    if (!s_fifoPlay.empty())
    {
        // no game: RAM and the renderer, fed from the recording (in the window's thread setup)
        g_videoConfig.internalScale = scaleOverride ? scaleOverride : g_config.internalScale;
        g_videoConfig.windowWidth = g_config.windowWidth;
        g_videoConfig.windowHeight = g_config.windowHeight;
        g_videoConfig.fullscreen = g_config.fullscreen;
        g_videoConfig.vsync = g_config.vsync;
        Video_TakeDisplaySettings(g_config);
        { extern bool g_gpuThread; g_gpuThread = false; }   // (the player is the GP's only source)
        Platform_RunGame(PlayFifo);
    }
    if (isoPath.empty())
    {
        // any disc image in game/ next to the exe or the repo root
        for (std::string b : { root, root + "/.." })
        {
            std::error_code ec;
            for (auto& e : std::filesystem::directory_iterator(std::filesystem::path(b) / "game", ec))
            {
                auto ext = e.path().extension().string();
                if (ext == ".iso" || ext == ".ISO") { isoPath = e.path().string(); break; }
            }
            if (!isoPath.empty()) break;
        }
    }

    // installs go to game/<game ID>/ next to the exe (or the repo's game/ when running from
    // out/), one folder per release, so several games can be installed side by side; the
    // hub puts them in each game's own folder instead, games/<game>/game/<ID>/ (game_folder.h)
    std::filesystem::path gameDir = std::filesystem::path(root) / "game";
    if (!std::filesystem::exists(gameDir) && std::filesystem::exists(std::filesystem::path(root) / ".." / "game"))
        gameDir = std::filesystem::weakly_canonical(std::filesystem::path(root) / ".." / "game");
    std::filesystem::path installDest = gameDir;
    // no game is preselected: with --data or config.ini's data (the launcher remembers the
    // last game played there) that one, else the only installed game; with several the
    // launcher asks
    if (dataDir.empty())
    {
        std::vector<std::filesystem::path> installs = GameFolder_FindInstalls(gameDir);
        if (installs.size() == 1) dataDir = installs[0].string();
    }

    // Launcher on every start (settings, install / repair the game data); TAS runs,
    // --skip-launcher (test scripts) and restarts from the in-game settings go straight to
    // the game. --nobox only suppresses message boxes and dialogs.
    extern bool Tas_Active();
    if (!Tas_Active() && !skipLauncher)
    {
        extern bool Launcher_Run(std::string& dataDir, const std::string& isoPath, const std::filesystem::path& installDest);
        if (!Launcher_Run(dataDir, isoPath, installDest))
        {
            // the hub was closed: a clean exit (without this its session marker stayed, and the
            // next start reported every normal close as "ended without a clean exit"). Through
            // Platform_ExitProcess, as the game ends, not a return from main: that ran the
            // program's global destructors (mutexes, lists, the log) while its own threads
            // (the Wii Remote manager, the adapter, DSU, hotkeys, the hub link) still used them,
            // a crash at exit (Dec 5 bug scan). ExitProcess / _exit end the other threads first.
            CrashReport_SessionEnd();
            Platform_ExitProcess(0);
        }
    }

    if (dataDir.empty())
    {
        // no launcher (restart, --skip-launcher) and no single installed game
        if (GameFolder_FindInstalls(gameDir).size() > 1)
            FATAL("Several games are installed: start normally and pick one in the launcher, or pass --data <game folder>.");
        if (g_noMessageBox)
            FATAL("Game data not installed. Start the game once normally to install it from your disc image, "
                  "or run recomparch_install <disc image> (see README).");
        extern bool InstallUI_Run(const std::filesystem::path&, const std::string&, const std::string&, std::filesystem::path&,
                                  bool);
        std::filesystem::path installed;
        if (!InstallUI_Run(installDest, isoPath, "", installed, true)) Platform_ExitProcess(1);   // (as above)
        dataDir = installed.string();
    }

    std::string gameId = Release_InstalledId(dataDir);
    const GameRelease* release = Release_Find(gameId);
    // the hub: this game's own settings (its folder's config.ini), before they are used
    if (release && release->gameInfo) GameFolder_UseSettings(*release->gameInfo);
    g_cfgFrameRate = fps60 ? 60 : g_config.frameRate;
    { extern bool g_gpuThread; g_gpuThread = g_config.gpuThread && !singleCore; }
    // what Dolphin's settings say this game needs (dolphin_flags.h): logged, so a crash
    // report shows it; single-core is acted on (Dolphin runs those games with the GPU on
    // the CPU thread because they depend on the two staying in step), and so are EFB copies
    // to RAM and EFB format changes
    Video_ApplyGameSettings(gameId);
    if (uint32_t df = DolphinFlags_For(gameId))
    {
        LOG_INFO("Dolphin's settings for {}: needs {}", gameId, DolphinFlags_Describe(df));
        g_mmuGame = g_mmuDolphin = (df & DF_MMU) != 0;
        g_lowDcbz = (df & DF_LOW_DCBZ) != 0;   // (the interpreter's; the recompiled code has it built in)   // its code translates addresses (cpu/cpu.cpp ppc_mmu_translate)
        extern bool g_gpuThread;
        if ((df & DF_SINGLE_CORE) && g_gpuThread)
        {
            g_gpuThread = false;
            LOG_INFO("GX: running on the CPU thread (single core, as Dolphin runs this game)");
        }
    }
    // The DSP emulated at the instruction level, running the game's own microcode
    // (audio/dsp_lle): the games Dolphin runs with DSPHLE = False (DF_DSP_LLE), whose microcode
    // our high-level audio doesn't know. Test aid: RECOMP_DSP_LLE=1 / 0 for any game.
    {
        extern bool g_dspLleWanted;   // (hw/dsp.cpp: started on the DSP's first use)
        g_dspLleWanted = (DolphinFlags_For(gameId) & DF_DSP_LLE) != 0;
        // the fully native mode runs the DSP's own code, recompiled (audio/dsp_lle/aot), not the
        // high-level versions of some microcodes
        if (g_config.fullyNative) g_dspLleWanted = true;
        if (const char* e = getenv("RECOMP_DSP_LLE")) g_dspLleWanted = *e == '1';
    }
    g_videoConfig.internalScale = scaleOverride ? scaleOverride : g_config.internalScale;
    g_videoConfig.windowWidth = g_config.windowWidth;
    g_videoConfig.windowHeight = g_config.windowHeight;
    g_videoConfig.fullscreen = g_config.fullscreen;
    g_videoConfig.vsync = g_config.vsync;
    Video_TakeDisplaySettings(g_config);   // (widescreen, aspect ratio, crop, ...)
    LOG_INFO("{} starting; data={} iso={} fps={} scale={}", AppInfo::kName, dataDir, isoPath, g_cfgFrameRate, g_videoConfig.internalScale);
    // a game of another core (Xbox 360, Xbox): its own program takes over from here
    if (const GameRelease* rel = release; rel && Game_IsExternal(rel->gameInfo))
    {
        std::string error;
        CrashReport_SessionEnd();   // this program's part ends here (the other one has its own log)
        External_Run(*rel, dataDir, hubChild, error);
        FATAL("Cannot start the game: {}", error);
    }
    {
        std::string error;
        if (!Region_Select(gameId, error)) FATAL("Cannot start the game: {}", error);
        CrashReport_SetGame(Region_Current(), dataDir);
    }
    Mods_SetLoaded(Mods_Scan(Mods_Roots(g_config.modsDir), g_config.mods, gameId));
    // files the mods patch (rather than replace) are made once and kept here
    Mods_SetCacheDir(GameFolder_Current() / "mod_cache" / gameId);
    Gecko_Init(gameId, dataDir);   // gecko/<game ID>.ini/.txt/.gct next to the exe, if any
    { extern void SettingsUI_SetRelease(const std::string&, const std::string&); SettingsUI_SetRelease(gameId, dataDir); }
    s_dataDir = dataDir;
    s_isoPath = isoPath;
    // saves: the game's own folder in the hub (games/<game>/nand), else next to the exe
    s_nand = nandDir.empty() ? (GameFolder_Current() / "nand").string() : nandDir;
    s_watchAddr = watchAddr;
    s_profStart = profStart;
    s_profDur = profDur;
    // (a hidden run takes no hotkeys: nobody is playing it)
    if (!g_hiddenRun) { extern void Hotkeys_Start(const std::string&); Hotkeys_Start(gameId); }   // input/hotkeys.h
    if (hubChild) { extern void HubLink_Start(); HubLink_Start(); }
#ifdef __ANDROID__
    { extern void HubLink_Init(); HubLink_Init(); }   // (the app's game menu changes settings: hub_link.h)
#endif
    // the GameCube Controller Adapter for Wii U, if one is (or gets) plugged in (input/gc_adapter.h)
    // (not in a hidden run: the adapter stays the hub's / the player's)
    if (!g_hiddenRun) { extern void GcAdapter_Start(); GcAdapter_Start(); }
    // DSU motion servers, if on (input/dsu_client.h)
    { void DsuClient_Configure(bool, const std::string&); DsuClient_Configure(g_config.dsuEnabled, g_config.dsuServers); }
    Platform_RunGame(RunGame);
}
