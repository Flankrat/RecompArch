// SPDX-License-Identifier: GPL-3.0-or-later
// A made-up hub: loads the Wii U library as the program does, plays a game folder made by
// tools/build_cafe_game.py, and says what the program would have seen. No window, no sound.
//
// Usage: <program> <recomparch_wiiu library> <folder>/cafe_image.bin <folder for saves>
//        (or, with --code, a .rpx file or a program's folder in place of cafe_image.bin)
//            [--code=<library>]    what tools/cafe_library.py made of it
//            [--seconds=n]         asks the game to stop after n seconds (else: until it ends by itself)
//            [--after=words:n]     asks it to stop n seconds after the game has said a line that begins with these words (with a
//                                  fixed time a busy PC can be stopped before the game got there). It never says them: after a minute
//            [--stop-early=when]   asks it to stop before it is started (before) or while it is being loaded (loading)
//            [--pause=n]           after n seconds it is paused for half a second; no picture may come then, and a button
//                                  pressed and let go in it must not reach the game
//            [--stop-paused=n]     pauses it after n seconds and asks it to stop then
//            [--press=n:buttons]   presses these pad buttons (RaPad's bits) after n seconds, as --each does
//            [--each=n:pad;pad...] after n seconds one after the other, each held until the game has written
//                                  "pressed ..." and let go until it has written "released ..."; a pad is
//                                  buttons,lx,ly,rx,ry,lt,rt
//            [--play=n:pad;pad...]  the same for a real game, which says nothing: each held for 0.3 s, then half a second of nothing
//            [--touch=n:x,y;x,y..] after n seconds touches these places of the picture one after the other (RaPointer's x, y)
//            [--then-set=n:key=value] after n seconds the hub saves this setting while the game plays
//            [--ends-like-main]    ends the process as soon as start() returns, as runtime/main.cpp does
//            [--set=key=value]...  a setting, e.g. display=gamepad (this hub knows that and the television only)
//            [--picture=<file.ppm>] writes the last picture
//            [--seen=<file>]       writes a number for each different picture (p) and block of sound (s) that came: two runs of one
//                                  program, compiled and interpreted, can be compared that way although their timing differs
// Exit status: 0 when the game ended or stopped as asked, 1 for anything else.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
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
std::atomic<int> s_pictures{ 0 }, s_notices{ 0 }, s_pressed{ 0 }, s_released{ 0 }, s_looks{ 0 };
std::atomic<uint64_t> s_soundFrames{ 0 };    // the sound the family pushed, as a host's status line counts it
std::atomic<int> s_soundPeak{ 0 }, s_soundChannels{ 0 }, s_soundRate{ 0 };
RaPad s_pad{};                       // under s_lock
RaPointer s_pointer{};               // under s_lock
bool s_lists = false;                // --seen
std::set<uint64_t> s_seenPictures, s_seenSound;     // under s_lock
std::string s_words;                 // --after's, with the "] " before a line of the game's
std::atomic<bool> s_said{ false };
std::atomic<int> s_shakes{ 0 };      // how often the pad began to shake

uint64_t NumberOf(const void* bytes, size_t size)        // (FNV-1a over words of 8 bytes)
{
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i + 8 <= size; i += 8)
    {
        uint64_t word;
        std::memcpy(&word, (const char*)bytes + i, 8);
        h = (h ^ word) * 1099511628211ull;
        h ^= h >> 29;
    }
    return h;
}
bool GamePadShown(const RaHost* host)
{
    const char* shown = host->setting(host, "wiiu.display");
    return shown && !std::strcmp(shown, "gamepad");
}
RaHost Host()
{
    RaHost h{};
    h.struct_size = sizeof h;
    h.abi = RA_FAMILY_ABI;
    h.path = [](const RaHost*, RaPathKind, char* out, size_t size) {
        return std::snprintf(out, size, "%s", s_saves.c_str()) < (int)size ? RA_OK : RA_ERR_ARGS;
    };
    h.setting = [](const RaHost*, const char* key) -> const char* {
        std::lock_guard lock(s_lock);        // (its text stays where it is: entries are only added)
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
        if (s_lists) s_seenPictures.insert(NumberOf(s_picture.data(), s_picture.size()));
        return RA_OK;
    };
    h.set_screens = [](const RaHost*, uint32_t count, const RaScreenInfo* const* screens) {
        return count == 2 && !screens[0]->touch && screens[1]->touch && screens[1]->width == 854 && screens[1]->height == 480 ? RA_OK : RA_ERR_ARGS;
    };
    h.present_screens = [](const RaHost* host, uint32_t count, const RaScreenFrame* const* frames) {
        for (uint32_t i = 0; i < count; i++)
            if (frames[i]->state == RA_SCREEN_NEW && frames[i]->screen == (GamePadShown(host) ? 1u : 0u)) return host->present(host, frames[i]->frame);
        return RA_OK;
    };
    h.touch = [](const RaHost* host, uint32_t screen, RaTouch* const* out, uint32_t) {
        RaPointer p{};
        p.struct_size = sizeof p;
        if (screen != 1 || !GamePadShown(host) || host->pointer(host, 0, &p) != RA_OK || !p.valid || !(p.buttons & 1)) return 0;
        out[0]->x = (p.x + 1) / 2 * 854;
        out[0]->y = (1 - p.y) / 2 * 480;
        return 1;
    };
    h.frame_target = [](const RaHost*, RaFrameTarget*) { return RA_ERR_UNSUPPORTED; };
    h.audio_push = [](const RaHost*, const RaAudioBlock* b) {
        if (b->format != RA_SAMPLES_S16) return RA_ERR_UNSUPPORTED;
        const int16_t* s = (const int16_t*)b->samples;
        int peak = s_soundPeak;
        for (uint32_t k = 0; k < b->frames * b->channels; k++) peak = (std::max)(peak, s[k] < 0 ? -(int)s[k] : (int)s[k]);
        s_soundPeak = peak;
        if (s_lists && peak) { std::lock_guard lock(s_lock); s_seenSound.insert(NumberOf(s, (size_t)b->frames * b->channels * 2)); }
        s_soundFrames += b->frames;
        s_soundChannels = (int)b->channels;
        s_soundRate = (int)b->rate;
        return RA_OK;
    };
    h.pad = [](const RaHost*, uint32_t port, RaPad* pad) {
        const uint32_t size = pad->struct_size;
        {
            s_looks++;
            std::lock_guard lock(s_lock);
            *pad = s_pad;
        }
        pad->struct_size = size;
        pad->connected = port == 0;
        return RA_OK;
    };
    h.rumble = [](const RaHost*, uint32_t port, uint16_t low, uint16_t high) { s_shakes += port == 0 && (low || high); return RA_OK; };
    h.pointer = [](const RaHost*, uint32_t, RaPointer* pointer) {
        const uint32_t size = pointer->struct_size;
        std::lock_guard lock(s_lock);
        *pointer = s_pointer;
        pointer->struct_size = size;
        return RA_OK;
    };
    h.log = [](const RaHost*, RaLogLevel level, const char*, const char* text) {
        static const char* const kLevels[] = { "debug", "info", "warning", "error" };
        std::printf("[%s] %s\n", kLevels[level], text);
        std::fflush(stdout);
        s_pressed += std::strstr(text, "] pressed ") != nullptr;
        s_released += std::strstr(text, "] released ") != nullptr;
        if (!s_words.empty() && std::strstr(text, s_words.c_str())) s_said = true;
    };
    h.notice = [](const RaHost*, RaNoticeKind, const char* title, const char* text) {
        s_notices++;
        std::printf("[notice] %s: %s\n", title, text);
    };
    h.crash_note = [](const RaHost*, const char*, const char*) {};
    return h;
}
void Wait(double seconds) { std::this_thread::sleep_for(std::chrono::duration<double>(seconds)); }
void Press(const RaPad& pad, double seconds)
{
    { std::lock_guard lock(s_lock); s_pad = pad; }
    Wait(seconds);
    { std::lock_guard lock(s_lock); s_pad = {}; }
}
}

// Gives the pad and waits for the game's answer, one more in `count`. (A game looks at the pad as often as it gets
// to it: with a fixed time a busy PC can let go and press the next button between two looks.)
bool Answered(const RaPad& pad, const std::atomic<int>& count, const std::atomic<bool>& over)
{
    const int before = count;
    { std::lock_guard lock(s_lock); s_pad = pad; }
    for (int tries = 0; tries < 6000 && !over; tries++, Wait(0.005))
        if (count > before) return true;
    std::puts("the game did not answer to the pad");
    return false;
}

int main(int argc, char** argv)
{
    if (argc < 4)
    {
        std::puts("usage: <library> <cafe_image.bin> <folder for saves> [options]");
        return 1;
    }
    bool endsLikeMain = false, endsAtStop = false;     // (endsAtStop: as the program does when the player ends a game, family_host.cpp)
    double seconds = 0, after = 0, pause = 0, press = 0, each = 0, stopPaused = 0;
    RaPad button{};
    std::vector<RaPad> pads;
    std::string picture, early, code, laterKey, laterValue, seen;
    double touch = 0, later = 0, play = 0;
    std::vector<RaPad> played;
    std::vector<RaPointer> places;
    s_saves = argv[3];
    for (int i = 4; i < argc; i++)
    {
        const std::string a = argv[i];
        if (a.starts_with("--seconds=")) seconds = std::atof(a.c_str() + 10);
        else if (a.starts_with("--after=")) { const size_t colon = a.rfind(':'); s_words = "] " + a.substr(8, colon - 8); after = std::atof(a.c_str() + colon + 1); }
        else if (a.starts_with("--stop-early=")) early = a.substr(13);
        else if (a.starts_with("--pause=")) pause = std::atof(a.c_str() + 8);
        else if (a.starts_with("--press=")) { press = std::atof(a.c_str() + 8); button.buttons = (uint16_t)std::strtoul(a.c_str() + a.find(':') + 1, nullptr, 0); }
        else if (a.starts_with("--stop-paused=")) stopPaused = std::atof(a.c_str() + 14);
        else if (a.starts_with("--each=") || a.starts_with("--play="))
        {
            (a[2] == 'e' ? each : play) = std::atof(a.c_str() + 7);
            for (size_t at = a.find(':'); at != std::string::npos; at = a.find(';', at + 1))
            {
                int v[7] = {};
                std::sscanf(a.c_str() + at + 1, "%i,%i,%i,%i,%i,%i,%i", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]);
                RaPad pad{};
                pad.buttons = (uint16_t)v[0];
                pad.lx = (int16_t)v[1]; pad.ly = (int16_t)v[2]; pad.rx = (int16_t)v[3]; pad.ry = (int16_t)v[4];
                pad.lt = (uint8_t)v[5]; pad.rt = (uint8_t)v[6];
                (a[2] == 'e' ? pads : played).push_back(pad);
            }
        }
        else if (a.starts_with("--touch="))
        {
            touch = std::atof(a.c_str() + 8);
            for (size_t at = a.find(':'); at != std::string::npos; at = a.find(';', at + 1))
            {
                RaPointer place{};
                std::sscanf(a.c_str() + at + 1, "%f,%f", &place.x, &place.y);
                place.valid = 1;
                place.buttons = 1;
                places.push_back(place);
            }
        }
        else if (a.starts_with("--then-set="))
        {
            later = std::atof(a.c_str() + 11);
            const size_t colon = a.find(':'), equals = a.find('=', colon);
            laterKey = "wiiu." + a.substr(colon + 1, equals - colon - 1);
            laterValue = a.substr(equals + 1);
        }
        else if (a == "--ends-like-main") endsLikeMain = true;
        else if (a == "--ends-at-stop") endsAtStop = true;
        else if (a.starts_with("--code=")) code = a.substr(7);
        else if (a.starts_with("--picture=")) picture = a.substr(10);
        else if (a.starts_with("--seen=")) { seen = a.substr(7); s_lists = true; }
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
    info.game_code_lib = code.c_str();
    char error[512] = "";
    if (family->probe(&host, &info) != 1) { std::puts("it does not want the game"); return 1; }
    RaGame* game = family->open(&host, &info, error, sizeof error);
    if (!game) { std::printf("not opened: %s\n", error); return 1; }
    std::atomic<bool> over{ false };
    int bad = 0;
    std::atomic<bool> stopping{ false };
    const auto stop = [&] {
        stopping = true;
        const auto asked = std::chrono::steady_clock::now();
        const int stopped = family->stop(game);
        stopping = false;
        std::printf("stop: %d\n", stopped);
        std::printf("it took %.1f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - asked).count());
        bad += stopped != RA_OK;
        if (endsAtStop)
        {
            std::fflush(stdout);
#ifdef _WIN32
            TerminateProcess(GetCurrentProcess(), (UINT)bad);     // (as platform.cpp: _Exit would tell the library to clean up under the game)
#endif
            std::_Exit(bad);
        }
    };
    if (early == "before") stop();
    std::thread player([&] {
        if (early == "loading")
        {
            while (family->state(game) == RA_STATE_STARTING) std::this_thread::yield();
            stop();
        }
        // By the clock, not by counting the waits: a busy PC (seen on Macs) can make each of them several times as long
        const auto seconds_since = [](std::chrono::steady_clock::time_point then) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - then).count(); };
        const auto began = std::chrono::steady_clock::now();
        double now = 0;                       // (what happens between two of these isn't counted)
        const auto until = [&](double then) {
            const double before = now;
            for (const auto from = std::chrono::steady_clock::now(); now < then && !over; now = before + seconds_since(from)) Wait(0.02);
            return !over;
        };
        if (press && until(press)) bad += !Answered(button, s_pressed, over) || !Answered({}, s_released, over);
        if (each && until(each))
            for (const RaPad& pad : pads)
                if (!Answered(pad, s_pressed, over) || !Answered({}, s_released, over)) { bad++; break; }
        if (play && until(play))
            for (const RaPad& pad : played) { Press(pad, 0.3); Wait(0.5); }
        if (touch && until(touch))
            for (const RaPointer& place : places)
            {
                { std::lock_guard lock(s_lock); s_pointer = place; }
                Wait(0.3);
                { std::lock_guard lock(s_lock); s_pointer = {}; }
                Wait(0.5);
            }
        if (later && until(later))
        {
            { std::lock_guard lock(s_lock); s_settings[laterKey] = laterValue; }
            family->apply_settings(game);
        }
        if (stopPaused && until(stopPaused)) { family->pause(game, 1); Wait(0.3); stop(); }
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
            // a button pressed and let go in the pause is not the game's (the library goes on looking at the pad meanwhile)
            RaPad start{};
            start.buttons = 0x10;
            for (const RaPad& pad : { start, RaPad{} })
            {
                int looks;
                { std::lock_guard lock(s_lock); s_pad = pad; looks = s_looks; }
                for (int tries = 0; tries < 400 && s_looks < looks + 2; tries++) Wait(0.005);
            }
            family->pause(game, 0);
            Wait(1);
            std::printf("resumed: %s\n", s_pictures > before ? "goes on" : "STAYED");
            bad += s_pictures <= before;
        }
        if (!s_words.empty())
        {
            for (const auto from = std::chrono::steady_clock::now(); !s_said && !over && seconds_since(from) < 60;) Wait(0.005);
            if (!s_said && !over) std::puts("the game never said it"), bad++;
            now = 0;
            if (until(after)) stop();
        }
        if (seconds && until(seconds))
        {
            std::printf("asked to stop after %.1f s\n", seconds_since(began));
            stop();
        }
    });
    const int started = family->start(game);
    if (endsLikeMain)
    {
        for (int tries = 0; tries < 10 && stopping; tries++) Wait(0.005);       // (it comes back from there at this moment)
        if (stopping) std::puts("start came back BEFORE stop was through");
        std::fflush(stdout);
        std::_Exit(started != RA_OK || stopping ? 1 : 0);
    }
    over = true;
    player.join();
    // (before the pictures' line, which tests expect last)
    if (s_shakes) std::printf("the pad shook: %d\n", (int)s_shakes);
    std::printf("sound: %llu frames, %d channels at %d, peak %d\n", (unsigned long long)s_soundFrames, (int)s_soundChannels, (int)s_soundRate, (int)s_soundPeak);
    std::printf("pictures: %d, last %u x %u\n", (int)s_pictures, s_width, s_height);
    if (!picture.empty() && !s_picture.empty())
        if (FILE* file = std::fopen(picture.c_str(), "wb"))
        {
            std::fprintf(file, "P6 %u %u 255\n", s_width, s_height);
            std::fwrite(s_picture.data(), 1, s_picture.size(), file);
            std::fclose(file);
        }
    if (FILE* file = seen.empty() ? nullptr : std::fopen(seen.c_str(), "w"))
    {
        std::lock_guard lock(s_lock);
        for (const uint64_t n : s_seenPictures) std::fprintf(file, "p %016llx\n", (unsigned long long)n);
        for (const uint64_t n : s_seenSound) std::fprintf(file, "s %016llx\n", (unsigned long long)n);
        std::fclose(file);
    }
    std::fflush(stdout);
    std::_Exit(started != RA_OK || bad || s_notices ? 1 : 0);     // (the program ends its process with the game too)
}
