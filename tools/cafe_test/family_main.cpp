// SPDX-License-Identifier: GPL-3.0-or-later
// A made-up hub: loads the Wii U library as the program does, plays a game folder made by
// tools/build_cafe_game.py, and says what the program would have seen. No window, no sound.
//
// Usage: <program> <recomparch_wiiu library> <folder>/cafe_image.bin <folder for saves>
//            [--seconds=n]         asks the game to stop after n seconds (else: until it ends by itself)
//            [--pause=n]           after n seconds it is paused for half a second; no picture may come then
//            [--press=n:buttons]   presses these pad buttons (RaPad's bits) after n seconds
//            [--set=key=value]...  a setting, e.g. screen=gamepad
//            [--picture=<file.ppm>] writes the last picture
// Exit status: 0 when the game ended or stopped as asked, 1 for anything else.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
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
std::map<std::string, std::string> s_settings;
std::string s_saves;
std::mutex s_lock;
std::vector<unsigned char> s_picture;
unsigned s_width, s_height;
std::atomic<int> s_pictures{ 0 }, s_notices{ 0 };
std::atomic<unsigned> s_buttons{ 0 };

RaHost Host()
{
    RaHost h{};
    h.struct_size = sizeof h;
    h.abi = RA_FAMILY_ABI;
    h.path = [](const RaHost*, RaPathKind, char* out, size_t size) {
        return std::snprintf(out, size, "%s", s_saves.c_str()) < (int)size ? RA_OK : RA_ERR_ARGS;
    };
    h.setting = [](const RaHost*, const char* key) -> const char* {
        const auto it = s_settings.find(key);
        return it == s_settings.end() ? nullptr : it->second.c_str();
    };
    h.present = [](const RaHost*, const RaFrame* f) {
        if (f->kind != RA_FRAME_CPU_BGRA8) return RA_ERR_UNSUPPORTED;
        std::lock_guard lock(s_lock);
        s_width = f->width;
        s_height = f->height;
        s_picture.resize((size_t)s_width * s_height * 3);
        for (unsigned y = 0; y < s_height; y++)
            for (unsigned x = 0; x < s_width; x++)
                for (int c = 0; c < 3; c++)
                    s_picture[((size_t)y * s_width + x) * 3 + c] = ((const unsigned char*)f->pixels)[(size_t)y * f->pitch + x * 4 + 2 - c];
        s_pictures++;
        return RA_OK;
    };
    h.frame_target = [](const RaHost*, RaFrameTarget*) { return RA_ERR_UNSUPPORTED; };
    h.audio_push = [](const RaHost*, const RaAudioBlock*) { return RA_OK; };
    h.pad = [](const RaHost*, uint32_t port, RaPad* pad) {
        const uint32_t size = pad->struct_size;
        *pad = {};
        pad->struct_size = size;
        pad->connected = port == 0;
        pad->buttons = (uint16_t)s_buttons;
        return RA_OK;
    };
    h.rumble = [](const RaHost*, uint32_t, uint16_t, uint16_t) { return RA_OK; };
    h.log = [](const RaHost*, RaLogLevel level, const char*, const char* text) {
        static const char* const kLevels[] = { "debug", "info", "warning", "error" };
        std::printf("[%s] %s\n", kLevels[level], text);
        std::fflush(stdout);
    };
    h.notice = [](const RaHost*, RaNoticeKind, const char* title, const char* text) {
        s_notices++;
        std::printf("[notice] %s: %s\n", title, text);
    };
    h.crash_note = [](const RaHost*, const char*, const char*) {};
    return h;
}
void Wait(double seconds) { std::this_thread::sleep_for(std::chrono::duration<double>(seconds)); }
}

int main(int argc, char** argv)
{
    if (argc < 4)
    {
        std::puts("usage: <library> <cafe_image.bin> <folder for saves> [options]");
        return 1;
    }
    double seconds = 0, pause = 0, press = 0;
    unsigned buttons = 0;
    std::string picture;
    s_saves = argv[3];
    for (int i = 4; i < argc; i++)
    {
        const std::string a = argv[i];
        if (a.starts_with("--seconds=")) seconds = std::atof(a.c_str() + 10);
        else if (a.starts_with("--pause=")) pause = std::atof(a.c_str() + 8);
        else if (a.starts_with("--press=")) { press = std::atof(a.c_str() + 8); buttons = (unsigned)std::strtoul(a.c_str() + a.find(':') + 1, nullptr, 0); }
        else if (a.starts_with("--picture=")) picture = a.substr(10);
        else if (a.starts_with("--set=")) { const size_t at = a.find('=', 6); s_settings["wiiu." + a.substr(6, at - 6)] = a.substr(at + 1); }
        else { std::printf("unknown option %s\n", argv[i]); return 1; }
    }
#ifdef _WIN32
    HMODULE library = LoadLibraryA(argv[1]);
    const auto get = library ? (RaFamilyGetFn)GetProcAddress(library, RA_FAMILY_GET_NAME) : nullptr;
#else
    void* library = dlopen(argv[1], RTLD_NOW);
    if (!library) std::puts(dlerror());
    const auto get = library ? (RaFamilyGetFn)dlsym(library, RA_FAMILY_GET_NAME) : nullptr;
#endif
    const RaFamily* family = get ? get(RA_FAMILY_ABI) : nullptr;
    if (!family) { std::puts("the library can't be loaded"); return 1; }
    static const RaHost host = Host();
    RaGameInfo info{};
    info.struct_size = sizeof info;
    info.game_id = "";
    info.console = family->id;
    info.core = "";
    info.install_dir = "";
    info.disc_image = argv[2];
    info.game_code_lib = argv[1];
    char error[512] = "";
    if (family->probe(&host, &info) != 1) { std::puts("it does not want the game"); return 1; }
    RaGame* game = family->open(&host, &info, error, sizeof error);
    if (!game) { std::printf("not opened: %s\n", error); return 1; }
    std::atomic<bool> over{ false };
    int bad = 0;
    std::thread player([&] {
        double now = 0;
        const auto until = [&](double then) { while (now < then && !over) { Wait(0.02); now += 0.02; } return !over; };
        if (press && until(press)) { s_buttons = buttons; Wait(0.2); s_buttons = 0; }
        if (pause && until(pause))
        {
            family->pause(game, 1);
            // (pictures may still be on their way, on a busy PC for longer)
            int before = -1;
            for (int tries = 0; tries < 10 && before != s_pictures; tries++) { before = s_pictures; Wait(0.3); }
            before = s_pictures;
            Wait(0.5);
            const bool still = s_pictures == before && family->state(game) == RA_STATE_PAUSED;
            std::printf("paused: %s\n", still ? "stood still" : "WENT ON");
            bad += !still;
            family->pause(game, 0);
            Wait(1);
            std::printf("resumed: %s\n", s_pictures > before ? "goes on" : "STAYED");
            bad += s_pictures <= before;
        }
        if (seconds && until(seconds))
        {
            const int stopped = family->stop(game);
            std::printf("stop: %d\n", stopped);
            bad += stopped != RA_OK;
        }
    });
    const int started = family->start(game);
    over = true;
    player.join();
    std::printf("pictures: %d, last %u x %u\n", (int)s_pictures, s_width, s_height);
    if (!picture.empty() && !s_picture.empty())
        if (FILE* file = std::fopen(picture.c_str(), "wb"))
        {
            std::fprintf(file, "P6 %u %u 255\n", s_width, s_height);
            std::fwrite(s_picture.data(), 1, s_picture.size(), file);
            std::fclose(file);
        }
    std::fflush(stdout);
    std::_Exit(started != RA_OK || bad || s_notices ? 1 : 0);     // (the program ends its process with the game too)
}
