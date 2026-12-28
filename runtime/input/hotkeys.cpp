// SPDX-License-Identifier: GPL-3.0-or-later
// Hotkeys (hotkeys.h).
#include "hotkeys.h"
#include "devices.h"
#include "mapping.h"
#include "gamepad.h"
#include "../config.h"
#include "../game_folder.h"
#include "../cpu/cpu.h"
#include "../family/family_host.h"
#include "../family/screens_host.h"
#include "../gx/fifo_record.h"
#include "../gx/freelook.h"
#include "../gx/hires.h"
#include "../gx/video.h"
#include <algorithm>
#include "../log.h"
#include "../platform/platform.h"

#include <atomic>
#include <chrono>
#include <ctime>
#include <format>
#include <mutex>
#include <thread>

extern std::atomic<bool> g_pauseRequested;   // cpu/cpu.cpp: the game thread waits while set
extern std::atomic<int> g_frameAdvance;      // (below; the renderer pauses at the next frame shown)

namespace
{
std::string s_gameId;
std::atomic<bool> s_shot{ false };

// This moment in the machine's time zone, as "YYYY-MM-DD_hh-mm-ss" for file names.
std::string Now()
{
    std::time_t t = std::time(nullptr);
    std::tm parts{};
#ifdef _WIN32
    localtime_s(&parts, &t);   // (Microsoft's thread-safe form: destination first)
#else
    localtime_r(&t, &parts);   // (POSIX's thread-safe form, in glibc and bionic)
#endif
    return std::format("{:04}-{:02}-{:02}_{:02}-{:02}-{:02}", parts.tm_year + 1900, parts.tm_mon + 1,
                       parts.tm_mday, parts.tm_hour, parts.tm_min, parts.tm_sec);
}

// The keyboard keys Dolphin uses for these where it has them (F11 is RecompArch's fullscreen
// key from before; Dolphin: F10 pause, F9 screenshot). Stop has none by default, as Dolphin's.
void Defaults(Mapping& m, int)
{
    const ControllerKind& k = Hotkeys_Kind();
    auto set = [&](const char* key, const char* input) {
        // (the keyboard's own inputs, also when another device is the mapping's)
        m.bind[Mapping_Control(k, key)] = { m.device == "Keyboard" ? std::string(input) : std::string("Keyboard:") + input };
    };
    set("fullscreen", "F11");
    set("pause", "F10");
    set("screenshot", "F9");
    set("fastforward", "TAB");   // (Dolphin's Toggle Frame Limit key)
}

std::atomic<bool> s_fastForward{ false };
std::atomic<bool> s_muted{ false };

void Thread()
{
    const ControllerKind& k = Hotkeys_Kind();
    bool was[16] = {};
    for (;;)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        Devices_Update();
        const Mapping m = Mapping_InUse(k, 0);   // (a copy: the hub may have it reloaded)
        for (size_t i = 0; i < k.controls.size() && i < 16; i++)
        {
            bool on = Mapping_Value(m, (int)i) > 0.5f;
            bool pressed = on && !was[i];   // (an action once per press)
            was[i] = on;
            if (!pressed) continue;
            std::string key = k.controls[i].key;
            if (key == "fullscreen")
            {
                Video_ToggleFullscreen();   // (decided on the window's thread)
            }
            else if (key == "stop")
            {
                // as the hub's Stop: the family saves what it must, then the program ends
                LOG_INFO("hotkey: stop");
                FamilyHost_EndGame();
            }
            else if (key == "pause")
            {
                bool p = !g_pauseRequested.load();
                g_pauseRequested = p;
                LOG_INFO("hotkey: game {}", p ? "paused" : "running again");
            }
            else if (key == "screenshot")
                s_shot = true;
            else if (key == "fiforecord")
                Hotkeys_ToggleFifoRecording();
            else if (key == "fastforward")
                Hotkeys_ToggleFastForward();
            else if (key == "frameadvance")
                Hotkeys_FrameAdvance();
            else if (key == "volumeup" || key == "volumedown")
            {
                // (as Dolphin's Volume Up / Down: steps of 5)
                g_config.volume = std::clamp(g_config.volume + (key == "volumeup" ? 5 : -5), 0, 100);
                s_muted = false;
                Hotkeys_ApplySettings();
                LOG_INFO("hotkey: volume {}", g_config.volume);
            }
            else if (key == "mute")
            {
                s_muted = !s_muted.load();
                Hotkeys_ApplySettings();
            }
            else if (key == "freelook")
                FreeLook_Toggle();
            else if (key == "swapscreens")
                ScreensHost_Swap();
        }
    }
}
}   // namespace

const ControllerKind& Hotkeys_Kind()
{
    static const ControllerKind k = [] {
        ControllerKind c{
            "Hotkeys",
            "Hotkeys",
            {
                { "Toggle Fullscreen", "fullscreen", "General" },
                { "Stop Game", "stop", "General" },
                { "Toggle Pause", "pause", "General" },
                { "Take Screenshot", "screenshot", "General" },
                // (no key by default, as Dolphin's FIFO Player has none)
                { "Start/Stop FIFO Recording", "fiforecord", "General" },
                // (Dolphin's Emulation Speed and Frame Advance hotkeys; Tab as Dolphin's)
                { "Toggle Fast Forward", "fastforward", "Emulation Speed" },
                { "Frame Advance", "frameadvance", "Emulation Speed" },
                { "Volume Up", "volumeup", "Volume" },
                { "Volume Down", "volumedown", "Volume" },
                { "Toggle Mute", "mute", "Volume" },
                // (Dolphin's Freelook > Toggle Freelook; no key by default, as Dolphin's)
                { "Toggle Free Look", "freelook", "Free Look" },
#ifdef __ANDROID__
                // (a phone shows one screen of a console with two at a time; on a PC both are seen: family/screens_host.h)
                { "Swap Screens", "swapscreens", "Screens" },
#endif
            },
            {},
#ifdef __ANDROID__
            { { "General", "Screens" }, { "Emulation Speed" }, { "Volume", "Free Look" } },
#else
            { { "General" }, { "Emulation Speed" }, { "Volume", "Free Look" } },
#endif
            Defaults,
        };
        c.alwaysUsed = true;
        c.defaultDevice = "Keyboard";
        c.ports = 1;
        return c;
    }();
    return k;
}

std::atomic<int> g_frameAdvance{ 0 };

void Hotkeys_ApplySettings()
{
    // the speed: the setting's, or fast forward's (Timebase_SetSpeed). VSync only at 100%, as
    // Dolphin's (a faster game would wait for the screen; a slower one would stutter)
    uint32_t pct = (uint32_t)(s_fastForward ? g_config.fastForwardSpeed : g_config.emulationSpeed);
    if (const char* s = getenv("RECOMP_SPEED")) pct = (uint32_t)atoi(s);   // (test aid: the speed in percent)
    Timebase_SetSpeed(pct);
    g_videoConfig.vsync = g_config.vsync && Timebase_Speed() == 100;
    // the volume (the audio output scales every sample by it), or none while muted
    extern float g_audioVolume;
    g_audioVolume = s_muted ? 0.0f : std::clamp(g_config.volume, 0, 100) / 100.0f;
    // texture dumping (Dolphin's Dump Textures), or --dump-textures
    static const bool dumpArg = g_dumpTextures;
    g_dumpTextures = dumpArg || g_config.dumpTextures;
}

void Hotkeys_ToggleFastForward()
{
    // the other speed, and back (Dolphin's Toggle Frame Limit / alternate speed)
    s_fastForward = !s_fastForward.load();
    Hotkeys_ApplySettings();
}

void Hotkeys_FrameAdvance()
{
    // Dolphin's Frame Advance: paused, it runs one frame and pauses again (the renderer pauses
    // at the next frame shown); running, it pauses
    if (g_pauseRequested.load())
    {
        g_frameAdvance = 1;
        g_pauseRequested = false;
    }
    else g_pauseRequested = true;
}

void Hotkeys_Start(const std::string& gameId)
{
    s_gameId = gameId;   // (FIFO recordings' names too, also in scripted runs)
    Hotkeys_ApplySettings();
    if (Gamepad_Scripted()) return;
    static std::once_flag once;
    std::call_once(once, [] { std::thread(Thread).detach(); });
}

void Hotkeys_RequestScreenshot() { s_shot = true; }

void Hotkeys_ToggleFifoRecording()
{
    if (FifoRec_Active())
        FifoRec_Stop();
    else
        FifoRec_Start(GameFolder_Current() / "fifo" / std::format("{}_{}.rafifo", s_gameId, Now()), 0);
}

bool Hotkeys_TakeScreenshot(std::filesystem::path& out) { return Hotkeys_TakeScreenshotIn(GameFolder_Current(), out); }

bool Hotkeys_TakeScreenshotIn(const std::filesystem::path& gameFolder, std::filesystem::path& out)
{
    if (!s_shot.exchange(false)) return false;
    std::string when = Now();
    std::filesystem::path dir = gameFolder / "screenshots";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    // (two in the same second get a number)
    out = dir / std::format("{}_{}.png", s_gameId, when);
    for (int n = 2; std::filesystem::exists(out); n++) out = dir / std::format("{}_{}_{}.png", s_gameId, when, n);
    return true;
}
