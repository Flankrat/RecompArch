// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: starts PPSSPP's parts as one PSP and hands out what it shows and plays (psp_base.h).
// How a program is booted and run frame by frame follows PPSSPP's headless/Headless.cpp (RunAutoTest,
// main; GPL-2.0-or-later, commit 161d8cfd7f0f7b5327a786b1db1f9cd28ab36866).
#include "psp_base.h"

#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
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
bool System_GetPropertyBool(SystemProperty prop) { return prop == SYSPROP_IS_HEADLESS; }    // (and no code made while playing)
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

static void settings(const PspBaseGame *game)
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
    g_Config.bEncryptSave = false;          // (there is no other way here)
    g_Config.sReportHost.clear();
    g_Config.bAutoSaveSymbolMap = false;
    g_Config.iDumpFileTypes = 0;
    g_Config.bMemStickInserted = true;
    g_Config.iMemStickSizeGB = 16;
    g_Config.bEnableWlan = false;
    g_Config.iFirmwareVersion = PSP_DEFAULT_FIRMWARE;
    g_Config.iPSPModel = PSP_MODEL_SLIM;
    g_Config.iLanguage = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
    g_Config.iButtonPreference = PSP_SYSTEMPARAM_BUTTON_CROSS;
    g_Config.iLockParentalLevel = 9;
    g_Config.sNickName = "PSP";
    g_Config.memStickDirectory = Path(std::string(game->memory_stick));
    g_Config.internalDataDirectory.clear();
    File::CreateFullPath(g_Config.memStickDirectory);
    CreateSysDirectories();
    g_Config.nandRootDirectory = GetSysDirectory(DIRECTORY_NAND);
}

int psp_base_start(const PspBaseGame *game, char *error, int error_size)
{
    const auto fail = [&](const std::string &text) { snprintf(error, (size_t)error_size, "%s", text.c_str()); return 0; };
    if (g_running) return fail("A PSP game is already running.");
    static bool once;
    if (!once)
    {
        once = true;
        SetCurrentThreadName("PSP");
        TimeInit();
        g_threadManager.Init(cpu_info.num_cores, cpu_info.logical_cpu_count);
        if (game->data && *game->data) g_VFS.Register("", new DirectoryReader(Path(std::string(game->data))));
    }
    settings(game);
    g_logManager.Init(&g_Config.bEnableLogging);
    g_logManager.EnableOutput(LogOutput::Printf, game->log != 0);

    CoreParameter core;
    core.cpuCore = CPUCore::INTERPRETER;
    core.gpuCore = GPUCORE_SOFTWARE;
    core.enableSound = true;
    core.fileToStart = Path(std::string(game->program));
    core.headLess = true;
    core.loadGameConfigs = false;
    core.renderScaleFactor = 1;
    core.renderWidth = core.pixelWidth = 480;
    core.renderHeight = core.pixelHeight = 272;
    core.fastForward = true;                // (the caller sets the pace)
    std::string why;
    if (!PSP_InitStart(core)) return fail("The PSP program can't be started.");
    while (PSP_InitUpdate(&why) == BootState::Booting) sleep_ms(1, "psp start");
    if (!PSP_IsInited())
    {
        // (PPSSPP says "Failed to load executable: " and nothing more when a file is one of the system's own libraries)
        const bool said = !why.empty() && why.find_last_not_of(": ") == why.size() - 1;
        return fail(said ? why : "The PSP program can't be started.");
    }
    if (gpu) gpu->BeginHostFrame(g_Config.GetDisplayLayoutConfig(DeviceOrientation::Landscape));
    coreState = CORE_RUNNING_CPU;
    g_down = 0;
    g_running = true;
    return 1;
}

int psp_base_frame(void)
{
    if (!g_running) return 0;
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
        if (coreState != CORE_RUNNING_CPU) return 0;
    }
    return 1;
}

int psp_base_picture(uint32_t *pixels)
{
    if (!g_running || !gpu) return 0;
    GPUDebugBuffer shown;
    if (!gpu->GetCurrentFramebuffer(shown, GPU_DBG_FRAMEBUF_DISPLAY) || !shown.GetData()) return 0;
    const u32 stride = shown.GetStride(), height = shown.GetHeight();
    memset(pixels, 0, 480 * 272 * 4);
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

uint64_t psp_base_time(void) { return g_running ? CoreTiming::GetGlobalTimeUs() : 0; }

void psp_base_stop(void)
{
    if (!g_running) return;
    if (gpu) gpu->EndHostFrame();
    PSP_Shutdown(true);
    g_running = false;
}
