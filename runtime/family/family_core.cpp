// SPDX-License-Identifier: GPL-3.0-or-later
// The host's side of family.h that needs nothing else of the runtime (family_core.h).
#include "family/family_core.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <set>
#include <thread>

namespace
{
std::atomic<const RaFamily*> s_fallback{ nullptr };
std::atomic<const RaFamily*> s_active{ nullptr };
std::atomic<RaGame*> s_game{ nullptr };
std::atomic<void (*)()> s_beforeStop{ nullptr };
std::atomic<bool (*)()> s_beforeReset{ nullptr };
std::atomic<int> s_stopsRunning{ 0 };   // calls of Family_Stop that haven't come back

// The family the commands go to: the one playing, else the fallback (or none)
const RaFamily* Target() { return s_active ? s_active.load() : s_fallback.load(); }

bool Empty(const char* s) { return !s || !*s; }

bool KeyChars(const char* key)
{
    for (const char* p = key; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_')) return false;
    return true;
}

// Whether `def` is one of the '|'-separated `choices` (each "value" or "value=Label": the
// value is what is stored, so the default is compared with it)
bool AmongChoices(const char* choices, const char* def)
{
    const size_t n = std::strlen(def);
    for (const char* p = choices;;)
    {
        const char* bar = std::strchr(p, '|');
        size_t len = bar ? (size_t)(bar - p) : std::strlen(p);
        if (const void* eq = std::memchr(p, '=', len)) len = (size_t)((const char*)eq - p);
        if (len == n && std::strncmp(p, def, n) == 0) return true;
        if (!bar) return false;
        p = bar + 1;
    }
}

// A number in text (the whole text), for a number row's default
bool Number(const char* text, double& out)
{
    char* end = nullptr;
    out = std::strtod(text, &end);
    return end != text && *end == '\0';
}
}  // namespace

std::string Family_CheckSettings(const RaFamily* f)
{
    if (f->setting_count && !f->settings) return "it says it has settings rows but gives none";
    std::set<std::string> keys;
    for (uint32_t i = 0; i < f->setting_count; i++)
    {
        const RaSetting& s = f->settings[i];
        const std::string where = "settings row " + std::to_string(i) + (Empty(s.key) ? "" : std::string(" (") + s.key + ")");
        if (Empty(s.key) || !KeyChars(s.key)) return where + ": its key must be letters, digits and _ only";
        if (!keys.insert(s.key).second) return where + ": the key is used twice";
        if (Empty(s.label)) return where + ": no label";
        if (Empty(s.page) || (std::strcmp(s.page, "graphics") && std::strcmp(s.page, "controllers") &&
                              std::strcmp(s.page, "audio") && std::strcmp(s.page, "system")))
            return where + ": the page must be graphics, controllers, audio or system";
        if (!s.def) return where + ": no default";
        double v = 0;
        switch (s.type)
        {
        case RA_SETTING_BOOL:
            if (std::strcmp(s.def, "0") && std::strcmp(s.def, "1")) return where + ": a yes/no row's default must be 0 or 1";
            break;
        case RA_SETTING_INT:
        case RA_SETTING_FLOAT:
            if (s.min > s.max) return where + ": min is above max";
            if (!Number(s.def, v) || v < s.min || v > s.max) return where + ": the default is not a number between min and max";
            if (s.type == RA_SETTING_INT && v != (double)(long long)v) return where + ": a whole-number row's default has a fraction";
            break;
        case RA_SETTING_CHOICE:
            if (Empty(s.choices)) return where + ": a choice row needs its choices";
            if (!AmongChoices(s.choices, s.def)) return where + ": the default is not one of the choices";
            break;
        case RA_SETTING_TEXT: break;
        default: return where + ": unknown type " + std::to_string((int)s.type);
        }
    }
    return {};
}

std::string Family_Check(const RaFamily* f)
{
    if (!f) return "no family table";
    if (f->abi != RA_FAMILY_ABI)
        return "it was built for family interface version " + std::to_string(f->abi) + ", this program has version " +
               std::to_string(RA_FAMILY_ABI);
    // (version 1's table ends with on_crash: a smaller one is from a broken build)
    if (f->struct_size < offsetof(RaFamily, on_crash) + sizeof(f->on_crash))
        return "its table is too small (" + std::to_string(f->struct_size) + " bytes)";
    if (Empty(f->id) || Empty(f->name)) return "it has no id or name";
    if (!f->probe || !f->open || !f->start || !f->pause || !f->state || !f->stop)
        return std::string(f->id) + " lacks one of probe, open, start, pause, state, stop";
    std::string settings = Family_CheckSettings(f);
    if (!settings.empty()) return std::string(f->id) + ": " + settings;
    return {};
}

const RaFamily* Family_Pick(const RaFamily* const* list, size_t count, const RaHost* host, const RaGameInfo* game,
                            std::string* why)
{
    for (size_t i = 0; i < count; i++)
    {
        const RaFamily* f = list[i];
        const std::string problem = Family_Check(f);
        if (!problem.empty())
        {
            if (why) *why += "skipped a console family: " + problem + "\n";
            continue;
        }
        if (f->probe(host, game) == 1) return f;
    }
    return nullptr;
}

bool Family_Launch(const RaFamily* f, const RaHost* host, const RaGameInfo* game, void (*beforeStart)(void*), void* ctx,
                   std::string& error, std::string* refusal)
{
    if (refusal) refusal->clear();
    if (const std::string problem = Family_Check(f); !problem.empty())
    {
        error = problem;
        return false;
    }
    char err[2048] = {};
    RaGame* g = f->open(host, game, err, sizeof(err));
    if (!g)
    {
        err[sizeof(err) - 1] = '\0';
        // a sentence that filled the room may be cut inside a letter (UTF-8): its last one goes
        if (size_t n = std::strlen(err); n == sizeof(err) - 1)
        {
            while (n && (err[n - 1] & 0xC0) == 0x80) n--;
            err[n ? n - 1 : 0] = '\0';
        }
        error = std::string(f->name) + " could not open the game" + (err[0] ? std::string(": ") + err : std::string());
        if (refusal) *refusal = err[0] ? std::string(err) : error;
        return false;
    }
    Family_SetActive(f, g);
    if (beforeStart) beforeStart(ctx);
    const int started = f->start(g);   // (gc_wii: does not return)
    // The game may be over because the family is being stopped: its stop() can still be writing the
    // save on the thread that called it, and the caller of this ends the program
    for (const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(kFamilyStopLimitMs);
         s_stopsRunning && std::chrono::steady_clock::now() < until;)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (started != RA_OK)
    {
        error = std::string(f->name) + " could not start the game (" + std::to_string(started) + ")";
        return false;
    }
    return true;
}

void Family_SetFallback(const RaFamily* f) { s_fallback = f; }

void Family_SetActive(const RaFamily* f, RaGame* g)
{
    s_game = g;   // (the game first: a command that sees the new family also sees its game)
    s_active = f;
}

const RaFamily* Family_Active() { return s_active; }
RaGame* Family_ActiveGame() { return s_game; }

void Family_Pause(bool paused)
{
    if (const RaFamily* f = Target()) f->pause(s_game, paused ? 1 : 0);
}

bool Family_Paused()
{
    const RaFamily* f = Target();
    return f && f->state(s_game) == RA_STATE_PAUSED;
}

void Family_TogglePause() { Family_Pause(!Family_Paused()); }

void Family_SetBeforeStop(void (*call)()) { s_beforeStop = call; }
void Family_SetBeforeReset(bool (*call)()) { s_beforeReset = call; }

bool Family_Stop()
{
    s_stopsRunning++;
    if (void (*call)() = s_beforeStop) call();
    const RaFamily* f = Target();
    const bool through = !f || f->stop(s_game) == RA_OK;
    s_stopsRunning--;
    return through;
}

void Family_StopThenEnd(void (*end)(bool stopped), uint32_t limitMs)
{
    const auto ended = std::make_shared<std::atomic<bool>>(false);
    const auto endOnce = [ended, end](bool stopped) { if (!ended->exchange(true)) end(stopped); };
    // (not through: it isn't ended now, as it may be in the middle of a save. Either its start() comes back after all, and the
    // program ends as after any game, or the time runs out below)
    std::thread([endOnce] {
        if (Family_Stop()) endOnce(true);
    }).detach();
    std::thread([endOnce, limitMs] {
        std::this_thread::sleep_for(std::chrono::milliseconds(limitMs));
        endOnce(false);
    }).detach();
}

void Family_ApplySettings()
{
    const RaFamily* f = Target();
    if (f && f->apply_settings) f->apply_settings(s_game);
}

void Family_OnCrash()
{
    const RaFamily* f = s_active.load();   // (only a family playing a game: no fallback here)
    if (f && f->on_crash) f->on_crash(s_game);
}

bool Family_Reset()
{
    const RaFamily* f = Target();
    if (!f || !f->reset) return false;
    if (bool (*call)() = s_beforeReset; call && !call()) return false;
    return f->reset(s_game) == RA_OK;
}

bool Family_PicturePoint(float u, float v, int areaW, int areaH, float aspect, float& x, float& y)
{
    if (areaW <= 0 || areaH <= 0 || !(aspect > 0)) return false;
    float w = (float)areaW, h = w / aspect;
    if (h > (float)areaH) h = (float)areaH, w = h * aspect;
    x = (u * (float)areaW - ((float)areaW - w) / 2) / w;
    y = (v * (float)areaH - ((float)areaH - h) / 2) / h;
    return x >= 0 && x <= 1 && y >= 0 && y <= 1;
}
