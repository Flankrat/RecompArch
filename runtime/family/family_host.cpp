// SPDX-License-Identifier: GPL-3.0-or-later
// The hub child's services for console families (family_host.h). Each RaHost function below
// is a thin door into code the GameCube/Wii games already use: the log (log.h), the game's
// folder (game_folder.h), the settings in use (config.h), the sound output (audio/audio_out.h),
// the Xbox controller mappings (input/xbox_mapping.h), the overlay's notices (notices.h).
// gc_wii itself doesn't need these doors (it is the same code); they are here, working, for the
// families that come next, and recomparch_family_test checks the parts that need no window.
#include "family/family_host.h"
#include "family/gc_wii_family.h"
#include "audio/audio_out.h"
#include "config.h"
#include "game_folder.h"
#include "log.h"
#include "notices.h"
#include "input/xbox_mapping.h"
#include "platform/platform.h"
#include "platform/window.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
int Path(const RaHost*, RaPathKind kind, char* out, size_t outSize)
{
    if (!out || !outSize) return RA_ERR_ARGS;
    fs::path p;
    switch (kind)
    {
    case RA_PATH_GAME: p = GameFolder_Current(); break;
    case RA_PATH_SAVES: p = GameFolder_Current() / "saves"; break;
    case RA_PATH_CACHE: p = GameFolder_Current() / "cache"; break;
    case RA_PATH_LOGS: p = Platform_UserDir(); break;   // (where the game's log is)
    case RA_PATH_SCREENSHOTS: p = GameFolder_Current() / "screenshots"; break;   // (as input/hotkeys.cpp)
    default: return RA_ERR_ARGS;
    }
    std::error_code ec;
    fs::create_directories(p, ec);
    if (!fs::is_directory(p, ec)) return RA_ERR_FAILED;
    const std::u8string text = p.u8string();
    if (text.size() + 1 > outSize) return RA_ERR_ARGS;
    std::memcpy(out, text.data(), text.size());
    out[text.size()] = '\0';
    return RA_OK;
}

// The texts setting() handed out, by key (family.h: valid until the next apply_settings).
// A std::map never moves its entries, so earlier answers stay valid as new keys come.
std::mutex s_settingsLock;
std::map<std::string, std::string> s_settingTexts;

// The value of a shared setting as config.ini writes it ("key = value" in Config_Text), on/off
// as 1/0. False: no such key.
bool SharedSetting(const std::string& key, std::string& value)
{
    const std::string text = Config_Text(g_config);
    size_t at = 0;
    while (at < text.size())
    {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        const size_t eq = line.find(" = ");
        if (eq == std::string::npos || line.compare(0, eq, key) != 0 || eq != key.size()) continue;
        value = line.substr(eq + 3);
        if (value == "true") value = "1";
        else if (value == "false") value = "0";
        return true;
    }
    return false;
}

// A family row's value: its default until batch 8 stores family rows ("<id>.<key>")
bool FamilySetting(const std::string& key, std::string& value)
{
    const size_t dot = key.find('.');
    if (dot == std::string::npos) return false;
    size_t count = 0;
    const RaFamily* const* list = FamilyHost_List(count);
    for (size_t i = 0; i < count; i++)
    {
        const RaFamily* f = list[i];
        if (key.compare(0, dot, f->id) != 0 || std::strlen(f->id) != dot) continue;
        for (uint32_t s = 0; s < f->setting_count; s++)
            if (key.compare(dot + 1, std::string::npos, f->settings[s].key) == 0)
            {
                value = f->settings[s].def;
                return true;
            }
    }
    return false;
}

const char* Setting(const RaHost*, const char* key)
{
    if (!key || !*key) return nullptr;
    std::lock_guard g(s_settingsLock);
    if (auto it = s_settingTexts.find(key); it != s_settingTexts.end()) return it->second.c_str();
    std::string value;
    if (!FamilySetting(key, value) && !SharedSetting(key, value)) return nullptr;
    return s_settingTexts.emplace(key, std::move(value)).first->second.c_str();
}

int Present(const RaHost*, const RaFrame* frame)
{
    // [later: batch 6 composites RA_FRAME_CPU_BGRA8 frames; batch 7 / 7b the GPU kinds]
    return frame ? RA_ERR_UNSUPPORTED : RA_ERR_ARGS;
}

int FrameTarget(const RaHost*, RaFrameTarget* out)
{
    if (!out || out->struct_size < sizeof(RaFrameTarget)) return RA_ERR_ARGS;
    int w = 0, h = 0;
    Window_ClientSize(w, h);   // (inside the hub: the game area, from the embed block)
    out->width = (uint32_t)std::max(w, 0);
    out->height = (uint32_t)std::max(h, 0);
    out->focused = Window_Focused() ? 1 : 0;
    out->vsync = g_config.vsync ? 1 : 0;
    out->refresh_mhz = 0;   // (not known to the host yet)
    return RA_OK;
}

int16_t ToS16(float v) { return (int16_t)std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f); }

// One channel of frame f as a float, -1..1
float Sample(const RaAudioBlock& b, uint32_t frame, uint32_t channel)
{
    const size_t i = (size_t)frame * b.channels + channel;
    if (b.format == RA_SAMPLES_S16) return ((const int16_t*)b.samples)[i] / 32768.0f;
    return ((const float*)b.samples)[i];
}

int AudioPush(const RaHost*, const RaAudioBlock* b)
{
    if (!b || !b->samples || !b->rate || (b->format != RA_SAMPLES_S16 && b->format != RA_SAMPLES_F32) ||
        (b->channels != 1 && b->channels != 2 && b->channels != 6))
        return RA_ERR_ARGS;
    // Down to stereo 16-bit, the output's format. 5.1: centre and surrounds folded into left
    // and right at -3 dB (0.707), the bass channel left out, as a TV with two speakers does.
    std::vector<int16_t> lr((size_t)b->frames * 2);
    for (uint32_t f = 0; f < b->frames; f++)
    {
        float l, r;
        if (b->channels == 1) l = r = Sample(*b, f, 0);
        else if (b->channels == 2) l = Sample(*b, f, 0), r = Sample(*b, f, 1);
        else
        {
            const float c = Sample(*b, f, 2) * 0.707f;
            l = Sample(*b, f, 0) + c + Sample(*b, f, 4) * 0.707f;
            r = Sample(*b, f, 1) + c + Sample(*b, f, 5) * 0.707f;
        }
        lr[(size_t)f * 2] = ToS16(l);
        lr[(size_t)f * 2 + 1] = ToS16(r);
    }
    // The output measures the peak before its volume and mute (the status line's "peak"), so
    // a muted run still shows the level. [batch 6 gives families a voice of their own; until
    // then this is the voice the GameCube's disc streams use, which gc_wii keeps to itself]
    AudioOut_PushStream(lr.data(), b->frames, b->rate);
    return RA_OK;
}

int Pad(const RaHost*, uint32_t port, RaPad* out)
{
    if (port >= 4 || !out || out->struct_size < sizeof(RaPad)) return RA_ERR_ARGS;
    const XboxPadState s = XboxMapping_Read((int)port);
    out->connected = s.connected ? 1 : 0;
    out->buttons = s.buttons;
    out->lt = s.lt, out->rt = s.rt;
    out->lx = s.lx, out->ly = s.ly, out->rx = s.rx, out->ry = s.ry;
    return RA_OK;
}

int Rumble(const RaHost*, uint32_t port, uint16_t low, uint16_t high)
{
    if (port >= 4) return RA_ERR_ARGS;
    XboxMapping_Rumble((int)port, low, high);
    return RA_OK;
}

int Pointer(const RaHost*, uint32_t, RaPointer*) { return RA_ERR_UNSUPPORTED; }   // [later]
int Body(const RaHost*, RaBodyFrame*) { return RA_ERR_UNSUPPORTED; }              // [later: batch 9]
float Action(const RaHost*, const char*) { return 0.0f; }                         // [later: batch 9]

void Log(const RaHost*, RaLogLevel level, const char* category, const char* text)
{
    const int lvl = std::clamp((int)level, 0, 3);
    if (category && *category) Log_Write(lvl, std::string(category) + ": " + (text ? text : ""));
    else Log_Write(lvl, text ? text : "");
}

void CrashNote(const RaHost*, const char* key, const char* value)
{
    // the log goes into every crash report (crash_report.h), so the note travels with it
    LOG_INFO("crash note: {} = {}", key ? key : "", value ? value : "");
}

void PostNotice(const RaHost*, RaNoticeKind kind, const char* title, const char* text)
{
    const NoticeKind k = kind == RA_NOTICE_ACHIEVEMENT ? NoticeKind::Achievement
                       : kind == RA_NOTICE_WARNING     ? NoticeKind::Warning
                                                       : NoticeKind::Info;
    Notice_Post(k, title ? title : "", text ? text : "");
}

const RaHost s_host = {
    sizeof(RaHost), RA_FAMILY_ABI, Path, Setting, Present, FrameTarget, AudioPush, Pad, Rumble, Pointer, Body, Action,
    Log, CrashNote, PostNotice,
};
}  // namespace

const RaHost* FamilyHost_Get() { return &s_host; }

const RaFamily* const* FamilyHost_List(size_t& count)
{
    static const RaFamily* const list[] = { GcWii_Family(RA_FAMILY_ABI) };
    count = sizeof(list) / sizeof(list[0]);
    return list;
}

void FamilyHost_SettingsChanged()
{
    std::lock_guard g(s_settingsLock);
    s_settingTexts.clear();
}
