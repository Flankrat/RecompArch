// SPDX-License-Identifier: GPL-3.0-or-later
// A made-up hub: loads the Dreamcast family's library as the program does, plays a program file, and says what the
// program would have seen. No window, no sound. What happens is counted in pictures shown, not in seconds, so with
// RECOMP_DC_FAST=1 and RECOMP_DC_CLOCK=fixed the same command gives the same text on every computer.
//
// usage: family_main LIBRARY PROGRAM FOLDER [options]        FOLDER: the game's folder; saves go into FOLDER/saves
//   --code=FILE            the game's built code
//   --set=key=value        a setting (dc.key)
//   --pad=N:b,lx,ly,lt,rt  from picture N on the first controller holds this (b: RaPad's bits; "-": it isn't there)
//   --at=N:what            what: stop, reset, pause (it stands still for half a second, then goes on), die (the process ends there and
//                          then, nobody calls stop), or stop-die, pause-die (it ends as soon as that has returned)
//   --after=MS:what        the same, so many milliseconds after the start (for a program that shows no pictures any more)
//   --pads=N               this many controllers, all held the same (default 1)
//   --stop=before          the stop comes before the start
//   --count=N              only the first N pictures count for the sum over all of them (a stop comes a little later than asked)
//   --picture=FILE.ppm     the last picture
//   --sound=FILE.wav       all of the sound
// Exit status: 0 when the program ended or stopped as asked, 1 for anything else.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "family/family.h"

namespace
{
struct Hub
{
    std::map<std::string, std::string> settings;
    std::map<int, std::string> events;
    std::map<int, RaPad> pads;
    std::filesystem::path folder;
    std::vector<uint8_t> picture;
    uint32_t width = 0, height = 0;
    std::atomic<int> pictures{0}, wanted{0};        // wanted: the event the main thread has to do (its picture)
    uint64_t sound = 0, hash = 0xCBF29CE484222325ull, sound_hash = 0xCBF29CE484222325ull;       // (sound: up to picture `count` too)
    int loudest = 0;
    std::vector<int16_t> heard;                     // for --sound
    bool keep = false;
    int notices = 0, count = 1 << 30, ports = 1;
    float aspect = 0;
} hub;

int Path(const RaHost*, RaPathKind kind, char* out, size_t size)
{
    std::filesystem::path p = hub.folder;
    if (kind == RA_PATH_SAVES) p /= "saves";
    std::filesystem::create_directories(p);
    const std::u8string text = p.u8string();
    return std::snprintf(out, size, "%s", reinterpret_cast<const char*>(text.c_str())) < int(size) ? RA_OK : RA_ERR_ARGS;
}
const char* Setting(const RaHost*, const char* key)
{
    const auto it = hub.settings.find(key);
    return it == hub.settings.end() ? nullptr : it->second.c_str();
}
int Present(const RaHost*, const RaFrame* f)
{
    if (f->kind != RA_FRAME_CPU_BGRA8 || !f->pixels || f->pitch < f->width * 4) return RA_ERR_ARGS;
    hub.width = f->width, hub.height = f->height, hub.aspect = f->aspect;
    hub.picture.resize(size_t(f->width) * f->height * 3);
    for (uint32_t y = 0; y < f->height; y++)
        for (uint32_t x = 0; x < f->width; x++)
            for (int c = 0; c < 3; c++) hub.picture[(size_t(y) * f->width + x) * 3 + c] = static_cast<const uint8_t*>(f->pixels)[size_t(y) * f->pitch + x * 4 + 2 - c];
    const int n = ++hub.pictures;
    if (n <= hub.count)
        for (const uint8_t b : hub.picture) hub.hash = (hub.hash ^ b) * 0x100000001B3ull;       // over all pictures
    if (const auto it = hub.events.find(n); it != hub.events.end())
    {
        if (it->second == "die") std::puts("the process ends"), std::fflush(stdout), std::_Exit(0);
        hub.wanted = n;
    }
    if (n == 200000) std::puts("it doesn't come to an end"), std::fflush(stdout), std::_Exit(1);
    return RA_OK;
}
int Sound(const RaHost*, const RaAudioBlock* b)
{
    if (b->format != RA_SAMPLES_S16 || b->channels != 2 || b->rate != 44100) return RA_ERR_ARGS;
    hub.sound += b->frames;
    const int16_t* s = static_cast<const int16_t*>(b->samples);
    if (hub.keep) hub.heard.insert(hub.heard.end(), s, s + size_t(b->frames) * 2);
    for (uint32_t i = 0; i < b->frames * 2 && hub.pictures < hub.count; i++)
        hub.sound_hash = (hub.sound_hash ^ uint16_t(s[i])) * 0x100000001B3ull, hub.loudest = std::max(hub.loudest, std::abs(int(s[i])));
    return RA_OK;
}
int Pad(const RaHost*, uint32_t port, RaPad* out)
{
    const uint32_t size = out->struct_size;
    *out = RaPad{};
    if (auto it = hub.pads.upper_bound(hub.pictures); int(port) < hub.ports && it != hub.pads.begin()) *out = std::prev(it)->second;
    else out->connected = int(port) < hub.ports;
    return out->struct_size = size, RA_OK;
}
void Log(const RaHost*, RaLogLevel level, const char* category, const char* text)
{
    static std::mutex one;
    std::lock_guard l(one);
    std::printf("[%s %s] %s\n", category, level == RA_LOG_ERROR ? "error" : level == RA_LOG_WARN ? "warning" : "info", text);
}
void Notice(const RaHost*, RaNoticeKind, const char* title, const char* text)
{
    hub.notices++;
    std::printf("[notice] %s: %s\n", title, text);
}
}

int main(int argc, char** argv)
{
    if (argc < 4) return std::puts("usage: family_main LIBRARY PROGRAM FOLDER [options]; see the start of its source"), 1;
    std::string code, picture, sound;
    bool stop_first = false;
    int after = -1;
    hub.folder = argv[3];
    for (int i = 4; i < argc; i++)
    {
        const std::string a = argv[i];
        const auto value = [&](const char* name) { return a.rfind(name, 0) == 0 ? argv[i] + std::strlen(name) : nullptr; };
        if (const char* v = value("--code=")) code = v;
        else if (const char* v = value("--picture=")) picture = v;
        else if (const char* v = value("--sound=")) sound = v, hub.keep = true;
        else if (const char* v = value("--at=")) hub.events[std::atoi(v)] = std::strchr(v, ':') + 1;
        else if (const char* v = value("--after=")) after = std::atoi(v), hub.events[-1] = std::strchr(v, ':') + 1;
        else if (a == "--stop=before") stop_first = true;
        else if (const char* v = value("--pads=")) hub.ports = std::atoi(v);
        else if (const char* v = value("--count=")) hub.count = std::atoi(v);
        else if (const char* v = value("--set=")) { const char* is = std::strchr(v, '='); hub.settings["dc." + std::string(v, is)] = is + 1; }
        else if (const char* v = value("--pad="))
        {
            const char* at = std::strchr(v, ':') + 1;
            int n[5] = {};
            std::sscanf(at, "%i,%i,%i,%i,%i", &n[0], &n[1], &n[2], &n[3], &n[4]);
            RaPad p{};
            p.connected = *at != '-';
            p.buttons = uint16_t(n[0]), p.lx = int16_t(n[1]), p.ly = int16_t(n[2]), p.lt = uint8_t(n[3]), p.rt = uint8_t(n[4]);
            hub.pads[std::atoi(v)] = p;
        }
        else return std::printf("unknown option %s\n", argv[i]), 1;
    }
    RaHost host{};
    host.struct_size = sizeof host;
    host.abi = RA_FAMILY_ABI;
    host.path = Path, host.setting = Setting, host.present = Present, host.audio_push = Sound, host.pad = Pad, host.log = Log, host.notice = Notice;
#ifdef _WIN32
    const HMODULE library = LoadLibraryA(argv[1]);
    const auto get = library ? reinterpret_cast<RaFamilyGetFn>(reinterpret_cast<void*>(GetProcAddress(library, RA_FAMILY_GET_NAME))) : nullptr;
#else
    void* const library = dlopen(argv[1], RTLD_NOW);
    if (!library) std::puts(dlerror());
    const auto get = library ? reinterpret_cast<RaFamilyGetFn>(dlsym(library, RA_FAMILY_GET_NAME)) : nullptr;
#endif
    const RaFamily* family = get ? get(RA_FAMILY_ABI) : nullptr;
    if (!family) return std::puts("the library can't be loaded"), 1;
    if (get(RA_FAMILY_ABI + 1)) return std::puts("it takes a program of another version"), 1;
    RaGameInfo info{};
    info.struct_size = sizeof info;
    info.game_id = info.core = info.install_dir = "";
    info.console = "saturn";
    // (Windows hands over a command's words in its own old encoding; a family gets UTF-8, as from the program)
    const std::u8string game_file = std::filesystem::path(argv[2]).u8string();
    info.disc_image = reinterpret_cast<const char*>(game_file.c_str());
    info.game_code_lib = code.c_str();
    if (family->probe(&host, &info)) return std::puts("it takes another console's game"), 1;
    info.console = family->id;
    if (family->probe(&host, &info) != 1) return std::puts("it doesn't take its own game"), 1;
    char error[512] = "";
    RaGame* const game = family->open(&host, &info, error, sizeof error);
    if (!game) return std::printf("not opened: %s\n", error), 1;
    std::atomic<bool> over{false};
    int bad = 0;
    if (stop_first) family->stop(game);
    // (another thread than the console's, as in the program: a pause and a stop wait for the console)
    std::thread player([&] {
        const auto wait = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
        const auto begin = std::chrono::steady_clock::now();
        while (!over)
        {
            if (after >= 0 && std::chrono::steady_clock::now() - begin >= std::chrono::milliseconds(after)) after = -1, hub.wanted = -1;
            const int n = hub.wanted.exchange(0);
            if (!n) { wait(1); continue; }
            const std::string what = hub.events[n];
            if (what == "stop") bad += family->stop(game) != RA_OK;
            else if (what == "stop-die" || what == "pause-die")
            {
                what[0] == 's' ? family->stop(game) : family->pause(game, 1);
                std::puts("the process ends"), std::fflush(stdout), std::_Exit(0);
            }
            else if (what == "reset") family->reset(game);
            else if (what == "pause")
            {
                family->pause(game, 1);
                const int before = hub.pictures;
                bool still = true;                  // (looked at all the time: a console that only turns in a circle says "running" in between)
                for (const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(500); std::chrono::steady_clock::now() < end;)
                    still = still && family->state(game) == RA_STATE_PAUSED;
                still = still && before == hub.pictures;
                family->pause(game, 0);
                for (int i = 0; i < 200 && hub.pictures == before && !over; i++) wait(10);
                const bool on = hub.pictures > before;
                std::fprintf(stderr, "paused: %s, then %s\n", still ? "stood still" : "WENT ON", on ? "goes on" : "STAYED");
                bad += !still + !on;
            }
        }
    });
    const int result = family->start(game);
    over = true;
    player.join();
    if (family->state(game) != RA_STATE_STOPPING) bad++, std::puts("BAD: it has ended and doesn't say so");
    std::printf("== %d pictures, the last %u x %u in %.3f, all of them %016llx, %llu samples of sound (%016llx, the loudest %d), %d notices\n", int(hub.pictures), hub.width, hub.height, hub.aspect,
                static_cast<unsigned long long>(hub.hash), static_cast<unsigned long long>(hub.sound),
                static_cast<unsigned long long>(hub.sound_hash), hub.loudest, hub.notices);
    if (!picture.empty() && !hub.picture.empty())
        if (std::FILE* f = std::fopen(picture.c_str(), "wb"))
            std::fprintf(f, "P6 %u %u 255\n", hub.width, hub.height), std::fwrite(hub.picture.data(), 1, hub.picture.size(), f), std::fclose(f);
    if (!sound.empty())
        if (std::FILE* f = std::fopen(sound.c_str(), "wb"))
        {
            const uint32_t size = uint32_t(hub.heard.size() * 2), head[] = {0x46464952, size + 36, 0x45564157, 0x20746D66, 16, 2 << 16 | 1, 44100, 176400, 16 << 16 | 4, 0x61746164, size};
            std::fwrite(head, 1, sizeof head, f), std::fwrite(hub.heard.data(), 2, hub.heard.size(), f), std::fclose(f);
        }
    std::fflush(stdout);
    std::_Exit(result != RA_OK || bad ? 1 : 0);     // (the program ends its process with the game too)
}
