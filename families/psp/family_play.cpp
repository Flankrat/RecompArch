// SPDX-License-Identifier: GPL-3.0-or-later
// family_play.cpp: loads recomparch_psp as the hub does (runtime/family/family.h) with a made-up host, plays a program and stops
// it from another thread, for tests:
//
//   psp_family_play LIBRARY FOLDER CODE SECONDS [press=BUTTONS(hex)] [reset] [pause] [compiled=0] [until=FILE]
//
// FOLDER holds the program as rom.bin and gets the saves; CODE: the game's library, or "". press: held half of every second.
// until: SECONDS count from when this file is there (two minutes at most), so that whoever runs this decides when the program has got
// far enough; on a busy PC a fixed time can be over before.
// Prints how many pictures and sound pairs came in how much time, a checksum of the last picture, and what the family logged.
// Exit code 0: it opened, ran and stopped.
#include "family/family.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

static std::string s_folder, s_compiled = "1";
static std::atomic<unsigned> s_pictures{ 0 }, s_changes{ 0 }, s_buttons{ 0 };
static std::atomic<unsigned long long> s_pairs{ 0 }, s_loud{ 0 }, s_last{ 0 };
static std::chrono::steady_clock::time_point s_began;

static int Path(const RaHost*, RaPathKind, char* out, size_t size) { return std::snprintf(out, size, "%s", s_folder.c_str()) < (int)size ? RA_OK : RA_ERR_ARGS; }
static const char* Setting(const RaHost*, const char* key) { return !std::strcmp(key, "psp.compiled") ? s_compiled.c_str() : nullptr; }
static int Present(const RaHost*, const RaFrame* f)
{
    if (f->kind != RA_FRAME_CPU_BGRA8 || f->width != 480 || f->height != 272) { std::printf("a picture of another kind\n"); std::fflush(stdout); std::_Exit(4); }
    unsigned long long h = 0xCBF29CE484222325ull;
    for (uint32_t y = 0; y < f->height; y++)
        for (uint32_t x = 0; x < f->width; x++) h = (h ^ (((const uint32_t*)((const char*)f->pixels + (size_t)y * f->pitch))[x] & 0xFFFFFF)) * 0x100000001B3ull;
    if (h != s_last) s_changes++;
    s_last = h;
    s_pictures++;
    return RA_OK;
}
static int Sound(const RaHost*, const RaAudioBlock* b)
{
    s_pairs += b->frames;
    for (uint32_t i = 0; i < 2 * b->frames; i++)
    {
        const int v = ((const int16_t*)b->samples)[i];
        const unsigned long long size = (unsigned long long)(v < 0 ? -v : v);
        if (size > s_loud) s_loud = size;
    }
    return RA_OK;
}
static int Pad(const RaHost*, uint32_t port, RaPad* out)
{
    if (port) return RA_ERR_ARGS;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - s_began).count();
    out->connected = 1;
    out->buttons = ms % 1000 < 500 ? (uint16_t)s_buttons : 0;
    return RA_OK;
}
static void Log(const RaHost*, RaLogLevel level, const char* what, const char* text) { std::printf("log %d %s: %s\n", (int)level, what ? what : "", text); }
static void Notice(const RaHost*, RaNoticeKind kind, const char* title, const char* text) { std::printf("notice %d %s: %s\n", (int)kind, title, text); }

int main(int argc, char** argv)
{
    if (argc < 5) { std::printf("usage: psp_family_play LIBRARY FOLDER CODE SECONDS ...\n"); return 2; }
    bool reset = false, pause = false;
    std::string until;
    for (int i = 5; i < argc; i++)
    {
        if (!std::strncmp(argv[i], "press=", 6)) s_buttons = (unsigned)std::strtoul(argv[i] + 6, nullptr, 16);
        if (!std::strncmp(argv[i], "compiled=", 9)) s_compiled = argv[i] + 9;
        if (!std::strncmp(argv[i], "until=", 6)) until = argv[i] + 6;
        reset |= !std::strcmp(argv[i], "reset");
        pause |= !std::strcmp(argv[i], "pause");
    }
    s_folder = argv[2];
#ifdef _WIN32
    HMODULE library = LoadLibraryA(argv[1]);
    const auto get = library ? (RaFamilyGetFn)(void*)GetProcAddress(library, RA_FAMILY_GET_NAME) : nullptr;
#else
    void* library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    const auto get = library ? (RaFamilyGetFn)dlsym(library, RA_FAMILY_GET_NAME) : nullptr;
    if (!library) std::printf("%s\n", dlerror());
#endif
    if (!get) { std::printf("the library can't be loaded\n"); return 2; }
    if (get(RA_FAMILY_ABI + 1)) { std::printf("another interface version isn't refused\n"); return 2; }
    const RaFamily* family = get(RA_FAMILY_ABI);
    if (!family || std::strcmp(family->id, "psp")) return 2;

    RaHost host = {};
    host.struct_size = sizeof host;
    host.abi = RA_FAMILY_ABI;
    host.path = Path;
    host.setting = Setting;
    host.present = Present;
    host.audio_push = Sound;
    host.pad = Pad;
    host.log = Log;
    host.notice = Notice;
    const std::string rom = s_folder + "/rom.bin";
    RaGameInfo info = {};
    info.struct_size = sizeof info;
    info.game_id = "PSP00000000";
    info.console = "psp";
    info.core = "core_psp";
    info.install_dir = s_folder.c_str();
    info.disc_image = rom.c_str();
    info.game_code_lib = argv[3];
    if (!family->probe(&host, &info)) return 2;
    info.console = "ps1", info.core = "core_ps1";
    if (family->probe(&host, &info)) { std::printf("it takes another console's game\n"); return 2; }
    info.console = "psp", info.core = "core_psp";
    char why[400] = "";
    RaGame* game = family->open(&host, &info, why, sizeof why);
    if (!game) { std::printf("not opened: %s\n", why); return 1; }

    s_began = std::chrono::steady_clock::now();
    std::thread stopper([&] {
        const auto wait = [](double s) { std::this_thread::sleep_for(std::chrono::duration<double>(s)); };
        const double seconds = std::atof(argv[4]);
        for (int tries = 0; !until.empty() && tries < 12000; tries++, wait(0.01))
            if (std::FILE* f = std::fopen(until.c_str(), "rb")) { std::fclose(f); break; }
        if (pause)
        {
            family->pause(game, 1);
            wait(0.5);
            const unsigned before = s_pictures;
            wait(0.5);
            std::printf("paused: %u pictures\n", s_pictures - before);
            family->pause(game, 0);
        }
        wait(seconds / 2);
        if (reset) family->reset(game);
        wait(seconds / 2);
        char status[200] = "";
        if (family->status(game, status, sizeof status) == RA_OK) std::printf("status: %s\n", status);
        family->stop(game);
        std::_Exit(0);      // (the hub ends the process when stop is through...
    });
    stopper.detach();
    family->start(game);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_began).count();
    std::printf("pictures %u in %.2f s (%.2f a second), changed %u, last %016llx, sound %llu pairs, loudest %llu\n", (unsigned)s_pictures, took, s_pictures / took, (unsigned)s_changes,
                (unsigned long long)s_last, (unsigned long long)s_pairs, (unsigned long long)s_loud);
    std::fflush(stdout);
    std::_Exit(0);      // ...and runtime/main.cpp when start returns, whichever comes first: neither waits for the other)
}
