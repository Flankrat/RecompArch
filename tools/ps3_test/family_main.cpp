// SPDX-License-Identifier: GPL-3.0-or-later
// A made-up hub (like tools/cafe_test/family_main.cpp): loads the PlayStation 3 library as the program does, plays a
// program file and says what the program would have seen and heard. No window, no sound. For tools/tests/test_ps3_family.py.
//
// Usage: <program> <recomparch_ps3 library> <program.elf> <its code library, or -> <folder for saves>
//            [--seconds=n]     asks the game to stop after n seconds (else: until it ends by itself)
//            [--stop-early]    asks it to stop before it is started
//            [--stop-paused]   pauses it before that
//            [--pause=n]       after n seconds it is paused for a while: neither picture nor sound may come then
//            [--pads=n:pad;pad...] after n seconds one after the other, each let go in between, both once the program has said so; a pad is buttons,lx,ly,rx,ry,lt,rt
//            [--interpreted]   the setting
//            [--leave]         ends the process as soon as stop() or start() has returned, as the program does, whatever the other one is doing
//            [--pictures=FOLDER] writes every picture shown as 0.ppm, 1.ppm...
// Exit status: 0 when the game ended or stopped as asked, 1 for anything else.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "../../runtime/family/family.h"

namespace
{
std::string s_saves, s_folder;
bool s_interpreted = false;
std::mutex s_lock;
std::atomic<int> s_pictures{ 0 }, s_blocks{ 0 };
uint32_t s_first = 0, s_width = 0, s_height = 0; // the newest picture's first pixel and size; under s_lock
int s_reds = 0;                                  // pictures whose first pixel is more red than blue
float s_loudest[2] = {};
int s_crossings = 0;
float s_before = 0;
RaPad s_pad{};
std::atomic<int> s_seen{ 0 }; // how often the program has said that its pad changed
std::atomic<bool> s_begun{ false }; // the program has said its first word

void SavePicture(const RaFrame& f, int number)
{
    std::FILE* const file = std::fopen((s_folder + "/" + std::to_string(number) + ".ppm").c_str(), "wb");
    if (!file) return;
    std::fprintf(file, "P6\n%u %u\n255\n", f.width, f.height);
    std::vector<unsigned char> line(size_t(f.width) * 3);
    for (uint32_t y = 0; y < f.height; y++)
    {
        const unsigned char* const from = static_cast<const unsigned char*>(f.pixels) + size_t(y) * f.pitch;
        for (uint32_t x = 0; x < f.width; x++)
            for (int k = 0; k < 3; k++) line[x * 3 + size_t(k)] = from[x * 4 + 2 - size_t(k)];
        std::fwrite(line.data(), 1, line.size(), file);
    }
    std::fclose(file);
}
RaHost Host()
{
    RaHost h{};
    h.struct_size = sizeof h;
    h.abi = RA_FAMILY_ABI;
    h.path = [](const RaHost*, RaPathKind, char* out, size_t size) { return std::snprintf(out, size, "%s", s_saves.c_str()) < int(size) ? RA_OK : RA_ERR_ARGS; };
    h.setting = [](const RaHost*, const char* key) -> const char* { return std::strcmp(key, "ps3.code") ? nullptr : s_interpreted ? "interpreted" : "compiled"; };
    h.present = [](const RaHost*, const RaFrame* f) {
        if (f->kind != RA_FRAME_CPU_BGRA8) return RA_ERR_UNSUPPORTED;
        std::lock_guard lock(s_lock);
        std::memcpy(&s_first, f->pixels, 4);
        s_width = f->width, s_height = f->height;
        s_reds += (s_first >> 16 & 255) > (s_first & 255);
        if (!s_folder.empty()) SavePicture(*f, s_pictures);
        s_pictures++;
        return RA_OK;
    };
    h.frame_target = [](const RaHost*, RaFrameTarget*) { return RA_ERR_UNSUPPORTED; };
    h.audio_push = [](const RaHost*, const RaAudioBlock* b) {
        if (b->format != RA_SAMPLES_F32 || b->channels != 2 || b->rate != 48000) return RA_ERR_ARGS;
        std::lock_guard lock(s_lock);
        const float* const v = static_cast<const float*>(b->samples);
        for (uint32_t k = 0; k < b->frames; k++)
        {
            for (int c = 0; c < 2; c++) s_loudest[c] = std::max(s_loudest[c], std::fabs(v[2 * k + uint32_t(c)]));
            s_crossings += (v[2 * k] > 0) != (s_before > 0);
            s_before = v[2 * k];
        }
        s_blocks++;
        return RA_OK;
    };
    h.pad = [](const RaHost*, uint32_t port, RaPad* pad) {
        const uint32_t size = pad->struct_size;
        {
            std::lock_guard lock(s_lock);
            *pad = s_pad;
        }
        pad->struct_size = size;
        pad->connected = port == 0;
        return RA_OK;
    };
    h.rumble = [](const RaHost*, uint32_t port, uint16_t low, uint16_t high) {
        if (port == 0) std::printf("rumble %u %u\n", low, high);
        return RA_OK;
    };
    h.log = [](const RaHost*, RaLogLevel level, const char*, const char* text) {
        static const char* const kLevels[] = { "debug", "info", "warning", "error" };
        std::printf("[%s] %s\n", kLevels[level], text);
        std::fflush(stdout);
        if (std::strstr(text, "[program] ")) s_begun = true;
        if (std::strstr(text, "buttons ") || std::strstr(text, "sticks ")) s_seen++;
    };
    h.notice = [](const RaHost*, RaNoticeKind, const char* title, const char* text) { std::printf("[notice] %s: %s\n", title, text), std::fflush(stdout); };
    h.crash_note = [](const RaHost*, const char*, const char*) {};
    return h;
}
void Wait(double seconds) { std::this_thread::sleep_for(std::chrono::duration<double>(seconds)); }
} // namespace

int main(int argc, char** argv)
{
    if (argc < 5) return std::puts("usage: <library> <program.elf> <code library or -> <folder for saves> [options]"), 1;
    double seconds = 0, pause = 0, press = 0;
    bool early = false, paused = false, leave = false;
    std::vector<RaPad> pads;
    s_saves = argv[4];
    for (int i = 5; i < argc; i++)
    {
        const std::string a = argv[i];
        if (a.starts_with("--seconds=")) seconds = std::atof(a.c_str() + 10);
        else if (a == "--stop-early") early = true;
        else if (a == "--stop-paused") paused = true;
        else if (a.starts_with("--pause=")) pause = std::atof(a.c_str() + 8);
        else if (a == "--interpreted") s_interpreted = true;
        else if (a == "--leave") leave = true;
        else if (a.starts_with("--pictures=")) s_folder = a.substr(11);
        else if (a.starts_with("--pads="))
        {
            press = std::atof(a.c_str() + 7);
            for (size_t at = a.find(':'); at != std::string::npos; at = a.find(';', at + 1))
            {
                int v[7] = {};
                std::sscanf(a.c_str() + at + 1, "%i,%i,%i,%i,%i,%i,%i", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]);
                RaPad pad{};
                pad.buttons = uint16_t(v[0]);
                pad.lx = int16_t(v[1]), pad.ly = int16_t(v[2]), pad.rx = int16_t(v[3]), pad.ry = int16_t(v[4]);
                pad.lt = uint8_t(v[5]), pad.rt = uint8_t(v[6]);
                pads.push_back(pad);
            }
        }
        else return std::printf("unknown option %s\n", argv[i]), 1;
    }
#ifdef _WIN32
    HMODULE library = LoadLibraryA(argv[1]);
    const auto get = library ? reinterpret_cast<RaFamilyGetFn>(reinterpret_cast<void*>(GetProcAddress(library, RA_FAMILY_GET_NAME))) : nullptr;
#else
    void* library = dlopen(argv[1], RTLD_NOW);
    if (!library) std::puts(dlerror());
    const auto get = library ? reinterpret_cast<RaFamilyGetFn>(dlsym(library, RA_FAMILY_GET_NAME)) : nullptr;
#endif
    const RaFamily* family = get ? get(RA_FAMILY_ABI) : nullptr;
    if (!family) return std::puts("the library can't be loaded"), 1;
    static const RaHost host = Host();
    RaGameInfo info{};
    info.struct_size = sizeof info;
    info.game_id = info.core = info.install_dir = "";
    info.console = family->id;
    info.disc_image = argv[2];
    info.game_code_lib = std::strcmp(argv[3], "-") ? argv[3] : "";
    char error[512] = "";
    if (family->probe(&host, &info) != 1) return std::puts("it does not want the game"), 1;
    RaGame* const game = family->open(&host, &info, error, sizeof error);
    if (!game) return std::printf("not opened: %s\n", error), 1;
    std::atomic<bool> over{ false };
    std::atomic<int> bad{ 0 };
    const auto stop = [&] {
        const int stopped = family->stop(game);
        std::printf("stop: %d\n", stopped);
        bad += stopped != RA_OK;
        std::fflush(stdout);
        if (leave) std::_Exit(stopped != RA_OK);
    };
    if (early) stop();
    std::thread player([&] {
        // (all times count from the program's first word: a busy PC may need longer than them to load it; one that says nothing gets a minute)
        for (int k = 0; k < 6000 && !s_begun && !over; k++) Wait(0.01);
        const auto begun = std::chrono::steady_clock::now();
        const auto until = [&](double then) {
            while (!over && std::chrono::steady_clock::now() - begun < std::chrono::duration<double>(then)) Wait(0.01);
            return !over;
        };
        if (press && until(press))
            for (const RaPad& pad : pads)
                for (const RaPad& now : { pad, RaPad{} })
                {
                    // (held until the program has seen it, however slow the PC is; a program that never does gets a minute)
                    const int before = s_seen;
                    { std::lock_guard lock(s_lock); s_pad = now; }
                    for (int k = 0; k < 6000 && s_seen == before && !over; k++) Wait(0.01);
                    Wait(0.05);
                }
        if (pause && until(pause))
        {
            family->pause(game, 1);
            // (what was on its way may still come, on a busy PC for longer)
            int pictures, blocks, tries = 0;
            do pictures = s_pictures, blocks = s_blocks, Wait(0.3);
            while ((pictures != s_pictures || blocks != s_blocks) && ++tries < 20);
            pictures = s_pictures, blocks = s_blocks;
            Wait(0.7);
            const bool still = pictures == s_pictures && blocks == s_blocks && family->state(game) == RA_STATE_PAUSED;
            std::printf("paused: %s\n", still ? "stood still" : "WENT ON");
            family->pause(game, 0);
            for (tries = 0; tries < 500 && (pictures == s_pictures || blocks == s_blocks); tries++) Wait(0.02);
            const bool on = pictures != s_pictures && blocks != s_blocks && family->state(game) == RA_STATE_RUNNING;
            std::printf("resumed: %s\n", on ? "goes on" : "STAYED");
            bad += !still + !on;
        }
        if (seconds && until(seconds))
        {
            if (paused) family->pause(game, 1);
            stop();
        }
    });
    const int started = family->start(game);
    if (leave) std::_Exit(started != RA_OK);
    over = true;
    player.join();
    std::lock_guard lock(s_lock);
    std::printf("pictures: %d, last %u x %u %08X, red %d\n", int(s_pictures), s_width, s_height, s_first, s_reds);
    std::printf("sound: %d blocks, loudest %.2f %.2f, %d changes of sign\n", int(s_blocks), s_loudest[0], s_loudest[1], s_crossings);
    std::fflush(stdout);
    std::_Exit(started != RA_OK || bad ? 1 : 0); // (the program ends its process with the game too)
}
