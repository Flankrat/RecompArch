// SPDX-License-Identifier: GPL-2.0-only
// Hotkeys (hotkeys.h).
#include "hotkeys.h"
#include "devices.h"
#include "mapping.h"
#include "gamepad.h"
#include "../config.h"
#include "../game_folder.h"
#include "../gx/fifo_record.h"
#include "../gx/video.h"
#include "../log.h"
#include "../platform/platform.h"

#include <atomic>
#include <chrono>
#include <ctime>
#include <format>
#include <mutex>
#include <thread>

extern std::atomic<bool> g_pauseRequested;   // cpu/cpu.cpp: the game thread waits while set

namespace
{
std::string s_gameId;
std::atomic<bool> s_shot{ false };

// The local date and time for file names: 2026-12-05_14-03-59
std::string Now()
{
    std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char when[32];
    std::strftime(when, sizeof(when), "%Y-%m-%d_%H-%M-%S", &tm);
    return when;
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
}

void Thread()
{
    const ControllerKind& k = Hotkeys_Kind();
    bool was[8] = {};
    for (;;)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        Devices_Update();
        const Mapping m = Mapping_InUse(k, 0);   // (a copy: the hub may have it reloaded)
        for (size_t i = 0; i < k.controls.size() && i < 8; i++)
        {
            bool on = Mapping_Value(m, (int)i) > 0.5f;
            bool pressed = on && !was[i];   // (an action once per press)
            was[i] = on;
            if (!pressed) continue;
            std::string key = k.controls[i].key;
            if (key == "fullscreen")
            {
                g_config.fullscreen = !g_config.fullscreen;
                Video_SetFullscreen(g_config.fullscreen);
            }
            else if (key == "stop")
            {
                // as the hub's Emulation > Stop: the game's window closes (saves are written
                // as the game makes them)
                LOG_INFO("hotkey: stop");
                Gamepad_StopRumble();
                Platform_Terminate(0);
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
            },
            {},
            { { "General" } },
            Defaults,
        };
        c.alwaysUsed = true;
        c.defaultDevice = "Keyboard";
        c.ports = 1;
        return c;
    }();
    return k;
}

void Hotkeys_Start(const std::string& gameId)
{
    s_gameId = gameId;   // (FIFO recordings' names too, also in scripted runs)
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

bool Hotkeys_TakeScreenshot(std::filesystem::path& out)
{
    if (!s_shot.exchange(false)) return false;
    std::string when = Now();
    std::filesystem::path dir = GameFolder_Current() / "screenshots";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    // (two in the same second get a number)
    out = dir / std::format("{}_{}.png", s_gameId, when);
    for (int n = 2; std::filesystem::exists(out); n++) out = dir / std::format("{}_{}_{}.png", s_gameId, when, n);
    return true;
}
