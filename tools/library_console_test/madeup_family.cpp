// SPDX-License-Identifier: GPL-3.0-or-later
// A made-up console as a library beside the program: a coloured picture 60 times a second, a tone, two pads and a save, from a
// game file of 12 bytes. It shows the whole way through the hub without any real console (cmake -DRECOMP_MADEUP_CONSOLE=ON).
#include "family/family.h"
#include "madeup_game.h"
#include "madeup_settings.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

struct RaGame
{
    const RaHost* host = nullptr;
    uint32_t seed = 0, value = 1, presses = 0, frames = 0;
    const MadeupGame* code = nullptr;
    fs::path save;
    std::atomic<bool> stop{ false }, paused{ false }, reset{ false }, high{ false };
    std::atomic<int> state{ RA_STATE_STARTING };
};

namespace
{
fs::path Utf8(const char* text) { return fs::path(reinterpret_cast<const char8_t*>(text)); }
void Say(RaGame* g, const std::string& text) { g->host->log(g->host, RA_LOG_INFO, "madeup", text.c_str()); }
void Save(RaGame* g) { std::ofstream(g->save, std::ios::binary).write(reinterpret_cast<const char*>(&g->presses), 4); }
// MADEUP_SLOW_SAVE=<ms>: like a console that writes its save only when it is stopped, and needs that long for it
int SlowSaveMs() { const char* v = std::getenv("MADEUP_SLOW_SAVE"); return v ? std::atoi(v) : 0; }
bool SettingIs(const RaHost* h, const char* key, const char* value) { const char* v = h->setting(h, key); return v && !std::strcmp(v, value); }

int Probe(const RaHost*, const RaGameInfo* game) { return game->console && !std::strcmp(game->console, "madeup") ? 1 : 0; }

const MadeupGame* Load(const char* file)
{
    using Get = const MadeupGame* (*)();
#ifdef _WIN32
    const HMODULE m = LoadLibraryW(Utf8(file).wstring().c_str());
    const Get get = m ? reinterpret_cast<Get>(reinterpret_cast<void*>(GetProcAddress(m, "recomp_madeup_game"))) : nullptr;
#else
    void* m = dlopen(file, RTLD_NOW | RTLD_LOCAL);
    const Get get = m ? reinterpret_cast<Get>(dlsym(m, "recomp_madeup_game")) : nullptr;
#endif
    return get ? get() : nullptr;
}

RaGame* Open(const RaHost* host, const RaGameInfo* game, char* err, size_t size)
{
    std::ifstream in(Utf8(game->disc_image), std::ios::binary);
    unsigned char rom[12] = {};
    if (!in.read(reinterpret_cast<char*>(rom), 12) || std::memcmp(rom, "MADE-UP", 8) != 0)
    {
        std::snprintf(err, size, "%s is no made-up game", game->disc_image);
        return nullptr;
    }
    auto* g = new RaGame;
    g->host = host;
    g->seed = rom[8] | rom[9] << 8 | rom[10] << 16 | uint32_t(rom[11]) << 24;
    char folder[4096];
    if (host->path(host, RA_PATH_SAVES, folder, sizeof(folder)) != RA_OK) { std::snprintf(err, size, "no folder for saves"); delete g; return nullptr; }
    g->save = Utf8(folder) / "madeup.sav";
    std::ifstream(g->save, std::ios::binary).read(reinterpret_cast<char*>(&g->presses), 4);
    Say(g, "save loaded: " + std::to_string(g->presses) + " presses; file " + game->disc_image);
    if (SettingIs(host, "madeup.compiled", "0")) Say(g, "compiled code: switched off");
    else if (const MadeupGame* code = Load(game->game_code_lib); code && code->abi == 1 && code->seed == g->seed) { g->code = code; Say(g, "compiled code: in use"); }
    else Say(g, "compiled code: can't be used. Build it again");
    g->high = SettingIs(host, "madeup.tone", "high");
    return g;
}

int Start(RaGame* g)
{
    using Clock = std::chrono::steady_clock;
    std::vector<uint32_t> pixels(320 * 240);
    std::vector<int16_t> sound(800);
    uint16_t before[2] = {};
    uint32_t phase = 0, compiled = 0;
    g->state = RA_STATE_RUNNING;
    for (auto due = Clock::now(); !g->stop;)
    {
#ifdef _WIN32
        for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);)   // (the host's window lives on this thread)
        {
            if (m.message == WM_QUIT) g->stop = true;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
#endif
        if (g->paused) { g->state = RA_STATE_PAUSED; std::this_thread::sleep_for(std::chrono::milliseconds(5)); due = Clock::now(); continue; }
        g->state = RA_STATE_RUNNING;
        if (g->reset.exchange(false)) { g->value = 1; Say(g, "reset"); }
        for (uint32_t port = 0; port < 2; port++)
        {
            RaPad pad{};
            pad.struct_size = sizeof(pad);
            const uint16_t now = g->host->pad(g->host, port, &pad) == RA_OK && pad.connected ? pad.buttons : 0;
            if (now & ~before[port] & 0x1000)   // (A)
            {
                g->presses++;
                if (!SlowSaveMs()) Save(g);
                Say(g, "press " + std::to_string(g->presses) + " from pad " + std::to_string(port + 1));
            }
            before[port] = now;
        }
        g->value = g->code ? g->code->step(g->value) : g->value * 1664525u + g->seed;
        compiled += g->code != nullptr;
        if (++g->frames % 120 == 0)
            Say(g, "frame " + std::to_string(g->frames) + ", value " + std::to_string(g->value) + ", instructions: " + (compiled == g->frames ? "100.0" : "0.0") + " % compiled");
        const uint32_t bar = g->frames % 320;
        for (uint32_t y = 0; y < 240; y++)
            for (uint32_t x = 0; x < 320; x++) pixels[y * 320 + x] = 0xFF000000 | (x / 8 == bar / 8 ? 0xFFFFFF : (g->seed & 0xFFFFFF) + (y / 48) * 0x101010);
        for (int i = 0; i < 800; i++, phase++) sound[i] = (phase / (g->high ? 27 : 55)) & 1 ? 4000 : -4000;
        RaAudioBlock block{};
        block.struct_size = sizeof(block);
        block.format = RA_SAMPLES_S16;
        block.samples = sound.data();
        block.frames = 800;
        block.channels = 1;
        block.rate = 48000;
        g->host->audio_push(g->host, &block);
        RaFrame frame{};
        frame.struct_size = sizeof(frame);
        frame.kind = RA_FRAME_CPU_BGRA8;
        frame.width = 320;
        frame.height = 240;
        frame.aspect = 4.0f / 3;
        frame.pixels = pixels.data();
        frame.pitch = 320 * 4;
        g->host->present(g->host, &frame);
        due += std::chrono::microseconds(16667);
        if (Clock::now() > due + std::chrono::milliseconds(200)) due = Clock::now();
        std::this_thread::sleep_until(due);
    }
    g->state = RA_STATE_STOPPING;
    return RA_OK;
}

int Pause(RaGame* g, int paused) { g->paused = paused != 0; return RA_OK; }
RaRunState State(RaGame* g) { return RaRunState(g->state.load()); }
int Reset(RaGame* g) { g->reset = true; return RA_OK; }
int Apply(RaGame* g) { g->high = SettingIs(g->host, "madeup.tone", "high"); return RA_OK; }
int Stop(RaGame* g)
{
    g->stop = true;
    for (int i = 0; i < 400 && g->state == RA_STATE_RUNNING; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (const int ms = SlowSaveMs())
    {
        Say(g, "saving, for " + std::to_string(ms) + " ms");
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        Save(g);
        Say(g, "saved on Stop");
    }
    return RA_OK;
}
}   // namespace

extern "C" RA_FAMILY_EXPORT const RaFamily* ra_family_get(uint32_t abi)
{
    static const RaFamily family = [] {
        RaFamily f{};
        f.struct_size = sizeof(f);
        f.abi = RA_FAMILY_ABI;
        f.id = "madeup";
        f.name = "Made-up Console";
        f.settings = kMadeupSettings;
        f.setting_count = MADEUP_SETTING_COUNT;
        f.probe = Probe, f.open = Open, f.start = Start, f.pause = Pause, f.state = State, f.reset = Reset, f.apply_settings = Apply, f.stop = Stop;
        return f;
    }();
    return abi == RA_FAMILY_ABI ? &family : nullptr;
}
