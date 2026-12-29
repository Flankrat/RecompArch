// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: starts PPSSPP's parts as one PSP and hands out what it shows and plays (psp_base.h).
// How a program is booted and run frame by frame follows PPSSPP's headless/Headless.cpp (RunAutoTest,
// main; GPL-2.0-or-later, commit 06d5847da382336dc93a73b5e5adcd23de2f305d).
#include "psp_base.h"
#include "compiled.h"
#include "game_folder.h"
#include "open_files.h"
#include "save_files.h"
#include "save_keys.h"

#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "Common/File/FileUtil.h"
#include "Common/File/VFS/DirectoryReader.h"
#include "Common/File/VFS/VFS.h"
#include "Common/Log/LogManager.h"
#include "Common/System/NativeApp.h"
#include "Common/System/Request.h"
#include "Common/System/System.h"
#include "Common/Thread/ThreadManager.h"
#include "Common/Thread/ThreadUtil.h"
#include "Common/CPUDetect.h"
#include "Common/TimeUtil.h"
#include "Core/Config.h"
#include "Core/ConfigValues.h"
#include "Core/Core.h"
#include "Core/CoreParameter.h"
#include "Core/CoreTiming.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/HLE/sceDisplay.h"
#include "Core/HLE/sceRtc.h"
#include "Core/HLE/sceUtility.h"
#include "Core/HW/Display.h"
#include "Core/MIPS/MIPS.h"
#include "Core/System.h"
#include "GPU/Common/GPUDebugInterface.h"
#include "GPU/GPUCommon.h"

// ---- what PPSSPP asks of the program it lives in

static std::mutex g_soundLock;
static std::vector<int16_t> g_sound;        // pairs
static const size_t SOUND_MOST = 2 * 44100; // a second: a caller that never asks doesn't fill the memory

int64_t System_GetPropertyInt(SystemProperty prop) { return prop == SYSPROP_AUDIO_SAMPLE_RATE ? 44100 : prop == SYSPROP_SYSTEMVERSION ? 31 : -1; }
float System_GetPropertyFloat(SystemProperty) { return -1.0f; }
bool System_GetPropertyBool(SystemProperty) { return false; }    // (and no code made while playing)
std::string System_GetProperty(SystemProperty) { return ""; }
std::vector<std::string> System_GetPropertyStringVec(SystemProperty) { return {}; }
void System_Notify(SystemNotification) {}
void System_PostUIMessage(UIMessage, std::string_view) {}
void System_RunOnMainThread(std::function<void()>) {}
void System_LaunchUrl(LaunchUrlType, std::string_view) {}
void System_AskForPermission(SystemPermission) {}
PermissionStatus System_GetPermissionStatus(SystemPermission) { return PERMISSION_STATUS_GRANTED; }
std::vector<std::string> System_GetCameraDeviceList() { return {}; }
bool System_AudioRecordingIsAvailable() { return false; }
bool System_AudioRecordingState() { return false; }
bool System_MakeRequest(SystemRequestType, int, const std::string &, const std::string &, int64_t, int64_t) { return false; }
void System_AudioGetDebugStats(char *buf, size_t size) { if (buf && size) buf[0] = 0; }
void System_AudioClear() { std::lock_guard<std::mutex> guard(g_soundLock); g_sound.clear(); }
void System_AudioPushSamples(const int32_t *audio, int pairs, float volume)
{
    std::lock_guard<std::mutex> guard(g_soundLock);
    if (g_sound.size() + 2 * (size_t)pairs > SOUND_MOST) return;
    for (int i = 0; i < 2 * pairs; i++)
    {
        const float v = (float)audio[i] * volume;
        g_sound.push_back((int16_t)(v > 32767.0f ? 32767.0f : v < -32768.0f ? -32768.0f : v));
    }
}
void NativeFrame(GraphicsContext *) {}
void NativeResized() {}
bool NativeSaveSecret(std::string_view, std::string_view) { return false; }
std::string NativeLoadSecret(std::string_view) { return ""; }

// ---- the interface

static bool g_running;
static uint32_t g_down;
static int g_end;
static std::string g_why;

static void settings(const PspBaseGame *game, const std::string &stick)
{
    g_Config.Init();
    g_Config.RestoreDefaults(RestoreSettingsBits::SETTINGS | RestoreSettingsBits::CONTROLS | RestoreSettingsBits::RECENT, false);
    g_Config.bEnableLogging = game->log != 0;
    g_Config.bFirstRun = false;
    g_Config.bEnableSound = true;
    g_Config.iGameVolume = VOLUMEHI_FULL;
    g_Config.iReverbVolume = VOLUMEHI_FULL;
    g_Config.bSoftwareRendering = true;
    g_Config.iInternalResolution = 1;
    // Secure saves are encrypted as on a PSP only with the player's key file (save_keys.h); without one they stay plain
    psp_save_keys::set_file(game->key_file ? game->key_file : "");
    g_Config.bEncryptSave = psp_save_keys::on();
    g_Config.sReportHost.clear();
    g_Config.bAutoSaveSymbolMap = false;
    g_Config.iDumpFileTypes = 0;
    g_Config.bMemStickInserted = true;
    g_Config.iMemStickSizeGB = 16;
    g_Config.bEnableWlan = false;
    g_Config.bIgnoreBadMemAccess = false;   // (a program that uses memory that isn't there stops, as on a PSP, and says so)
    g_Config.iFirmwareVersion = PSP_DEFAULT_FIRMWARE;
    g_Config.iPSPModel = PSP_MODEL_SLIM;
    g_Config.iLanguage = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
    g_Config.iButtonPreference = PSP_SYSTEMPARAM_BUTTON_CROSS;
    g_Config.iLockParentalLevel = 9;
    g_Config.sNickName = "PSP";
    g_Config.memStickDirectory = Path(stick);
    g_Config.internalDataDirectory.clear();
    CreateSysDirectories();
}

// What the marks at the start of a file say about it, before PPSSPP is asked. Only marks are read. "": nothing
static std::string refused_by_its_marks(const Path &path)
{
    static const char ENCRYPTED[] = "This program is encrypted. RecompArch can only use games whose program is not encrypted.";
    static const char ARCHIVE[] = "This is an archive. Unpack it and choose the game file inside.";
    FILE *f = File::OpenCFile(path, "rb");
    if (!f) return "";
    const auto word = [f](uint32_t at) {
        uint8_t b[4] = {};
        return fseek(f, (long)at, SEEK_SET) == 0 && fread(b, 1, 4, f) == 4 ? (uint32_t)(b[0] | b[1] << 8 | b[2] << 16) | (uint32_t)b[3] << 24 : 0u;
    };
    const uint32_t first = word(0);
    uint32_t at = 0;
    std::string says;
    if (first == 0x04034B50 || first == 0x21726152 || first == 0xAFBC7A37) says = ARCHIVE;     // zip, rar, 7z
    if (first == 0x50425000)            // a package: its program, and what it may hold beside it
    {
        const uint32_t beside = word(word(0x24));
        if (beside == 0x4D55504E) says = ENCRYPTED;                                              // "NPUM": an encrypted disc
        if (beside == 0x53495350) says = "This is a PlayStation 1 game, not one for the PSP.";    // "PSIS"
        at = word(0x20);
    }
    if (word(at) == 0x4543537E) at += word(at + 4);     // "~SCE": a header in front of the header
    if (says.empty() && word(at) == 0x5053507E && word(at + 0x150) != 0x464C457F) says = ENCRYPTED;     // "~PSP", and no plain program behind it
    fclose(f);
    return says;
}

// What PPSSPP says when it can't start something is meant for its own users and developers. This is for ours
static std::string for_the_player(const std::string &said)
{
    static const struct { const char *part, *instead; } list[] = {
        { "This program is encrypted", nullptr },       // (our own words, plain_module.inc)
        { "PlayStation 1 or 2", "This is a game for the PlayStation 1 or 2, not for the PSP." },
        { "PS1", "This is a PlayStation 1 game, not one for the PSP." },
        { "PSX", "This is a PlayStation 1 game, not one for the PSP." },
        { "CD - likely", "This is a PlayStation 1 game, not one for the PSP." },
        { "PS2", "This is a game for another PlayStation, not for the PSP." },
        { "PS3", "This is a game for another PlayStation, not for the PSP." },
        { "UMD Video", "This is a film disc (UMD Video), not a game." },
        { "UMD Music", "This is a music disc (UMD Music), not a game." },
        { "RAR", "This is an archive. Unpack it and choose the game file inside." },
        { "ZIP", "This is an archive. Unpack it and choose the game file inside." },
        { "7z", "This is an archive. Unpack it and choose the game file inside." },
        { "saved state", "This is a saved state of an emulator, not a game." },
        { "save data", "This is a save, not a game." },
        { "version too high", "This disc image is compressed in a way RecompArch doesn't know." },
        { "doesn't exist", "The game's file isn't there, or it can't be read." },
        { "not readable", "The game's file isn't there, or it can't be read." },
        { "Could not find executable", "The game's program isn't there, or it can't be read." },
        { "truncated", "The game's file is damaged or not complete." },
        { "too small", "The game's file is damaged or not complete." },
        { "corrupt", "The game's file is damaged or not complete." },
        { "Invalid PBP", "The game's file is damaged or not complete." },
        { "Bad module info", "The game's file is damaged or not complete." },
        { "Failed to read", "The game's file is damaged or not complete." },
        { "Memory init", "There isn't enough memory to start the PSP." },
        { "Failed initializing", "There isn't enough memory to start the PSP." },
    };
    for (const auto &entry : list)
    {
        const size_t at = said.find(entry.part);
        if (at != std::string::npos) return entry.instead ? entry.instead : said.substr(at);
    }
    return "This isn't a PSP game that RecompArch can start.";
}

int psp_base_start(const PspBaseGame *game, char *error, int error_size)
{
    const auto fail = [&](const std::string &text) { snprintf(error, (size_t)error_size, "%s", text.c_str()); return 0; };
    if (g_running) return fail("A PSP game is already running.");
    const std::string refused = refused_by_its_marks(Path(std::string(game->program)));
    if (!refused.empty()) return fail(refused);
    const std::string stick = psp_saves::make_stick(game->memory_stick ? game->memory_stick : "");
    if (stick.empty())
        return fail("The folder for the PSP's memory stick can't be written to, so nothing could be saved: " + std::string(game->memory_stick ? game->memory_stick : ""));
    const psp_saves::Stick opened = psp_saves::open_stick(stick);
    if (opened == psp_saves::Stick::InUse)
        return fail("Another PSP game is running with this memory stick. Close it first: two at once would spoil each other's saves.");
    if (opened == psp_saves::Stick::Waiting)
        return fail("A save of the last session is still waiting: its files couldn't be put in their place. If another program holds them, close it and start the game again. "
                    "If it can't be finished at the next start either, its files are put aside in PSP/SYSTEM/RECOMPARCH_UNFINISHED and the game starts.");
    psp_files::start(stick);
    if (opened == psp_saves::Stick::PutAside)       // (the player has been told at the last start; this goes to the console window)
        fprintf(stderr, "PSP: a save of an earlier session couldn't be finished; its files are in %s/PSP/SYSTEM/RECOMPARCH_UNFINISHED. That save may be part new, part old.\n", stick.c_str());
    static bool once;
    if (!once)
    {
        once = true;
        SetCurrentThreadName("PSP");
        TimeInit();
        g_threadManager.Init(cpu_info.num_cores, cpu_info.logical_cpu_count);
        if (game->data && *game->data) g_VFS.Register("", new DirectoryReader(Path(std::string(game->data))));
    }
    settings(game, stick);
    g_logManager.Init(&g_Config.bEnableLogging);
    g_logManager.EnableOutput(LogOutput::Printf, game->log != 0);

    CoreParameter core;
    core.cpuCore = CPUCore::INTERPRETER;
    core.gpuCore = GPUCORE_SOFTWARE;
    core.enableSound = true;
    core.fileToStart = Path(std::string(game->program));
    recomp_psp_set_folder(game->folder ? game->folder : "", core.fileToStart, game->whole_folder != 0, game->also ? game->also : "");
    core.headLess = true;
    core.loadGameConfigs = false;
    core.renderScaleFactor = 1;
    core.renderWidth = core.pixelWidth = 480;
    core.renderHeight = core.pixelHeight = 272;
    core.fastForward = true;                // (the caller sets the pace)
    std::string why;
    const auto not_started = [&](const std::string &text) { psp_compiled::end(); psp_saves::close_stick(); return fail(text); };
    psp_compiled::begin((const PspLibrary *)game->code, game->interpret ? psp_compiled::Use::Interpret : psp_compiled::Use::Compiled);
    if (!PSP_InitStart(core)) return not_started("The PSP program can't be started.");
    while (PSP_InitUpdate(&why) == BootState::Booting) sleep_ms(1, "psp start");
    if (!PSP_IsInited())
    {
        if (game->log) printf("PPSSPP: %s\n", why.c_str());
        return not_started(for_the_player(why));
    }
    if (game->clock) RtcSetBaseTime((int32_t)game->clock);      // (nothing of the program has run yet)
    if (gpu) gpu->BeginHostFrame(g_Config.GetDisplayLayoutConfig(DeviceOrientation::Landscape));
    coreState = CORE_RUNNING_CPU;
    g_down = 0;
    g_end = PSP_BASE_PLAYING;
    g_why.clear();
    Core_ResetException();
    g_running = true;
    return 1;
}

// The console has stopped: because the program is through, or because it did something impossible?
static void note_end()
{
    char text[200];
    const MIPSExceptionInfo &e = Core_GetExceptionInfo();
    if (coreState == CORE_POWERDOWN)
    {
        g_end = PSP_BASE_ENDED;
        g_why = "The game has ended.";
        return;
    }
    g_end = PSP_BASE_STOPPED;
    if (coreState == CORE_RUNTIME_ERROR) snprintf(text, sizeof text, "The game stopped: it tried to go on with another program that can't be started.");
    else if (e.type == MIPSExceptionType::MEMORY) snprintf(text, sizeof text, e.pc ? "The game stopped because of an error: it used memory that doesn't exist (%08x, at %08x)."
                                                                            : "The game stopped because of an error: it used memory that doesn't exist (%08x).", e.address, e.pc);
    else if (e.type == MIPSExceptionType::BREAK) snprintf(text, sizeof text, "The game stopped itself because of an error (break at %08x).", e.pc);
    else if (e.type == MIPSExceptionType::BAD_EXEC_ADDR && e.exec_type == ExecExceptionType::ILLEGAL)
        snprintf(text, sizeof text, "The game stopped because of an error: an instruction the PSP doesn't have (at %08x).", e.address);
    else if (e.type == MIPSExceptionType::BAD_EXEC_ADDR) snprintf(text, sizeof text, "The game stopped because of an error: it went on at a place where no program is (%08x).", e.address);
    else snprintf(text, sizeof text, "The game stopped because of an error.");
    g_why = text;
}

int psp_base_end(char *why, int why_size)
{
    if (why && why_size > 0) snprintf(why, (size_t)why_size, "%s", g_why.c_str());
    return g_end;
}

int psp_base_notice(char *text, int size)
{
    std::string said;
    bool warning = false;
    if (!psp_files::tell(said, warning)) return 0;
    snprintf(text, (size_t)size, "%s", said.c_str());
    return warning ? 2 : 1;
}

int psp_base_frame(void)
{
    if (!g_running || g_end) return 0;
    // one screen refresh of console time, whether the program shows a new picture in it or not
    const int refreshes = __DisplayGetNumVblanks();
    while (__DisplayGetNumVblanks() == refreshes)
    {
        PSP_RunLoopFor((int)usToCycles(1000));
        if (coreState == CORE_NEXTFRAME)
        {
            coreState = CORE_RUNNING_CPU;
            if (gpu)
            {
                gpu->EndHostFrame();
                gpu->BeginHostFrame(g_Config.GetDisplayLayoutConfig(DeviceOrientation::Landscape));
            }
        }
        if (coreState != CORE_RUNNING_CPU)
        {
            note_end();
            return 0;
        }
    }
    psp_files::tick();
    return 1;
}

int psp_base_picture(uint32_t *pixels)
{
    if (!g_running || !gpu) return 0;
    GPUDebugBuffer shown;
    if (!gpu->GetCurrentFramebuffer(shown, GPU_DBG_FRAMEBUF_DISPLAY) || !shown.GetData()) return 0;
    const u32 stride = shown.GetStride(), height = shown.GetHeight();
    memset(pixels, 0, 480 * 272 * 4);
    if (shown.GetFormat() == GPU_DBG_FORMAT_8888)       // (what nearly every program shows, every frame)
    {
        for (u32 y = 0; y < 272 && y < height; y++)
        {
            const u8 *from = shown.GetData() + 4 * (size_t)stride * (shown.GetFlipped() ? height - 1 - y : y);
            uint32_t *to = pixels + 480 * y;
            for (u32 x = 0; x < 480 && x < stride; x++) to[x] = from[4 * x + 2] | from[4 * x + 1] << 8 | from[4 * x] << 16;
        }
        return 1;
    }
    for (u32 y = 0; y < 272 && y < height; y++)
        for (u32 x = 0; x < 480 && x < stride; x++)
        {
            const u32 row = shown.GetFlipped() ? height - 1 - y : y;
            u32 r, g, b;
            const u8 *data = shown.GetData();
            const u32 at = row * stride + x;
            u16 v = 0;
            if (shown.GetFormat() != GPU_DBG_FORMAT_8888) memcpy(&v, data + 2 * at, 2);
            switch (shown.GetFormat())
            {
            case GPU_DBG_FORMAT_565: r = (v & 31) * 255 / 31; g = (v >> 5 & 63) * 255 / 63; b = (v >> 11) * 255 / 31; break;
            case GPU_DBG_FORMAT_5551: r = (v & 31) * 255 / 31; g = (v >> 5 & 31) * 255 / 31; b = (v >> 10 & 31) * 255 / 31; break;
            case GPU_DBG_FORMAT_4444: r = (v & 15) * 17; g = (v >> 4 & 15) * 17; b = (v >> 8 & 15) * 17; break;
            default: r = data[4 * at]; g = data[4 * at + 1]; b = data[4 * at + 2]; break;
            }
            pixels[480 * y + x] = b | g << 8 | r << 16;
        }
    return 1;
}

int psp_base_sound(int16_t *pairs, int most)
{
    std::lock_guard<std::mutex> guard(g_soundLock);
    const size_t n = g_sound.size() / 2 < (size_t)most ? g_sound.size() / 2 : (size_t)most;
    memcpy(pairs, g_sound.data(), n * 4);
    g_sound.erase(g_sound.begin(), g_sound.begin() + (std::ptrdiff_t)(2 * n));
    return (int)n;
}

void psp_base_buttons(uint32_t down, float x, float y)
{
    if (!g_running) return;
    __CtrlUpdateButtons(down & ~g_down, g_down & ~down);
    __CtrlSetAnalogXY(0, x, y);
    g_down = down;
}

void psp_base_counts(PspBaseCounts *counts)
{
    const psp_compiled::Counts c = psp_compiled::counts();
    *counts = { c.compiled_cycles, c.interpreted_cycles, c.interpreted, c.replaced, c.system_calls, c.modules, c.modules_compiled };
}

int psp_base_missed(const char *file)
{
    std::set<std::string> lines;
    char line[64];
    const Path path{ std::string(file) };
    if (FILE *f = File::OpenCFile(path, "r"))
    {
        while (fgets(line, sizeof line, f))
        {
            line[strcspn(line, "\r\n")] = 0;
            if (line[0]) lines.insert(line);
        }
        fclose(f);
    }
    const size_t before = lines.size();
    for (const std::string &text : psp_compiled::missed()) lines.insert(text);
    if (lines.size() == before) return (int)before;
    FILE *f = File::OpenCFile(path, "w");
    if (!f) return (int)before;
    for (const std::string &text : lines) fprintf(f, "%s\n", text.c_str());
    fclose(f);
    return (int)lines.size();
}

uint64_t psp_base_time(void) { return g_running ? CoreTiming::GetGlobalTimeUs() : 0; }

void psp_base_stop(void)
{
    if (!g_running) return;
    // A file the game is writing is finished first: up to two seconds, on a console nobody sees or hears any more
    const double begin = time_now_d();
    psp_files::hurry(2000);
    psp_saves::hurry();
    while (psp_files::writing() && time_now_d() - begin < 2.0 && psp_base_frame())
    {
        std::lock_guard<std::mutex> guard(g_soundLock);
        g_sound.clear();
    }
    psp_files::stopping(g_end == PSP_BASE_ENDED);       // (what is still open is closed now)
    if (gpu) gpu->EndHostFrame();
    PSP_Shutdown(true);
    psp_files::stopped();
    psp_compiled::end();
    psp_saves::close_stick();
    g_running = false;
}
