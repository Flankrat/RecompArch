// SPDX-License-Identifier: GPL-3.0-or-later
// The game the hub plays (hub_game.h).
#include "hub_game.h"
#include "../input/pad_ports.h"
#include "../input/wiimote_real.h"
#include "figures_ui.h"
#include "../log.h"
#include "../platform/platform.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <utility>
#include <vector>

namespace
{
PlatformChild* s_child = nullptr;
std::filesystem::path s_data;
bool s_paused = false;
// The game's end. Asked by the hub (s_stopping) or begun by the game itself (its Stop hotkey, its
// window closed); s_ending: it said so ("@@hub state ending", every half second while it saves).
// It is only ended by force when it has said nothing for a while or takes far too long. That while
// is long, as a save may still be under way in a process that a full computer doesn't let run; a
// game that merely hangs is still heard, from another thread, and ends itself after 6 s. s_ended:
// "@@hub state ended", the end is through and only the process is still there; s_gaveUp: "@@hub state
// gave-up", the same after its console hung in the end, so a save may be lost. All these times
// count what HubGame_Poll sees pass, a quarter second a call at most: a hub that was held up
// itself, or a computer that slept, doesn't count against the game.
bool s_stopping = false, s_ending = false, s_ended = false, s_gaveUp = false;
std::filesystem::path s_playNext;   // Play pressed while the last game ends (HubGame_Play); empty: none
bool s_again = false;         // Reset or a restart pressed: the same game once more when this one is gone
uint64_t s_lastPollMs = 0;
uint32_t s_quietMs = 0, s_endingMs = 0, s_forcedMs = 0;   // since its last word; since the end was asked; since the force (0: none)
// A console's stop may take 6 s (family/family_core.h kFamilyStopLimitMs), and on a full computer
// the process itself takes seconds to go after that
constexpr uint32_t kQuietLimitMs = 15000, kEndingLimitMs = 30000, kEndedLimitMs = 5000, kGoneLimitMs = 5000;

void EndBegins()
{
    if (s_stopping || s_ending) return;
    s_quietMs = s_endingMs = s_forcedMs = 0;
}
std::string s_embed;          // the shared block's name (inside the hub's window; "": its own window)
int s_fullscreenRequest = -1;
bool s_leftEmbed = false;     // the game said it plays in its own window after all (HubGame_TakeLeftEmbed)
bool s_onTop = false;         // the game's Keep window on top (inside the hub: the hub's window)
int s_adapterPorts = -1;      // the GameCube adapter's ports with a controller (-1: no adapter open)
bool s_resetInPlace = false;  // the game can go back to power-on without a new process ("@@hub reset-in-place 1")
bool s_restartAsked = false;  // the game said its reset failed ("@@hub reset-failed"): HubGame_Poll restarts it
std::string s_status, s_scan, s_lastEnd, s_refused;
std::vector<std::filesystem::path> s_forced;   // HubGame_Forced: the oldest first, each game once
bool s_cameraOn = false;      // the game has a webcam open ("@@hub camera 1 <name>"; motion/camera_gate.h)
std::string s_cameraName;

// One line the game wrote: its status lines, and the log's frame rate line
void Handle(const std::string& line)
{
    const std::string tag = "@@hub ";
    if (line.rfind(tag, 0) == 0)
    {
        std::string rest = line.substr(tag.size());
        if (rest == "state paused") s_paused = true;
        else if (rest == "state running") s_paused = false;
        else if (rest == "state ending")
        {
            EndBegins();
            s_ending = true;
            s_quietMs = 0;
        }
        else if (rest.rfind("refused ", 0) == 0) s_refused = rest.substr(8);
        else if (rest == "state ended" || rest == "state gave-up")
        {
            EndBegins();
            s_ending = s_ended = true;
            s_gaveUp = rest == "state gave-up";
            s_quietMs = 0;
        }
        else if (rest.rfind("pads ", 0) == 0) g_padPorts.Take(rest.substr(5));   // (input/pad_ports.h)
        else if (rest.rfind("remotes ", 0) == 0) g_remotePorts.Take(rest.substr(8));
        else if (rest.rfind("scan ", 0) == 0) s_scan = rest.substr(5);
        else if (rest == "fullscreen 1" || rest == "fullscreen 0") s_fullscreenRequest = rest.back() == '1';
        else if (rest == "ontop 1" || rest == "ontop 0") s_onTop = rest.back() == '1';
        // its console family resets in place (family.h RaFamily.reset; the Xbox 360's, batch 8)
        else if (rest == "reset-in-place 1") s_resetInPlace = true;
        else if (rest == "reset-failed") s_restartAsked = true;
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
    // every controller is the same player in the game as here
    if (const std::string ports = PadPorts_HandOver(); !ports.empty()) args.insert(args.end(), { "--pad-ports", ports });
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
    s_paused = s_stopping = s_ending = s_ended = s_gaveUp = s_again = false;
    s_forcedMs = 0;
    s_lastPollMs = Platform_TickMs();
    s_status.clear();
    s_lastEnd.clear();
    s_refused.clear();
    for (int c = 0; c < 4; c++) WiimoteReal_SetReported(c, -1, 0);
    LOG_INFO("hub: playing {}", data.string());
    return true;
}

bool HubGame_Running() { return s_child != nullptr; }
bool HubGame_Ending() { return s_child && (s_stopping || s_ending); }
bool HubGame_StartsAgain() { return HubGame_Ending() && s_again; }
bool HubGame_WontEnd() { return s_child && s_forcedMs > kGoneLimitMs; }

void HubGame_Poll()
{
    if (!s_child) return;
    for (const std::string& l : Platform_ChildLines(s_child)) Handle(l);
    // (not once Stop was pressed, here or in the game, or a window closed: the player's last word counts)
    if (std::exchange(s_restartAsked, false) && !HubGame_Ending())
    {
        LOG_INFO("hub: the game can't reset by itself; starting it again");
        HubGame_Restart();
        return;
    }
    int code = 0;
    std::vector<std::string> rest;
    if (Platform_ChildDone(s_child, code, &rest))
    {
        s_child = nullptr;
        const bool again = std::exchange(s_again, false) && s_stopping;
        for (const std::string& l : rest) Handle(l);   // (what it said after the lines above were read)
        s_cameraOn = false, s_cameraName.clear();   // (its camera closed with it)
        // (a game that was ending may have been ended by force, or have said so and gone: no error)
        s_lastEnd = !s_refused.empty() ? "didn't start" : s_stopping || s_ending || code == 0 ? "stopped" : std::format("ended with code {}", code);
        // (one that had said "ended" lost nothing: only its process was slow to go)
        if ((s_gaveUp || (s_forcedMs && !s_ended)) && std::find(s_forced.begin(), s_forced.end(), s_data) == s_forced.end()) s_forced.push_back(s_data);
        FiguresUI_GameEnded();   // (the portal and base went with the game)
        LOG_INFO("hub: the game {}{}{}", s_lastEnd, s_refused.empty() ? "" : ": " + s_refused,
                 code != 0 && (s_refused.empty() ? s_lastEnd == "stopped" : code != 1) ? std::format(" (exit code {})", code) : "");   // (1: RefuseGame's)
        for (int c = 0; c < 4; c++) WiimoteReal_SetReported(c, -1, 0);
        WiimoteReal_HubRelease(false);   // (the hub holds the remotes again)
        if (again)
        {
            // (copies: HubGame_Start sets both; the same shared block: the hub keeps it, the new game opens it)
            const std::filesystem::path data = s_data;
            const std::string embed = s_embed;
            std::string error;
            if (!HubGame_Start(data, error, embed)) LOG_WARN("hub: cannot start the game again: {}", error);
        }
        return;
    }
    const uint64_t now = Platform_TickMs();
    const uint32_t passed = (uint32_t)std::min<uint64_t>(now - s_lastPollMs, 250);
    s_lastPollMs = now;
    if (!HubGame_Ending()) return;
    s_quietMs += passed;
    s_endingMs += passed;
    if (s_forcedMs)
    {
        s_forcedMs += passed;
        return;
    }
    if (s_quietMs < (s_ended ? kEndedLimitMs : kQuietLimitMs) && s_endingMs < kEndingLimitMs) return;
    if (s_ended) LOG_INFO("hub: the game has {}, but its process is still there after {:.1f} s; ending that", s_gaveUp ? "given up its end" : "saved and ended", s_quietMs / 1000.0);
    else LOG_WARN("hub: the game didn't end ({:.1f} s, nothing heard for {:.1f} s); ending it", s_endingMs / 1000.0, s_quietMs / 1000.0);
    s_forcedMs = 1;
    Platform_ChildStop(s_child, true);
}

void HubGame_Send(const std::string& command)
{
    if (s_child) Platform_ChildSend(s_child, command);
}

void HubGame_Stop()
{
    if (!s_child) return;
    s_again = false;
    if (s_stopping) return;
    EndBegins();
    s_stopping = true;
    // it saves, says that it is ending, and ends itself; HubGame_Poll sees to the rest, so that the
    // hub's window goes on meanwhile
    Platform_ChildSend(s_child, "stop");
}

void HubGame_Reset()
{
    if (!s_child) return;
    if (HubGame_Ending())   // (too late for a reset in place)
    {
        HubGame_Restart();
        return;
    }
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
    HubGame_Stop();
    s_again = true;   // (HubGame_Poll starts it once the old one is gone)
}

HubPlay HubGame_Play(const std::filesystem::path& chosen, bool ready)
{
    if (!s_child)
    {
        const bool waited = !s_playNext.empty(), other = waited && s_playNext != chosen;
        s_playNext.clear();
        if (other) return HubPlay::Drop;   // (what the player chose isn't what would start)
        if (!waited || ready) return HubPlay::Start;
        LOG_WARN("hub: Play: {} can't be started any more (it is being built or checked); press Play again then", chosen.string());
        return HubPlay::Drop;
    }
    // (while a game plays, Play does nothing; and a game that starts again anyway needs none)
    if (!HubGame_Ending() || (HubGame_StartsAgain() && chosen == s_data)) return HubPlay::Drop;
    if (s_playNext.empty())
    {
        if (HubGame_StartsAgain()) HubGame_Stop();   // (takes the Reset back)
        s_playNext = chosen;
        LOG_INFO("hub: Play: {} starts when the last game has ended", chosen.string());
    }
    if (s_playNext == chosen) return HubPlay::Wait;
    s_playNext.clear();   // (another game was chosen meanwhile)
    return HubPlay::Drop;
}
void HubGame_DropPlay() { s_playNext.clear(); }
bool HubGame_PlayWaits() { return !s_playNext.empty(); }
bool HubGame_ClosesHub(bool startedForGame, bool shows, bool playWaits) { return startedForGame && !shows && !playWaits; }

bool HubGame_Paused() { return s_paused; }
const std::filesystem::path& HubGame_Data() { return s_data; }
const std::string& HubGame_StatusLine() { return s_status; }
const std::string& HubGame_ScanMessage() { return s_scan; }
const std::string& HubGame_LastEnd() { return s_lastEnd; }
const std::string& HubGame_Refused() { return s_refused; }
const std::filesystem::path& HubGame_Forced()
{
    static const std::filesystem::path none;
    return s_forced.empty() ? none : s_forced.front();
}
void HubGame_ForcedSeen()
{
    if (!s_forced.empty()) s_forced.erase(s_forced.begin());
}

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
