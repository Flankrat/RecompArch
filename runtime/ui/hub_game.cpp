// SPDX-License-Identifier: GPL-3.0-or-later
// The game the hub plays (hub_game.h).
#include "hub_game.h"
#include "../input/wiimote_real.h"
#include "figures_ui.h"
#include "../log.h"
#include "../platform/platform.h"
#include "../save_guard.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <utility>

namespace
{
PlatformChild* s_child = nullptr;
std::filesystem::path s_data;
bool s_paused = false, s_stopping = false;
std::string s_embed;          // the shared block's name (inside the hub's window; "": its own window)
int s_fullscreenRequest = -1;
bool s_leftEmbed = false;     // the game said it plays in its own window after all (HubGame_TakeLeftEmbed)
bool s_onTop = false;         // the game's Keep window on top (inside the hub: the hub's window)
int s_adapterPorts = -1;      // the GameCube adapter's ports with a controller (-1: no adapter open)
bool s_resetInPlace = false;  // the game can go back to power-on without a new process ("@@hub reset-in-place 1")
bool s_restartAsked = false;  // the game said its reset failed ("@@hub reset-failed"): HubGame_Poll restarts it
std::string s_status, s_scan, s_lastEnd;
bool s_cameraOn = false;      // the game has a webcam open ("@@hub camera 1 <name>"; motion/camera_gate.h)
std::string s_cameraName;
std::filesystem::path s_guarded;   // the game's folder, when its saves are guarded ("@@hub guard <folder>": save_guard.h)

// One line the game wrote: its status lines, and the log's frame rate line
void Handle(const std::string& line)
{
    const std::string tag = "@@hub ";
    if (line.rfind(tag, 0) == 0)
    {
        std::string rest = line.substr(tag.size());
        if (rest == "state paused") s_paused = true;
        else if (rest == "state running") s_paused = false;
        else if (rest.rfind("scan ", 0) == 0) s_scan = rest.substr(5);
        else if (rest == "fullscreen 1" || rest == "fullscreen 0") s_fullscreenRequest = rest.back() == '1';
        else if (rest == "ontop 1" || rest == "ontop 0") s_onTop = rest.back() == '1';
        // its console family resets in place (family.h RaFamily.reset; the Xbox 360's, batch 8)
        else if (rest == "reset-in-place 1") s_resetInPlace = true;
        else if (rest == "reset-failed") s_restartAsked = true;
        else if (rest.rfind("guard ", 0) == 0) s_guarded = std::filesystem::path(std::u8string(rest.begin() + 6, rest.end()));
        // its webcam (the "Camera on" indicator: ui/camera_ui.h)
        else if (rest == "camera 0") s_cameraOn = false, s_cameraName.clear();
        else if (rest.rfind("camera 1", 0) == 0) s_cameraOn = true, s_cameraName = rest.size() > 9 ? rest.substr(9) : "";
        // the game draws with a backend that can't draw into this window (platform/embed.h
        // Embed_Leave): it plays in a window of its own
        else if (rest == "embed 0" && !s_embed.empty())
        {
            s_embed.clear();
            s_leftEmbed = true;
        }
        else if (rest.rfind("gcadapter ", 0) == 0)
        {
            int open = 0, mask = 0;
            if (sscanf(rest.c_str() + 10, "%d %d", &open, &mask) == 2) s_adapterPorts = open ? mask : -1;
        }
        else if (rest.rfind("figure ", 0) == 0) FiguresUI_Reported(rest.substr(7));   // (Tools > Skylanders Portal / Infinity Base)
        else if (rest.rfind("wiimote ", 0) == 0)
        {
            int c = 0, battery = -1, ext = 0;
            if (sscanf(rest.c_str() + 8, "%d %d %d", &c, &battery, &ext) == 3 && c >= 0 && c < 4)
                WiimoteReal_SetReported(c, battery, ext);
        }
        return;
    }
    // the log's "[I] status: 59.8 fps, VI 59.83 Hz, ..." every few seconds
    // (the frame rate: what Dolphin's status bar shows)
    size_t at = line.find("status: ");
    size_t fps = line.find(" fps");
    if (at != std::string::npos && fps != std::string::npos && fps > at) s_status = line.substr(at + 8, fps + 4 - (at + 8));
}
}   // namespace

bool HubGame_Start(const std::filesystem::path& data, std::string& error, const std::string& embed)
{
    if (s_child) return false;
    // this program again, straight into the game, for the hub (its saves, settings, mods are
    // the game's folder's, as when it was started on its own)
    std::vector<std::string> args = { "--hub-child", "--data", data.string() };
    if (!embed.empty()) args.insert(args.end(), { "--embed", embed });
    // test aid: RECOMP_HUBCHILD_ARGS="--tas <script> ..." (space-separated) goes to the game too,
    // so a hub test can drive the game with a script while it drives the hub
    if (const char* extra = getenv("RECOMP_HUBCHILD_ARGS"))
        for (const char *a = extra, *e; *a; a = *e ? e + 1 : e)
        {
            e = strchr(a, ' ');
            if (!e) e = a + strlen(a);
            if (e > a) args.emplace_back(a, e);
        }
    s_embed = embed;
    s_leftEmbed = false;
    s_fullscreenRequest = -1;
    s_onTop = false;
    s_adapterPorts = -1;
    s_resetInPlace = s_restartAsked = false;
    s_cameraOn = false, s_cameraName.clear();
    // the real Wii Remotes the hub holds go to the game (it opens them itself)
    WiimoteReal_HubRelease(true);
    s_child = Platform_StartChildPiped(Platform_ExePath(), args, Platform_ExeDir(), error);
    if (!s_child)
    {
        WiimoteReal_HubRelease(false);
        return false;
    }
    s_data = data;
    s_paused = s_stopping = false;
    s_status.clear();
    s_lastEnd.clear();
    for (int c = 0; c < 4; c++) WiimoteReal_SetReported(c, -1, 0);
    LOG_INFO("hub: playing {}", data.string());
    return true;
}

bool HubGame_Running() { return s_child != nullptr; }

void HubGame_Poll()
{
    if (!s_child) return;
    for (const std::string& l : Platform_ChildLines(s_child)) Handle(l);
    if (std::exchange(s_restartAsked, false))
    {
        LOG_INFO("hub: the game couldn't reset in place; starting it again");
        HubGame_Restart();
        return;
    }
    int code = 0;
    if (Platform_ChildDone(s_child, code))
    {
        s_child = nullptr;
        // (before anything else looks at the saves: a save cut off in the middle goes, the one before it comes back)
        const bool putBack = !s_guarded.empty() && SaveGuard_Settle(std::exchange(s_guarded, {}), code);
        s_cameraOn = false, s_cameraName.clear();   // (its camera closed with it)
        s_lastEnd = s_stopping || code == 0 ? "stopped" : std::format("ended with code {}", code);
        if (putBack) s_lastEnd += " in the middle of a save; the save before it is back";
        FiguresUI_GameEnded();   // (the portal and base went with the game)
        LOG_INFO("hub: the game {}", s_lastEnd);
        for (int c = 0; c < 4; c++) WiimoteReal_SetReported(c, -1, 0);
        WiimoteReal_HubRelease(false);   // (the hub holds the remotes again)
    }
}

void HubGame_Send(const std::string& command)
{
    if (s_child) Platform_ChildSend(s_child, command);
}

void HubGame_Stop()
{
    if (!s_child) return;
    s_stopping = true;
    // asked first (it stops the rumble and ends itself), then made to if it doesn't
    Platform_ChildSend(s_child, "stop");
    for (int i = 0; i < 40 && s_child; i++)
    {
        Platform_SleepMs(50);
        HubGame_Poll();
    }
    if (s_child)
    {
        LOG_INFO("hub: the game didn't end within 2 s of Stop; ending it");
        Platform_ChildStop(s_child);
        for (int i = 0; i < 40 && s_child; i++)
        {
            Platform_SleepMs(50);
            HubGame_Poll();
        }
    }
}

void HubGame_Reset()
{
    if (!s_child) return;
    // in place when the game's console family can (no new process: quicker, and the window and
    // sound stay as they are); it says so if it fails, and HubGame_Poll starts it again then
    if (s_resetInPlace)
    {
        LOG_INFO("hub: resetting the game in place");
        Platform_ChildSend(s_child, "reset");
        return;
    }
    HubGame_Restart();
}

void HubGame_Restart()
{
    if (!s_child) return;
    std::filesystem::path data = s_data;
    std::string embed = s_embed;   // (the same shared block: the hub keeps it, the new game opens it)
    HubGame_Stop();
    std::string error;
    if (!HubGame_Start(data, error, embed)) LOG_WARN("hub: cannot start the game again: {}", error);
}

bool HubGame_Paused() { return s_paused; }
const std::filesystem::path& HubGame_Data() { return s_data; }
const std::string& HubGame_StatusLine() { return s_status; }
const std::string& HubGame_ScanMessage() { return s_scan; }
const std::string& HubGame_LastEnd() { return s_lastEnd; }

bool HubGame_Embedded() { return s_child && !s_embed.empty(); }
bool HubGame_TakeLeftEmbed() { return std::exchange(s_leftEmbed, false); }
bool HubGame_OnTop() { return HubGame_Embedded() && s_onTop; }
int HubGame_AdapterPorts() { return s_child ? s_adapterPorts : -1; }
bool HubGame_CameraOn() { return s_child && s_cameraOn; }
const std::string& HubGame_CameraName() { return s_cameraName; }

int HubGame_TakeFullscreenRequest()
{
    int r = s_fullscreenRequest;
    s_fullscreenRequest = -1;
    return r;
}

void HubGame_SettingsChanged() { HubGame_Send("reload-config"); }
void HubGame_ControllersChanged() { HubGame_Send("reload-controllers"); }
